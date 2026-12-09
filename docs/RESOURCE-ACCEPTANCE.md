# Idle resource acceptance (#92)

This is an opt-in measurement protocol for the actual packaged app, not a benchmark claim or a substitute for packaged/visual acceptance. Use Python 3.8+ on an interactive Windows or macOS desktop. Do not run against an unrelated process or a real user's profile.

1. On the same machine, record OS version, architecture, display scale, app version, exact commit and package. Prepare an isolated test profile and a reproducible desktop workload. Avoid debugger attachments, virtual-clock/accelerated test modes and unrelated benchmark workloads.
2. Launch the packaged host manually. Identify its PID with Activity Monitor (macOS) or Task Manager Details (Windows). Record the baseline and candidate separately. Keep the chosen condition stable throughout each run.
3. Sample visible idle, Focus, hidden and recovery separately. The default warmup is 120 s and measurement is 1800 s at 60 s intervals (31 samples). Use a new output path each time. Example (replace PID and commit):

```sh
python3 scripts/acceptance/sample-resources.py --pid 12345 --commit CANDIDATE_SHA --mode visible --output candidate-visible.jsonl
```

On Windows use `python` or `py -3` instead of `python3`. Change the mode and file name for each run. The sampler neither switches modes nor launches or stops the app; the operator must verify the requested state. A short smoke run can use `--warmup 0 --duration 10 --interval 2`, but is not long-run evidence.

4. Require the final `complete` record and the expected number of samples. An interrupted sample, root exit, PID reuse or nonzero script exit is incomplete evidence. Compare CPU percent (one logical core = 100%), aggregate resident/working-set bytes and process count; Windows also records aggregate threads and handles. Report median and maximum CPU, first/last/peak memory and the time series, including process churn. A rising series requires investigation; no universal numeric threshold is asserted here.
5. Confirm visually that Focus/hidden suppress motion and recovery resumes normally. Record observations separately from numerical measurements. Repeat runs when necessary; compare like-for-like conditions rather than absolute numbers across different computers.

## Measurement limitations

The sampler reads a process-table snapshot and aggregates the selected PID and its currently attached descendants. A separate or reparented helper is not included; note any such process topology. RSS/working set sums can double-count shared pages. The first CPU sample has no delta, and deltas cover only process identities present at both ends of an interval, so churn can undercount CPU. macOS start times from ps have limited resolution; macOS thread and handle counters are unavailable in this sampler and are explicitly null. Results are observational, not proof of absence of leaks or animation. No command lines, window titles or app data are recorded. Output files are local evidence, not automatically uploaded.

## Summarize complete evidence

```sh
python3 scripts/acceptance/summarize-resources.py candidate-visible.jsonl
```

The summarizer refuses incomplete or inconsistent sample streams and outputs CPU median/peak, first/last/peak/delta for memory and available counters, process churn and collection overhead. It never invents a pass threshold; keep the raw JSONL and compare summaries only for matching conditions.

## Unit tests

```sh
python3 scripts/acceptance/test-sample-resources.py
```

These test parsing, process identity, tree membership, counter aggregation and delta math on any OS. Actual Windows/macOS collection and a full baseline/candidate run are separate verification steps.
