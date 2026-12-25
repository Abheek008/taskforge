# Learning log

One entry per milestone: what changed, the ideas behind it, and questions to answer without notes.

## Phase 2, milestone 1: build and local database

### What changed

- CMake presets for debug, two sanitizer builds and release.
- Five libraries pinned by version and SHA-256.
- PostgreSQL listens on localhost only, and Compose stops if a setting is missing.

### The bug: CMake could not find libpq

- **Symptom:** `find_package(libpqxx)` failed with `Could NOT find PostgreSQL (missing: PostgreSQL_LIBRARY)`.
- **Cause:** libpqxx is a C++ wrapper around libpq, PostgreSQL's C client library. Homebrew installs `libpq` as *keg-only*, meaning it is not linked into the usual search path. Installing `postgresql@17` later hid the problem by supplying another copy.
- **Fix:** `cmake/Dependencies.cmake` runs `brew --prefix libpq` and passes the answer as `PostgreSQL_ROOT`.
- **Lesson:** "it builds on my machine" can depend on an unrelated package. The fix was tested with the other copies hidden.

### Concepts

- **Targets and visibility.** `taskforge_core` links libpqxx as `PUBLIC` because its headers include it. The warning flags are `PRIVATE`, so they do not spread to users of the library.
- **Pinned hashes.** A version tag can be moved; a hash cannot. CMake rejects a download that does not match.
- **Sanitizers.** They add checks at run time and only find problems in code that runs. The address and thread sanitizers cannot be combined, so each has its own preset.
- **Port binding.** `54329:5432` listens on every network interface. `127.0.0.1:54329:5432` listens on this machine only.

### Questions

1. What is the difference between libpq and libpqxx?
2. Why must sanitizer flags be set before the dependencies are added?
3. Why does a passing thread-sanitizer run not prove there are no races?
4. What would go wrong if the warning flags were `PUBLIC`?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 2, milestone 2: schema, migrations and test databases

### What changed

- The approved `jobs` table and its indexes replace the first draft.
- `taskforge migrate` creates or updates the schema.
- `TASKFORGE_DATABASE_URL` is read and checked at start.
- Each database test runs in its own temporary database.

### Concepts

- **Migrations as history.** `schema_migrations` records what has been applied, so the same command works on an empty, partly updated or current database.
- **Transactional DDL.** PostgreSQL can roll back `CREATE TABLE`. Each migration commits together with its record, so the two can never disagree.
- **Advisory locks.** These lock a number we chose, not a row. Two processes migrating at once take turns. The transaction form releases itself on commit, rollback or a crash.
- **Snapshots.** The second process waits for the lock, then reads the history. Under READ COMMITTED every statement gets a new snapshot, so it sees what the first one committed.
- **Checksums.** Editing an applied migration would leave existing databases different from new ones. Comparing a hash catches that.
- **Constraints as a safety net.** The database rejects impossible rows even if the C++ code has a bug.
- **RAII in tests.** `TestDatabase` drops its database in its destructor, so cleanup happens even when a test fails.

### Questions

1. What could go wrong if the migration and its record were committed separately?
2. Why must the history be read *after* taking the lock?
3. Why is the idempotency index partial?
4. Why does `jobs_running` index `id` rather than `lease_until`?
5. Why is a real database better than a mock for these tests?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 2, milestone 3: job model and transactional enqueue

### What changed

- `Job` is a full table row; `NewJob` is only what a caller may choose.
- `enqueue(tx, job)` adds a job inside the caller's transaction.
- `JobRepository` no longer opens a connection or commits.

### The bug in the first draft

The old `JobRepository::enqueue` opened and committed its own transaction. A crash between saving an order and saving its job would lose the job. This is the **dual-write problem**, and it is the reason TaskForge exists.

### Concepts

- **Transaction ownership.** Whoever begins a transaction ends it. `enqueue` takes a `transaction_base&`, which does have a `commit()`, so the compiler cannot enforce the rule. The rollback tests do.
- **Validate before SQL.** Any SQL error aborts a PostgreSQL transaction. Rejecting a bad job in C++ first leaves the caller's transaction usable.
- **Waiting on a unique index.** Inserting a key that another open transaction has used must wait, because PostgreSQL cannot yet know whether that row will exist.
- **Why two statements.** After waiting, `ON CONFLICT DO NOTHING` returns no row. Under READ COMMITTED a second statement gets a new snapshot, so it can see the job that was just committed.
- **REPEATABLE READ.** One snapshot lasts the whole transaction, so the same case raises a serialization error, and the caller must retry everything.
- **Silent narrowing.** Reading 4294967301 into a 32-bit `int` gives 5. The JSON code checks the range first.
- **Testing the tests.** Making `enqueue` commit by itself made four tests fail. A test that cannot fail proves nothing.

### Questions

1. Draw the timeline of a crash that loses a job without transactional enqueue.
2. Why can `POST /v1/jobs` never be atomic with a change in the caller's database?
3. What happens to a second caller if the first rolls back? If it commits?
4. Does an idempotency key stop a job from *running* twice?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 2, milestone 4: concurrent claiming

### What changed

- `JobRepository::claim` moves due jobs to running under a worker's lease.
- Two tests have 8 workers compete for 10,000 jobs, one at a time and in batches.

### How one claim works

1. The `SELECT` finds due pending jobs in order, using the `jobs_claim` index.
2. `FOR UPDATE` locks each chosen row; `SKIP LOCKED` passes over rows that others hold.
3. The `UPDATE` marks those same rows as running and records the lease.
4. Commit releases the locks. The job is now protected by its status and lease, not by a lock.

### What breaking it showed

| Change | Result |
|---|---|
| No `FOR UPDATE` | The same job was claimed up to six times, until the table's attempt limit rejected it; both 10,000-job tests failed |
| `FOR UPDATE` without `SKIP LOCKED` | No duplicates, but a second worker waits; the skip test failed |

So the row lock gives **correctness**, and `SKIP LOCKED` gives **concurrency**.

### Concepts

- **Lost update.** Without a lock, two workers read the same pending row. The second waits for the first's `UPDATE`, then overwrites it, because the outer `UPDATE` checks only the ID.
- **Rechecking.** After getting a lock, PostgreSQL checks the `WHERE` clause again on the newest version of the row, so a job that has just been claimed no longer matches.
- **Crash before commit.** PostgreSQL rolls back when the connection ends, so the job returns to pending with no attempt used.
- **Crash after commit.** The job stays running until its lease expires. Recovering it is Phase 3.
- **Order is approximate.** Locked rows are skipped, so a later job can start before an earlier one.

### Questions

1. Why is `SELECT` followed by a separate `UPDATE` unsafe without a lock?
2. Why must the claim commit before the handler runs?
3. An empty claim does not always mean an empty queue. Why?
4. Why does the 10,000-job test check that at least two workers got jobs?
5. Write the claim query from memory, then compare it with `src/job_repository.cpp`.

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 2, milestone 5: worker pool, handlers and example

### What changed

- `WorkerPool` runs jobs on several threads; `HandlerRegistry` maps a job type to a function.
- `JobRepository::complete` and `fail` record the result, only for the current claim.
- `taskforge_email_example` shows a job's whole life. `taskforge worker` runs until stopped.

### One worker's loop

1. Claim one job and **commit**.
2. Run the handler with no transaction open.
3. In a new transaction, mark the job done, pending again or dead.
4. If there was no job, wait about 500 ms, or until asked to stop.

### Concepts

- **One connection per thread.** A `pqxx::connection` cannot be shared safely. Each thread owns one, so no lock is needed around SQL.
- **Condition variable.** An idle worker sleeps on one, so `stop()` can wake it at once. A plain sleep would delay shutdown by up to a poll interval.
- **Fencing.** The final update requires the same owner *and* attempt number. If the job was given to someone else, it changes no rows and the late result is dropped.
- **`std::variant` results.** A handler must return success, retry or permanent failure, and the compiler rejects anything else.
- **Exceptions stop at the handler.** One that escapes a thread ends the whole program, so everything is caught, even values that are not `std::exception`.
- **Signals.** Very little is safe inside a signal handler. Blocking the signals and calling `sigwait` turns them into an ordinary function call.
- **Jitter.** Each wait varies by 20%, so workers do not all poll at the same moment.

### A bug in a test

One test checked that no transaction was open while a handler ran. It sometimes failed because it counted the test's *own* connection. Giving the worker's connection a name fixed it. A flaky test can be a wrong test, but find the cause before blaming it.

### Questions

1. What goes wrong if the handler runs inside the claim's transaction?
2. Why is checking `lease_owner` alone not enough?
3. A worker sends an email, then crashes before step 3. What happens now, and what will happen after Phase 3?
4. Why is an unknown job type retried rather than marked dead?
5. Why must signals be blocked before the threads start?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 2, milestone 6: REST API, CI and MVP check

### What changed

- `taskforge api` serves enqueue, status, list and health endpoints.
- `ConnectionPool` shares a few connections between many requests.
- GitHub Actions builds and tests on Linux with GCC and Clang, and builds on macOS.

### The bug: one request could crash the API

- **Symptom:** a body with 100,000 nested brackets ended the process.
- **Cause:** the depth check existed, but the payload was *copied* first. Copying JSON recurses once per level, and the stack ran out.
- **Fix:** move the payload instead of copying it, so the check runs first.
- **Lesson:** validate untrusted input before doing anything else with it. Test with hostile input, not only wrong input.

### Concepts

- **Connection pool.** Opening a connection is slow and PostgreSQL allows about 100. The pool lends each one to a single request at a time.
- **Stale connections.** A database restart breaks every idle connection. The service retries once on a new one, but only when the failure came *before* commit, so nothing can be saved twice.
- **Unknown outcome.** If the connection drops *during* commit, nobody can say whether it was saved. The API reports `outcome_unknown` instead of guessing. An idempotency key makes the retry safe.
- **Liveness and readiness.** `/healthz` asks "should this process be restarted?" and `/readyz` asks "can it do its work?". A database outage should fail only the second.
- **Cursor paging.** "Older than ID 4" stays correct when new jobs arrive. "Skip the first 4" does not.
- **Status codes.** 4xx means the client must change the request. 5xx means it may retry.
- **More than one compiler.** Newer GCC and Clang rejected `{.workers = 4}` because `database_url` had no default. Apple's Clang had said nothing. Testing on Linux before pushing found it.

### Questions

1. Why is retrying after a lost connection safe before commit but not during it?
2. Why does a repeated idempotency key return 200 rather than an error?
3. What happens if the pool is larger than PostgreSQL's connection limit?
4. A client times out waiting for `POST /v1/jobs`. What should it do?
5. Why does the API need its own transaction for each request?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 3: reliability

### What changed

| Failure | What handles it |
|---|---|
| Worker process killed | Its lease expires and a reaper returns the job |
| Worker stalls, then wakes up | Fencing refuses its late result |
| Long job | A heartbeat renews the lease every 10 seconds |
| Handler hangs | Renewal stops after 15 minutes, so another worker takes over |
| Outside service is down | Retries with growing, random waits |
| Job can never succeed | It becomes dead, with its error, and can be retried by hand |
| Deploy | Jobs finish, or are handed back, before a deadline |
| Database goes away briefly | Workers reconnect and still save finished results |

### Concepts

- **Leases.** You cannot tell a dead worker from a slow one. A lease avoids the question: whoever does not renew in time loses the job, dead or not.
- **Fencing token.** `attempts` goes up on every claim and never down. A write must carry the current number, so an old claim can never pass for a new one.
- **Two clocks.** PostgreSQL's clock decides who owns a job. The worker's own clock only makes it give up early, never late.
- **Why random waits.** Without jitter, jobs that failed together retry together. "Full" jitter picks anywhere from zero to the limit.
- **Unknown outcome.** If the connection drops during a commit, the result may or may not be saved. The worker reads the job: `done` with its own attempt number can only be its own work.
- **Cooperative cancellation.** C++ cannot safely kill a thread, so a handler must check. One that refuses is left behind when the process exits.
- **Safe handover.** At shutdown, a job is handed back only once its handler has stopped. Otherwise two copies could run at once.
- **At-least-once, shown.** One test crashes a worker after its effect but before saving. The unprotected effect happens twice and the protected one once.
- **Metric labels.** Every new label value uses memory for ever, so job IDs and client-chosen types are never labels.

### The bug worth telling

Every test passed, and then reading the heartbeat code again showed a gap. It tracked jobs by ID, but one process can hold *two* claims on the same job: an old one whose handler is still running, and a new one. When the old handler returned, it stopped renewals for the new one. The test was written first and failed; the fix was to track the whole claim. See `BUGS_FOUND.md`, number 8.

### Questions

1. A worker is paused for 60 seconds and then continues. Describe everything that happens to its job.
2. Why is checking `lease_owner` without `attempts` not enough? Without `lease_until`?
3. Why must the heartbeat be much shorter than the lease?
4. Where exactly can a crash cause a repeated effect? What would a handler do about it?
5. Two reapers find the same expired job. What happens?
6. Why does a clean shutdown raise `max_attempts` instead of lowering `attempts`?
7. The database is down for 20 seconds. What happens to a job that finished in second 5? What if it is down for 60?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 4: delays, fairness, wake-ups and a dashboard

### What changed

- Claiming looks at one priority at a time, and jobs can be given an exact `run_at`.
- Every tenth claim takes the longest-waiting job.
- New jobs are announced with NOTIFY, and idle workers listen.
- An optional Grafana dashboard shows queues, failures, waits and workers.

Evaluated and left out: per-queue limits and an admin page. See decision 19.

### Concepts

- **An index is only as good as its order.** `(priority, run_at)` is perfect within one priority. Across priorities, future jobs of a high one sit in front of due jobs of a low one. Walking from one distinct value to the next is called a *loose index scan*.
- **Starvation.** Strict priority is a promise to some jobs and a threat to others. A small, fixed share for the oldest job bounds the wait.
- **Hint or guarantee.** NOTIFY is fast but can be lost, and polling is slow but certain. Using both gives speed from one and correctness from the other.
- **Lost wake-up.** Checking for work and then sleeping has a gap between them. Counting wake-ups closes it; a bare signal does not.
- **Thundering herd.** Waking every worker for one job wastes effort. Waking one, which wakes another only if it finds work, scales with the work.
- **Check-then-act.** "Fewer than 5 running? Then claim" is wrong with several workers, because all of them check before any acts. In a trial, a limit of 5 let through up to 32.
- **Counters must start at zero.** The dashboard showed no expired leases after a worker was killed, because Prometheus never saw the counter before the event.

### Questions

1. Why did 100,000 *future* jobs slow down finding a job that was due?
2. What would go wrong if TaskForge used NOTIFY without polling?
3. Why is `pg_notify` called inside the enqueue transaction and not after it?
4. A hundred jobs are added in one transaction. How do four idle workers all wake up?
5. How would you build a correct limit of 5 running jobs across processes? What would it cost?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 5: chaos, benchmarks and performance

### What changed

- A model-based test, network-stall tests and random chaos runs.
- Benchmarks with raw results, and one optimisation that they justified.

### Concepts

- **Find the bottleneck before fixing anything.** The queries looked like the obvious suspect. They were 10% of the time; 90% was network round trips.
- **Round trips.** Six messages at 0.33 ms each cost more than all the SQL. A single statement is already a transaction, so BEGIN and COMMIT around it only add travel.
- **Compare side by side.** Two builds measured an hour apart differed partly because macOS was analysing photos. Taking turns in one session makes such noise hit both.
- **Coordinated omission.** A client that waits for each answer sends less when the server is slow, and so hides the slowness. Measure from when a request *should* have been sent.
- **Question a surprising number.** 10 ms to start a job did not fit 1 ms to add one. The load generator was waking up late and blaming TaskForge.
- **MVCC and vacuum.** An update leaves the old row version behind. Vacuum removes it once no transaction can still see it, so one open transaction blocks cleaning everywhere.
- **Percentiles.** Half of all jobs can be fast while one in a hundred is very slow. An average hides both facts.
- **Model-based testing.** Write the rules as a tiny program, then let random operations look for a difference.
- **Evidence, not proof.** 60 runs without a loss show that these faults, at these timings, are handled. They do not show that a loss is impossible.

### Numbers to know by heart

| | |
|---|---|
| 16 threads, empty handlers | 4,442 jobs/s |
| Start delay at 500 jobs/s | 1.5 ms typical, 3.2 ms at the 99th percentile |
| Gain from single statements | 69 to 76% |
| Chaos | 60 runs, 480 faults, 97,672 jobs, 0 lost |
| Where | Apple M2 laptop, PostgreSQL 16 in Docker |

Always say where they were measured, and that everything shared one laptop.

### Questions

1. Why did removing BEGIN and COMMIT not weaken any guarantee?
2. Why does one open transaction, in a table TaskForge does not use, slow down claiming?
3. Throughput with 16 threads is 5 times that of one, not 16. What limits it?
4. When would you turn NOTIFY off, and what would you lose?
5. Prepared statements were 9 to 12% faster. Why are they not used?
6. How would you find out what limits this system on a real server?
7. "Zero jobs lost": what exactly was tested, and what was not?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 6: release

### What changed

- An orders example that shows the whole idea, and a script that runs it from a fresh clone.
- Formatting and static analysis, checked in CI.
- A security review, which found one leak.
- README, limitations, configuration and changelog.

### Concepts

- **Errors carry data.** PostgreSQL's helpful message quoted the part of the connection string it could not read, which was the password. Check what an error says before logging it.
- **Security is also what you admit.** An API without a login is acceptable if it listens on one computer and the documentation says so plainly.
- **Static analysis needs judgement.** Of 121 findings, a handful were worth fixing. The checks that only argue about taste were switched off, with the reason written down.
- **A clean clone is the real test.** Everything works on the computer where it was written.
- **Documentation is a promise.** Each command in the README was run, and each number can be traced to a file.

### Questions

1. Explain the project in two minutes without notes.
2. Which three things would you tell someone who wants to run this in production?
3. What is the difference between "no job was lost in 60 runs" and "no job can be lost"?

### My notes

_Write the answers, and anything that surprised you, in your own words._

## Phase 7: a web dashboard and readable output

### What changed

- A web page, served by the API, that shows each job moving from waiting to done.
- Logs that read as sentences in a terminal, and stay JSON for machines.
- One command that starts everything.

### Concepts

- **Output has two kinds of reader.** Programs want JSON; people want "Job 7 failed on attempt 2: timeout. Next try in 1.5 s." The program checks whether it writes to a terminal and chooses.
- **Text from others is never HTML.** Anyone can add a job named `<img onerror=...>`. The page uses `textContent`, so it stays text. The Content Security Policy is there in case one place forgets.
- **Counting is not free.** Counting all done jobs would read the whole table every second. Counting among the newest 10,000 has a fixed cost, and the page says that it does so.
- **A log line can be forged.** An error text with a line break could fake a second line, so control characters are replaced.

### Questions

1. Why does the dashboard poll instead of using WebSockets?
2. Why is "Done" not the total of all done jobs, and what would it cost to make it so?
3. What could a hostile job type do if the page used `innerHTML`?

### My notes

_Write the answers, and anything that surprised you, in your own words._
