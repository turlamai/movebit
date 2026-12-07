#!/usr/bin/env python3
"""Read-only resource sampling for an explicitly selected packaged MoveBit PID.

No process names, arguments, window titles, configuration or personal data
are collected. The caller owns the test app's launch and shutdown.
"""
import argparse
import json
import os
import platform
import subprocess
import sys
import time
from datetime import datetime, timezone


def cpu_seconds(value):
    days, sep, rest = value.partition("-")
    fields = (rest if sep else days).split(":")
    if not 2 <= len(fields) <= 3:
        raise ValueError("unexpected ps CPU time")
    seconds = 0.0
    for field in fields:
        seconds = seconds * 60 + float(field)
    return seconds + (int(days) * 86400 if sep else 0)


def mac_snapshot():
    output = subprocess.check_output(
        ["ps", "-ax", "-o", "pid=,ppid=,time=,rss=,lstart="],
        text=True, env={**os.environ, "LC_ALL": "C"}, timeout=30,
    )
    rows = []
    for line in output.splitlines():
        pid, ppid, cpu, rss, birth = line.strip().split(maxsplit=4)
        rows.append(dict(pid=int(pid), ppid=int(ppid), birth=birth,
                         cpu=cpu_seconds(cpu), rss=int(rss) * 1024,
                         threads=None, handles=None))
    return rows


WINDOWS_QUERY = """
$ErrorActionPreference = 'Stop'
$rows = @(Get-CimInstance Win32_Process | ForEach-Object {
    if ($null -ne $_.CreationDate) {
        [pscustomobject]@{
            pid = [int]$_.ProcessId
            ppid = [int]$_.ParentProcessId
            birth = $_.CreationDate.ToUniversalTime().ToString('o')
            cpu = ([double]$_.KernelModeTime + [double]$_.UserModeTime) / 10000000.0
            rss = [long]$_.WorkingSetSize
            threads = [int]$_.ThreadCount
            handles = [int]$_.HandleCount
        }
    }
})
ConvertTo-Json -InputObject $rows -Compress
"""


def windows_snapshot():
    output = subprocess.check_output(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", WINDOWS_QUERY],
        text=True, timeout=30,
    )
    return json.loads(output)


def subtree(rows, root, birth=None):
    by_pid = {row["pid"]: row for row in rows}
    owner = by_pid.get(root)
    if owner is None or (birth is not None and owner["birth"] != birth):
        raise RuntimeError("selected root process exited or its PID was reused")
    found = {root}
    while True:
        children = {r["pid"] for r in rows if r["ppid"] in found}
        added = children - found
        if not added:
            break
        found.update(added)
    return owner["birth"], { (by_pid[p]["pid"], by_pid[p]["birth"]): by_pid[p]
                              for p in found }


def sum_optional(rows, key):
    values = [r[key] for r in rows]
    return sum(values) if all(v is not None for v in values) else None


def metrics(current, previous, elapsed):
    rows = list(current.values())
    common = current.keys() & previous.keys() if previous is not None else set()
    delta = None
    if previous is not None and elapsed > 0:
        changes = [current[k]["cpu"] - previous[k]["cpu"] for k in common]
        if any(change < 0 for change in changes):
            raise RuntimeError("CPU counter decreased for a retained process")
        delta = 100 * sum(changes) / elapsed
    return dict(
        processes=len(rows), rss_bytes=sum(r["rss"] for r in rows),
        threads=sum_optional(rows, "threads"), handles=sum_optional(rows, "handles"),
        cpu_percent_one_core=delta,
        arrived=None if previous is None else len(current.keys() - previous.keys()),
        departed=None if previous is None else len(previous.keys() - current.keys()),
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", required=True, type=int, help="packaged host PID")
    parser.add_argument("--mode", required=True, choices=["visible", "focus", "hidden", "recovery"])
    parser.add_argument("--output", required=True, help="new JSONL path; never overwrite evidence")
    parser.add_argument("--commit", required=True, help="candidate or baseline commit")
    parser.add_argument("--warmup", type=int, default=120)
    parser.add_argument("--duration", type=int, default=1800)
    parser.add_argument("--interval", type=int, default=60)
    args = parser.parse_args()
    if args.pid <= 0 or args.warmup < 0 or args.interval <= 0 or args.duration < args.interval:
        parser.error("require positive PID/interval, nonnegative warmup and duration >= interval")
    snapshot = {"Darwin": mac_snapshot, "Windows": windows_snapshot}.get(platform.system())
    if snapshot is None:
        parser.error("only the shipped macOS and Windows hosts are supported")
    # Capture the root identity before warmup to detect exit/PID reuse.
    birth, _ = subtree(snapshot(), args.pid)
    with open(args.output, "x", encoding="utf-8") as out:
        def write(record):
            out.write(json.dumps(record, allow_nan=False) + "\n")
            out.flush()
        write(dict(type="metadata", schema=1, commit=args.commit, mode=args.mode,
                   os=platform.system(), os_release=platform.release(),
                   architecture=platform.machine(), root_pid=args.pid,
                   warmup_seconds=args.warmup, duration_seconds=args.duration,
                   interval_seconds=args.interval))
        time.sleep(args.warmup)
        start = time.monotonic()
        previous, last = None, None
        deadlines = list(range(0, args.duration + 1, args.interval))
        if deadlines[-1] != args.duration:
            deadlines.append(args.duration)
        for target in deadlines:
            time.sleep(max(0, start + target - time.monotonic()))
            before = time.monotonic()
            _, current = subtree(snapshot(), args.pid, birth)
            after = time.monotonic()
            now = (before + after) / 2
            write(dict(type="sample", utc=datetime.now(timezone.utc).isoformat(),
                       elapsed_seconds=now - start, collection_seconds=after - before,
                       **metrics(current, previous, now - last if last is not None else 0)))
            previous, last = current, now
        write(dict(type="complete", samples=len(deadlines)))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        print(f"resource sample failed: {exc}", file=sys.stderr)
        sys.exit(1)
