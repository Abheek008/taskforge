# Chaos test report

**60 runs, 480 injected faults, 97,672 acknowledged jobs, none lost.** Half of the runs were made before the optimisation in [BENCHMARKS.md](BENCHMARKS.md) and half after it, because it changed how claims and results are sent.

This is evidence, not proof. It covers the faults below, on one computer, with runs of 11 to 37 seconds.

## What a run does

`tests/chaos/run.sh` starts its own PostgreSQL, the API and three worker processes with four threads each. Eight clients post jobs without a break, each repeating a request with the same idempotency key until it is confirmed. One job in five is posted again on purpose. Meanwhile 8 faults are injected, chosen at random.

| Fault | What it imitates | Times |
|---|---|---|
| Kill a worker (`SIGKILL`) and start another | Crash, out of memory, repeated restarts | 179 |
| Freeze a worker for 4 seconds, longer than its 3-second lease | A zombie that wakes up and still believes it owns its jobs | 72 |
| Kill PostgreSQL (`SIGKILL`) and start it again | Database crash | 69 |
| Freeze PostgreSQL for 1 to 5 seconds | A network or disk stall: no error, no answer | 87 |
| End every database session | Lost connections | 73 |

The reapers of all workers run throughout.

## What must hold afterwards

1. Every job that the API acknowledged exists and is done.
2. There is one job for each idempotency key.
3. Every job had its protected effect exactly once.
4. Nothing is left pending or running.

## Results

| | Before the optimisation | After it |
|---|---|---|
| Runs | 30 | 30 |
| Runs that broke a rule | **0** | **0** |
| Faults | 240 | 240 |
| Jobs acknowledged | 43,390 | 54,282 |
| **Jobs lost** | **0** | **0** |
| Jobs that ran more than once | 1,478 (3.4%) | 1,551 (2.9%) |
| Leases recovered by a reaper | 666 | 751 |
| Extra effects without protection | 263 | 283 |
| Extra effects with protection | 0 | 0 |

**Jobs did run more than once, as designed.** An effect without protection, like an email sent without a key, was repeated 546 times in all. The same effect recorded under the job's ID in the same transaction was never repeated. This is what at-least-once delivery means, and why handlers must be idempotent.

The rows are in `bench/results/chaos.csv` and `chaos-before-optimisation.csv`, one for each run. To repeat them:

```bash
tests/chaos/repeat.sh 30 /tmp/chaos.csv
```

A seed fixes the order of the faults, but not their exact timing, so a run cannot be repeated exactly.

## What was not tested

- Power failure. The faults kill or freeze processes; the operating system keeps running and its memory survives.
- A lossy or slow network between machines. A complete stall is covered here and in `network_test.cpp`.
- Failover to a replica, a full disk, or damaged data.
- Runs of hours or days.
