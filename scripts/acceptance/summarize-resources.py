#!/usr/bin/env python3
"""Summarize a complete resource sample without inventing missing evidence."""
import argparse
import json
import math
import statistics
import sys


def numeric(value, label, optional=False):
    if value is None and optional:
        return None
    if (isinstance(value, bool) or not isinstance(value, (float, int))
            or not math.isfinite(value) or value < 0):
        raise ValueError(f"invalid {label}: {value!r}")
    return value


def summarize(records):
    if len(records) < 4:
        raise ValueError("incomplete evidence")
    meta, *samples, end = records
    if meta.get("type") != "metadata" or meta.get("schema") != 1:
        raise ValueError("unsupported evidence schema")
    if end.get("type") != "complete" or end.get("samples") != len(samples):
        raise ValueError("missing or inconsistent completion record")
    duration = numeric(meta.get("duration_seconds"), "duration")
    interval = numeric(meta.get("interval_seconds"), "interval")
    if interval <= 0 or duration < interval:
        raise ValueError("invalid sampling schedule")
    if len(samples) != math.ceil(duration / interval) + 1:
        raise ValueError("sample count does not match declared schedule")
    elapsed, cpu, rss, processes, threads, handles = [], [], [], [], [], []
    arrived = departed = 0
    for i, sample in enumerate(samples):
        if sample.get("type") != "sample":
            raise ValueError("unexpected record in sample stream")
        t = numeric(sample.get("elapsed_seconds"), "elapsed time")
        if elapsed and t <= elapsed[-1]:
            raise ValueError("sample times are not increasing")
        elapsed.append(t)
        rss.append(numeric(sample.get("rss_bytes"), "RSS"))
        processes.append(numeric(sample.get("processes"), "process count"))
        threads.append(numeric(sample.get("threads"), "threads", True))
        handles.append(numeric(sample.get("handles"), "handles", True))
        numeric(sample.get("collection_seconds"), "collection time")
        value = numeric(sample.get("cpu_percent_one_core"), "CPU percent", True)
        if i == 0:
            if value is not None or sample.get("arrived") is not None or sample.get("departed") is not None:
                raise ValueError("initial sample must not have interval counters")
        else:
            if value is None:
                raise ValueError("missing interval CPU measurement")
            cpu.append(value)
            arrived += numeric(sample.get("arrived"), "arrived")
            departed += numeric(sample.get("departed"), "departed")
    if elapsed[-1] < duration:
        raise ValueError("measurement ended before requested duration")

    def series(values):
        if any(x is None for x in values):
            if not all(x is None for x in values):
                raise ValueError("counter availability changed within one run")
            return None
        return dict(first=values[0], last=values[-1], peak=max(values),
                    delta=values[-1] - values[0])

    return dict(schema=1, commit=meta["commit"], mode=meta["mode"],
                os=meta["os"], os_release=meta["os_release"],
                architecture=meta["architecture"], samples=len(samples),
                duration_seconds=elapsed[-1]-elapsed[0],
                cpu_percent_one_core=dict(median=statistics.median(cpu), peak=max(cpu)),
                rss_bytes=series(rss), processes=series(processes),
                threads=series(threads), handles=series(handles),
                process_churn=dict(arrived=arrived, departed=departed),
                collection_seconds_peak=max(s["collection_seconds"] for s in samples),
                assessment="observations-only")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", help="complete sampler JSONL evidence")
    args = parser.parse_args()
    try:
        with open(args.input, encoding="utf-8") as stream:
            records = [json.loads(line) for line in stream]
        print(json.dumps(summarize(records), indent=2, allow_nan=False))
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as exc:
        print(f"invalid resource evidence: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
