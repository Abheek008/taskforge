# TaskForge benchmarks

Every number here was measured with the scripts in `bench/`, and the raw output is in `bench/results/`. Read [the limits](#limits-of-these-numbers) before comparing them with anything.

## Summary

| Question | Result (median of 5) |
|---|---|
| Most jobs per second, empty handlers, 16 worker threads | 4,442 |
| The same with 1 thread | 928 |
| Wait before a job starts, at 500 jobs/s | 1.5 ms typical, 3.2 ms at the 99th percentile |
| The same without NOTIFY, polling every 500 ms | 236 ms typical, 477 ms at the 99th percentile |
| Jobs added per second, 16 clients, one per transaction | 3,608 with NOTIFY, 6,115 without |
| REST API at a constant 1,000 requests/s | 1.1 ms typical, 2.0 ms at the 99th percentile, none refused |
| 10,000 jobs, 8 threads | None claimed twice, none left, in all 5 runs |

## How it was measured

- **Computer:** MacBook Air with Apple M2 (4 fast and 4 efficient cores), 8 GB memory, macOS 14.6, on mains power.
- **Database:** PostgreSQL 16.15 in Docker Desktop 29.9.1 (8 CPUs, 3.8 GB), default settings plus `pg_stat_statements`.
- **Build:** Apple Clang 15, `-O2 -g -DNDEBUG`, libpqxx 8.0.2.
- **Repetitions:** every setting ran 5 times. A round goes through all settings once, so slow drift affects all of them alike. Tables show the median, with the lowest and highest where they matter.
- **Each run** starts with an empty table and a checkpoint, warms up for 1 or 2 seconds, then measures for 4 to 20.
- **Background load:** before each round, the script waits until no other program uses much processor time. macOS photo analysis spoiled an early comparison, and this is why.
- **Constant rates:** latency runs add jobs on a fixed schedule that does not slow down when TaskForge does, and count from when each job *should* have been added. Otherwise waiting would be hidden ("coordinated omission").

To repeat it (about an hour):

```bash
cmake --preset release && cmake --build --preset release
bench/run_all.sh final
ONLY=latency bench/run_all.sh latency
bench/http.sh            # needs vegeta
bench/churn.sh
bench/profile.sh > bench/results/final.profile.txt
bench/plans.sh > bench/results/plans.txt
bench/summarize.py bench/results/final.csv
```

## Processing jobs

A backlog is always waiting, so this is the most that the workers can do.

| Worker threads | Jobs/s, empty handler | Lowest–highest | Database cores used | Jobs/s, 50 ms handler |
|---|---|---|---|---|
| 1 | 928 | 845–977 | 0.4 | 16 |
| 2 | 1,754 | 1,607–1,856 | 0.8 | – |
| 4 | 2,568 | 1,955–2,942 | 1.4 | 66 |
| 8 | 3,437 | 2,396–3,617 | 2.2 | – |
| 16 | 4,442 | 4,238–4,723 | 3.5 | 264 |

- **Real handlers scale with threads.** With 50 ms of work, 16 threads do 16 times as much as one. The ideal would be 20 jobs/s per thread; macOS wakes sleeping threads late, so a "50 ms" handler really takes about 61.
- **Empty handlers show the queue's own limit.** It flattens because commits queue up for the disk. At 16 threads, sessions were most often waiting for PostgreSQL's log (`WALWrite`).
- **Not waiting for the disk** (`synchronous_commit = off`) gives 4,748 instead of 3,437 jobs/s with 8 threads. A database crash would then lose the latest commits, which breaks TaskForge's promise. It is not recommended.
- **For comparison,** `pgbench` on the same database reached 13,654 of its simple transactions a second with 8 clients. It runs inside the container, so it does not pay for the trip from macOS into Docker.

### Claiming several jobs at once

TaskForge claims one job at a time. Calling the queries directly, with 4 threads:

| Jobs per claim | Jobs/s |
|---|---|
| 1 | 3,617 |
| 10 | 7,728 |
| 50 | 8,688 |

That would double the rate for handlers that do almost nothing. For a 10 ms handler it would save about 5% of the time, and a slow job would hold up the others claimed with it. It stays a possible later addition.

## Waiting to start

![Wait before a job starts, with NOTIFY and with polling only](images/start-delay.svg)

| Load | Workers | NOTIFY | Typical | 95th | 99th percentile | Longest |
|---|---|---|---|---|---|---|
| 50 jobs/s, empty handler | 4 | on | 1.7 ms | 1.9 ms | 2.2 ms | 5.4 ms |
| 50 jobs/s, empty handler | 4 | off | 82 ms | 252 ms | 322 ms | 344 ms |
| 500 jobs/s, empty handler | 4 | on | 1.5 ms | 1.8 ms | 3.2 ms | 6.7 ms |
| 500 jobs/s, empty handler | 4 | off | 236 ms | 429 ms | 477 ms | 516 ms |
| 200 jobs/s, 20 ms handler, 1 KB payload | 8 | on | 1.5 ms | 1.7 ms | 2.7 ms | 6.0 ms |

The time includes adding the job, which is about 1 ms of it. The load generator's own lateness was 0.01 ms typically and is recorded with every run.

### Sustained load

8 threads with a 10 ms handler, for 22 seconds:

| Added per second | Typical wait | 99th percentile | Jobs waiting at the end |
|---|---|---|---|
| 400 | 1.5 ms | 3.0 ms | 0 or 1 throughout |
| 800 | 2,063 ms | 3,692 ms | 2,844, growing by about 130 a second |

Below capacity (about 670 jobs/s here), the queue stays empty. Above it, the wait grows for as long as the load lasts. Nothing is refused or lost; jobs only wait longer. The number to watch is `oldest_due_job_age_seconds`.

## Adding jobs

| Clients | Setting | Jobs/s | 99th percentile of a transaction |
|---|---|---|---|
| 1 | | 1,137 | 1.1 ms |
| 4 | | 3,481 | 3.0 ms |
| 16 | | 3,608 | 14.7 ms |
| 16 | `TASKFORGE_NOTIFY=0` | 6,115 | 12.4 ms |
| 4 | 10 KB payload | 3,130 | 3.2 ms |
| 4 | 100 jobs per transaction | 9,098 | 56.9 ms |

**NOTIFY has a price under heavy load.** PostgreSQL lets only one transaction that notifies commit at a time, and that commit includes the wait for the disk. With 16 busy clients it costs 41% of the rate, and nearly all sessions were waiting for that lock (`Lock: object`). At moderate rates it costs nothing noticeable. If you add thousands of jobs a second, use `TASKFORGE_NOTIFY=0` with a shorter poll interval.

## REST API

Vegeta sent `POST /v1/jobs` at constant rates for 8 seconds, after 2 seconds of warm-up.

| Requests/s | Payload | Connections | Typical | 95th | 99th percentile | Succeeded |
|---|---|---|---|---|---|---|
| 100 | 100 B | 8 | 1.9 ms | 2.4 ms | 2.9 ms | 100% |
| 500 | 100 B | 8 | 1.3 ms | 1.5 ms | 1.9 ms | 100% |
| 1,000 | 100 B | 8 | 1.1 ms | 1.3 ms | 2.0 ms | 100% |
| 2,000 | 100 B | 8 | 0.9 ms | 1.4 ms | 4.0 ms | 100% |
| 500 | 10 KB | 8 | 1.7 ms | 2.2 ms | 2.7 ms | 100% |
| 1,000 | 100 B | 1 | 1.3 ms | 3.4 ms | 5.3 ms | 99.7–100% |

- Some runs at 1,000 and 2,000 requests/s had single requests of up to 0.7 seconds.
- **One connection is not enough for 1,000 requests/s.** One run in five managed only 460 a second, with a 99th percentile of 2.6 seconds and 0.3% of the requests failed. With 8 connections every run was fine.

## The bottleneck, and one optimisation

**Measured first.** One thread needed 1.9 to 2.2 ms for each job. PostgreSQL's own statistics showed about 0.2 ms of that in the queries. An empty query from macOS into Docker takes 0.33 ms, and each job made six such round trips: BEGIN, claim, COMMIT, BEGIN, complete, COMMIT. So about 90% of the time was travel.

**Change.** Claiming and saving a result are each one SQL statement, and PostgreSQL runs a single statement as a transaction anyway. The worker now sends them without BEGIN and COMMIT: two round trips instead of six.

![Jobs per second before and after the change](images/throughput.svg)

| Threads | Before | After | Gain |
|---|---|---|---|
| 1 | 537 | 943 | 76% |
| 4 | 1,623 | 2,812 | 73% |
| 16 | 2,671 | 4,525 | 69% |

Both builds took turns in the same session (`compare-statements.csv`). The shaded areas show the lowest and highest of 5 runs; in the fifth, both builds were slowed by something else on the computer.

**Correctness.** All tests pass, including the one where the answer to a saved result is lost. The [30 chaos runs](CHAOS.md) were repeated on the new code.

The gain depends on the distance to the database. On a faster connection it would be smaller, and on a slower one larger.

**Measured and rejected: prepared statements.** Planning a claim takes about as long as running it, and reusing the plan gave another 9 to 12%. It was left out because it does not work with every connection pooler, and PostgreSQL may switch to a general plan that suits this query badly.

## Inside PostgreSQL

### Query plans at a million jobs

On a table with 900,000 done, 99,000 pending, 200 running and 800 dead jobs, each query once ([full plans](../bench/results/plans.txt)):

| Query | Time | How |
|---|---|---|
| Claim by priority | 0.29 ms | `jobs_claim`, a few pages |
| Claim the longest due | 0.15 ms | `jobs_claim` |
| Complete, renew | 0.06 ms, 0.05 ms | Primary key |
| Find expired leases | 0.25 ms | `jobs_running`, reads all 200 running jobs |
| Find by idempotency key | 0.01 ms | `jobs_idempotency` |
| List dead jobs of a queue | 0.08 ms | `jobs_dead` |
| **Statistics for the metrics** | **13 ms** | Counts every pending job, once every 15 seconds |
| **List a queue's done jobs, when it has none** | **25 ms** | No index fits, so it reads the whole table |

Finished jobs do not slow down claiming, because the claim index leaves them out. The two slow queries grow with the table. They are rare, so no index was added for them.

### Growth and cleaning

300,000 jobs through a nearly empty queue, 8 clients, one run each:

| | Table | All indexes | Dead rows at the end | Typical claim |
|---|---|---|---|---|
| Automatic cleaning (default) | 49 MB | 6.9 MB | 45,000 | 1.06 → 1.15 ms |
| No cleaning at all | 103 MB | 6.5 MB | 556,000 | 1.22 → 1.34 ms |

Each job leaves about two dead row versions. Default cleaning keeps up at 2,500 jobs a second. The table still grows by about 160 bytes for every finished job, because TaskForge does not delete them.

### The danger: a forgotten open transaction

![Claim time while a transaction is left open](images/open-transaction.svg)

| Jobs processed since it began | Claim, normal | Claim, with an open transaction | Jobs/s, normal | Jobs/s, with it |
|---|---|---|---|---|
| 10,000 | 1.1 ms | 4.6 ms | 2,519 | 981 |
| 30,000 | 1.3 ms | 18.4 ms | 2,216 | 337 |
| 60,000 | 1.3 ms | 41.2 ms | 2,240 | 171 |

PostgreSQL cannot clean up anything that an open transaction might still look at. Entries of finished jobs then stay at the front of the claim index, and every claim has to step over all of them. **After 60,000 jobs, throughput was 13 times lower.** The transaction need not have anything to do with TaskForge; a forgotten session in a database tool is enough.

This affects any queue in PostgreSQL. To protect against it, set `idle_in_transaction_session_timeout` for the database, and do not run long reports on the same server.

### Lock contention

- **NOTIFY at commit,** as described above.
- **Claims can briefly hold up a result.** A claim may lock a job that another worker has just started: its snapshot still shows the job as pending, so PostgreSQL locks the newest version before noticing that it no longer qualifies. The job's owner then waits until that claim ends. It was seen in 3% of the looks at busy sessions with 16 threads. It is only a delay.

## Limits of these numbers

- **One laptop, with everything on it.** The database, the workers and the load generator share 8 cores. Separate machines would behave differently.
- **Docker on macOS adds about 0.3 ms to every round trip.** Native Linux would be faster, especially with few threads.
- **The disk is a virtual one.** Docker Desktop decides what "written to disk" means here, so the cost of commits, and how safe they are in a power failure, may differ on a real server.
- **Not a server.** The computer has no fan and mixes fast and slow cores. No thermal warnings appeared.
- **Short runs.** The longest took minutes, not days.
- **Growth tests ran once each.** The differences they show are large; small ones should not be read into them.
- **Not compared with other queues.** Nothing here says that TaskForge is faster or slower than another product.
