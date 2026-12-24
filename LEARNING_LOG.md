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
