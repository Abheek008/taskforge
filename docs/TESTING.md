# TaskForge testing

Status: approved design. The README lists what is implemented so far.

The SQL is the product, so database behaviour is tested against real PostgreSQL 16, never a mock.

## Rules

- **Isolation.** Each test process creates its own database named `taskforge_test_<random>`, migrates it and drops it. The fixture refuses to touch any other name, so tests can run in parallel and cannot damage real data.
- **No silent skips.** Without `TASKFORGE_TEST_DB`, database tests skip locally. In CI, `TASKFORGE_REQUIRE_DB=1` turns that skip into a failure.
- **No sleeping for time.** Tests move `lease_until` or `run_at` into the past with SQL. Only the worker tests use real timers, with short leases.
- **Generous margins.** GitHub's machines can stall for hundreds of milliseconds. A test must not depend on a step finishing faster than about a second, and it waits for a condition rather than a fixed time.
- **Races are staged.** Two connections and a barrier force the order that matters. Randomized tests print their seed.

## Unit tests

| Area | Checks |
|---|---|
| Backoff | Always within `[0, min(cap, base × 2^n)]`; no overflow at high attempts; repeatable with a seed |
| Validation | Every field limit; invalid jobs run no SQL |
| Registry | Known, unknown and duplicate types |
| Configuration | Defaults, bad values, heartbeat too long for the lease |
| API parsing | Bad JSON, unknown fields, error format |

## Database tests

| Area | Test | Expected |
|---|---|---|
| Schema | Insert impossible rows | Each constraint rejects its case |
| Migration | Run twice, and twice at once | Applied once |
| Transactional enqueue | Roll back the business transaction | No order and no job |
| Transactional enqueue | Commit it | Both exist |
| Concurrent claim | 8 threads, 10,000 jobs, long lease; one at a time and in batches of 25 | Every job claimed once, none left |
| Lost claim | Roll back, or end the session, before commit | Job is pending again, attempt not counted |
| Claim order | Mixed priorities and times, one worker | Priority, then due time; future jobs untouched |
| Locked row | Hold a lock on the first job, claim from another connection | Returns the next job without waiting |
| State transitions | Try every operation from every state | Only transitions in DESIGN.md change a row |
| Idempotency | 16 threads, one key | One row; one `created = true`; all get the same ID |
| Idempotency | First transaction rolls back while the second waits | Second creates the job |
| Idempotency | Same key in two queues | Two jobs |
| Lease expiry | Expire a lease, run the reaper | Pending with an error, or dead on the last attempt |
| Lease expiry | Heartbeat first, then reap | Job stays with its owner |
| Reaper | Two at once | Each expired job handled once |
| Fencing | A claims, lease expires, B claims, A completes | A changes 0 rows; B succeeds |
| Fencing | As above, with A failing or heartbeating | 0 rows |
| **Fencing after manual retry** | Same worker claims before and after the retry; the old completion arrives | 0 rows |
| Isolation | Claim a job that was just taken, under both levels | READ COMMITTED moves on to the next job; REPEATABLE READ raises an error |
| Network | Nothing passes for longer than a lease | The worker gives up by its own clock, and another finishes the job |
| Network | Shutdown while every connection is stuck | Ends at its deadline |

## Worker tests

| Area | Test | Expected |
|---|---|---|
| Heartbeat | Job runs for three lease periods | Runs once, completes |
| Retry | Handler fails twice, then succeeds | Done on attempt 3 |
| Exhaustion | Handler always fails | Dead at `max_attempts` with its error |
| Exceptions | Throw a standard and a non-standard exception | Worker survives, job retries |
| Crash | `SIGKILL` a real worker process mid-job | Another worker finishes the job |
| Hung handler | Ignore cancellation past the maximum runtime | Job recovered elsewhere, slot reported overdue |
| Lost completion reply | Cut the connection during commit | No false "lost ownership" report |
| Graceful shutdown | `SIGTERM` with a short job running | Finishes, exits 0, nothing new claimed |
| Graceful shutdown | Cooperative long job | Released to pending, attempt given back |
| Graceful shutdown | Uncooperative job | Process exits on time; lease expiry recovers the job |

Crash and signal tests start real processes. Killing a thread would not test the same failure.

## Order and wake-ups

| Area | Test | Expected |
|---|---|---|
| Delayed jobs | 50,000 future jobs above one due job | The due job is found by reading under 100 index pages |
| Delayed jobs | Delay, then a retry, then an expired lease | Each waits for its own time |
| Fairness | High-priority work that never runs out | Low-priority jobs starve without the rule and finish with it |
| Wake-ups | Worker that polls once an hour | Starts an announced job at once |
| Wake-ups | 12 jobs in one transaction, so one notification | Every idle thread wakes |
| Wake-ups | Listener disconnected when the job is announced | Found after reconnecting |
| **Wake-ups** | No notification at all | Every job still runs |

## Model-based test

`model_test.cpp` runs 1,500 random operations against the database and against a simple model in memory: enqueue, claim, complete, fail, release, renew, expire, reap and retry, using old claims as well as current ones. After every operation, every row must match the model. One run uses a new seed each time and prints it on failure; another always uses the same one.

It checks combinations that nobody thought to write down. The model is also the shortest description of the rules.

## Idempotent effects

The test handler inserts into `job_effects`, whose primary key is the job ID. After a forced rerun there must be **two executions and one effect**. A second handler without that protection shows the duplicate, which proves the test can detect one.

## Crashes and chaos

`crash_test.cpp` starts real worker processes and sends them `SIGKILL` or `SIGTERM`. Its last test runs 1,500 jobs on three processes, with random kills and two database outages, one longer than a lease.

That test can use about 35 database connections, and PostgreSQL allows 100, so do not run several copies of the suite against one server at once.

`tests/chaos/run.sh` goes further, with real clients, a real PostgreSQL that is killed and frozen, and frozen workers. [CHAOS.md](CHAOS.md) describes it and reports the results of 60 runs.

Database outages inside the test suite are simulated by closing a test database to connections, so that other tests are not disturbed. A small proxy covers the case where a commit succeeds but its answer is lost.

## CI

GitHub Actions runs these for every pull request and for `main`:

| Job | What it runs |
|---|---|
| Formatting and likely bugs | clang-format and clang-tidy 18 (`scripts/check_code.sh`) |
| Linux, GCC 13 | **All tests** with PostgreSQL 16, both examples, a small benchmark, and one random chaos run |
| Linux, Clang 18, address and undefined-behaviour sanitizers | **All tests** |
| Linux, Clang 18, thread sanitizer | **All tests** |
| macOS | Build, and the tests that need no database. **The database tests are skipped there,** because GitHub's macOS machines cannot run the container |

On Linux, `TASKFORGE_REQUIRE_DB=1` turns a skipped database test into a failure.

**Not run in CI:** the 60-run chaos series, the full benchmarks, the Grafana dashboard, the web page in a browser (only that it is served, and its API), and the optimised build. They were run by hand on macOS.
