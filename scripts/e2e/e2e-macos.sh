#!/usr/bin/env bash
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
root="$repo/.rivet/acceptance/macos"
app="$(find "$repo/dist" -type f -path '*/Contents/MacOS/*' -perm -u+x -print -quit)"
driver="$root/macos-ax"
mkdir -p "$root"
[[ -n "$app" && -x "$app" ]]
swiftc "$repo/scripts/e2e/macos-ax.swift" -o "$driver" -framework AppKit -framework ApplicationServices

# Each scenario gets its own real SQLite profile and normal termination.
run_case() (
  output="$1"; seed="$2"; shift 2
  data="$(mktemp -d "$output/data.XXXXXX")"
  home="$(mktemp -d "$output/home.XXXXXX")"
  racket "$repo/scripts/acceptance/profile.rkt" "$seed" "$data"
HOME="$home" MOVEBIT_DATA_DIR="$data" MOVEBIT_BOOTSTRAP_DIR="$data" MOVEBIT_ACCEPTANCE=1 MOVEBIT_VIRTUAL_CLOCK=1 MOVEBIT_TICK_INTERVAL_SECONDS=1 "$app" >"$output/application.log" 2>&1 & app_pid=$!
# Preserve the original failure and bound cleanup even if AppKit ignores TERM.
# Forced termination is failure cleanup only, never acceptance evidence.
cleanup(){
  status=$?
  trap - EXIT
  if kill -0 "$app_pid" 2>/dev/null; then
    kill -TERM "$app_pid" 2>/dev/null || true
    for _ in $(seq 1 100); do
      kill -0 "$app_pid" 2>/dev/null || break
      sleep .05
    done
    if kill -0 "$app_pid" 2>/dev/null; then
      echo 'MoveBit cleanup: application ignored TERM; terminating failed test instance' >&2
      kill -KILL "$app_pid" 2>/dev/null || true
      if [[ "$status" -eq 0 ]]; then status=1; fi
    fi
  fi
  wait "$app_pid" 2>/dev/null || true
  exit "$status"
}
trap cleanup EXIT
"$driver" --pid "$app_pid" --output "$output" "$@"
for _ in $(seq 1 200);do kill -0 "$app_pid" 2>/dev/null || break;sleep .05;done
kill -0 "$app_pid" 2>/dev/null && { echo 'MoveBit did not exit after native termination' >&2;exit 1;} || true
wait "$app_pid";trap - EXIT

)
run_case "$root" seed
mkdir -p "$root/zh"
run_case "$root/zh" seed-zh --about-zh-only
