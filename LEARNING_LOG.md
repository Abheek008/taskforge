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
