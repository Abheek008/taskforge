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
