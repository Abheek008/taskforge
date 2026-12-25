# Bugs found

Real defects found while building TaskForge, newest first. "Actual" is what was observed, not a guess. Each has a test that fails without its fix, unless noted.

## 14. A mistyped connection string showed its password

- **Failure scenario:** `TASKFORGE_DATABASE_URL` contains a password with a stray `%`, a space or a missing quote.
- **Expected:** A clear error without the password.
- **Actual:** `invalid percent-encoded token: "hunter2%zz"`, on the screen and in the logs.
- **Root cause:** PostgreSQL's client library quotes the part that it could not read, and the message was passed on.
- **Fix:** All connections are opened in one function, which replaces that message.
- **Regression test:** `ConnectionTest.BadConnectionStringDoesNotRevealPassword`
- **How it was found:** The security review before release.

## 13. The load generator measured itself

- **Failure scenario:** Measuring how long a job waits before it starts, at a steady 50 jobs a second.
- **Expected:** About as long as adding and claiming a job take, 1 to 2 ms.
- **Actual:** 10 ms.
- **Root cause:** The generator slept until each job was due, and macOS woke it 5 to 8 ms late. That was counted as TaskForge's delay. A first fix with a semaphore was worse, because its wake-ups were later still.
- **Fix:** One thread watches the clock without sleeping at the end, and the generator reports its own lateness, now 0.01 ms.
- **Regression test:** None. `generator_late_p50_ms` is saved with every run, so it cannot happen unnoticed.
- **How it was found:** The result did not fit the HTTP measurements.

## 12. Shutdown hung when the network silently stopped

- **Failure scenario:** The network stops passing data without closing anything, and the worker is told to stop with a limit of 1 second.
- **Expected:** It gives up after the limit.
- **Actual:** It was still waiting after 10 seconds, and would have waited until the network came back.
- **Root cause:** Handlers had a deadline, but the reaper and heartbeat threads were waited for without one, and they were stuck in a network call.
- **Fix:** Background threads and the API have the same deadline. When it passes, the process exits without them.
- **Regression test:** `NetworkTest.ShutdownKeepsItsDeadlineWhenTheNetworkIsStuck`
- **How it was found:** Writing the network interruption test.

## 11. The dashboard did not show expired leases

- **Failure scenario:** A worker is killed, and its leases expire for the first time since the reaper's process started.
- **Expected:** The dashboard shows them.
- **Actual:** It stayed at 0, although the counter itself said 2.
- **Root cause:** Counters appeared only with their first event. Prometheus measures the change between two readings, and there was no earlier reading.
- **Fix:** Workers publish their counters at zero when they start.
- **The fix was incomplete.** A worker recovers jobs of *every* queue, but published zeros only for its own, so the problem was still there with two queues. It now does so for each queue that it sees in the database.
- **Regression tests:** `MetricsDatabaseTest.RareEventsAreCountedFromZero`, `MetricsTest.RecoveryIsCountedFromZeroForEveryQueueSeen`
- **How it was found:** Killing a worker while watching the new dashboard, and again while taking the picture for the README.

## 10. Future jobs slowed down claiming

- **Failure scenario:** 100,000 jobs scheduled for later at a high priority, and one job due now at a lower one.
- **Expected:** Finding the due job takes a few page reads.
- **Actual:** 1,092 pages and 8 ms for every claim, against 0.1 ms without them.
- **Root cause:** The claim followed the index in order, through every future job of the higher priority.
- **Fix:** Look at one priority at a time.
- **Regression test:** `ClaimTest.FutureJobsOfHigherPriorityAreNotRead`
- **How it was found:** Measuring before Phase 4.

## 9. A crash test ran out of workers and blamed the queue

- **Failure scenario:** `NoJobIsLostUnderRandomKillsAndOutages` on GitHub's slower machines. A worker process was still starting when the simulated outage began.
- **Expected:** All 1,500 jobs finish in time.
- **Actual:** 1,369 were done when the time ran out. None were lost; the rest were still waiting.
- **Root cause:** A worker that cannot connect when it starts exits, by design. The test never started it again, so one worker of three did the remaining work.
- **Fix:** The test restarts ended workers, as a supervisor would, and now always starts one during an outage. The README says that workers need a supervisor.
- **Regression test:** The test itself.
- **How it was found:** CI. It had passed on a faster machine every time.

## 8. An old handler stopped lease renewal for the job's new attempt

- **Failure scenario:** A job loses its lease while its handler is still running. Another thread in the *same* process claims it again. Then the first handler returns.
- **Expected:** The second attempt keeps its lease and finishes.
- **Actual:** Its lease expired, its result was discarded, and the job needed a third attempt.
- **Root cause:** The heartbeat kept held jobs in a map keyed by job ID. The second attempt overwrote the first one's entry, and the first handler then removed it.
- **Fix:** The map and the renew query use the whole claim: job, worker and attempt.
- **Regression test:** `LeasedWorkerTest.LateHandlerDoesNotStopRenewalForNewAttempt`
- **How it was found:** Reviewing the code for gaps after every test had passed.

## 7. A finished job was lost to its worker by a short database outage

- **Failure scenario:** A handler succeeds, and the database connection drops before the result is saved.
- **Expected:** The result is saved once the database is back, while the lease is still valid.
- **Actual:** In Phase 2 the worker logged an error and moved on. The job stayed in `running` for ever.
- **Root cause:** The result was sent once, and nothing recovered running jobs.
- **Fix:** The worker keeps trying until the lease ends. If an earlier try may have been saved, it reads the job to find out. After that, the reaper recovers the job.
- **Regression tests:** `LeasedWorkerTest.ResultIsSavedAfterShortOutage`, `LeasedWorkerTest.SavedResultIsRecognisedWhenReplyIsLost`
- **How it was found:** Known and documented as a Phase 2 limit.

## 6. A nested request crashed the API process

- **Failure scenario:** A client posts a payload with 100,000 nested brackets, well under the size limit.
- **Expected:** 400 with a clear error.
- **Actual:** The process ended with a bus error.
- **Root cause:** The payload was copied before its depth was checked. Copying JSON recurses once per level and overflowed the stack.
- **Fix:** Move the payload instead of copying it, and check its depth first.
- **Regression tests:** `HttpApiTest.RejectsBadEnqueueRequests`, `NewJobTest.LimitsPayloadDepth`
- **How it was found:** A test with hostile input.

## 5. The code did not compile with newer GCC and Clang

- **Failure scenario:** Building on Linux, or any program that writes `{.workers = 4}`.
- **Expected:** A clean build.
- **Actual:** `missing initializer for member 'database_url'`, which is an error in our build.
- **Root cause:** Some fields had no default. Apple's Clang does not warn about that.
- **Fix:** Every field that may be left out has a default.
- **Regression test:** The Linux jobs in CI.

## 4. A test blamed the worker for its own open transaction

- **Failure scenario:** `HoldsNoTransactionWhileHandlerRuns` under load.
- **Expected:** It passes when the worker holds no transaction.
- **Actual:** It failed now and then.
- **Root cause:** It counted every open transaction in the database, including the test's own.
- **Fix:** Give the worker's connections a name and count only those. When the reaper arrived, the test also had to allow for its brief transactions.
- **Regression test:** The test itself; it still catches a transaction left open on purpose.

## 3. Resetting `attempts` on a manual retry would break fencing

- **Failure scenario:** A job dies, someone retries it, and the same worker claims it again. Then the old result arrives.
- **Expected:** The old result is refused.
- **Actual:** In an SQL trial of the original design it was accepted, because worker and attempt number were the same twice.
- **Root cause:** The fencing token was not unique once `attempts` went back to zero.
- **Fix:** `attempts` never goes down. A retry raises `max_attempts` instead.
- **Regression test:** `ReaperTest.OldClaimStaysInvalidAfterManualRetry`
- **How it was found:** Trying the design in SQL before writing any C++.

## 2. The specified idempotent insert was rejected by PostgreSQL

- **Failure scenario:** Any enqueue using `ON CONFLICT (queue, idempotency_key)`.
- **Expected:** A duplicate is ignored.
- **Actual:** `there is no unique or exclusion constraint matching the ON CONFLICT specification`.
- **Root cause:** The unique index is partial, and the statement must repeat its `WHERE` clause.
- **Fix:** Add `WHERE idempotency_key IS NOT NULL`.
- **Regression tests:** `EnqueueTest.DuplicateKeyReturnsFirstJobUnchanged`, `EnqueueTest.ConcurrentDuplicatesCreateOneJob`

## 1. CMake could not find libpq on some Macs

- **Failure scenario:** Configuring on a Mac where Homebrew's `libpq` is the only copy.
- **Expected:** It configures.
- **Actual:** `Could NOT find PostgreSQL (missing: PostgreSQL_LIBRARY)`.
- **Root cause:** Homebrew does not link `libpq` into the usual search path. Another PostgreSQL install hid the problem.
- **Fix:** Ask Homebrew where it is.
- **Regression test:** None automated. It was checked once by hiding the other copies. The macOS job in CI builds on a fresh machine.
