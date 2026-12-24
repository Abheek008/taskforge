# TaskForge

A durable background job queue built with C++20 and PostgreSQL. A job can be added in the same database transaction as the business change that needs it, so both are saved or neither is.

**Status: early development.** This is not ready to use.

| Feature | Status |
|---|---|
| Build, pinned dependencies, local PostgreSQL | Done |
| Migrations and final schema | Next |
| Transactional enqueue, claiming, workers, REST API | Planned |
| Heartbeats, retries with backoff, crash recovery, metrics | Planned |

## Setup

You need Docker, CMake 3.25+, Ninja and a C++20 compiler.

macOS:

```bash
brew install cmake ninja libpqxx
```

Ubuntu or Debian (not tested yet):

```bash
sudo apt install build-essential cmake ninja-build libpq-dev
```

If libpqxx 8 is not installed, CMake builds it from source. The first configure downloads the pinned libraries, so it needs a network connection.

### Start the database

```bash
cp .env.example .env
```

Set your own password in `.env`, then run:

```bash
docker compose --env-file .env -f deploy/docker-compose.yml up -d --wait
```

PostgreSQL listens on `127.0.0.1:54329` only.

### Build and test

```bash
cmake --preset debug
```

```bash
cmake --build --preset debug
```

```bash
ctest --preset debug
```

Database tests are **skipped** unless `TASKFORGE_TEST_DB` holds a libpq connection string for a disposable database that already has the schema. The next milestone creates and removes that database automatically.

| Preset | Use |
|---|---|
| `debug` | Everyday work |
| `asan` | Memory errors and undefined behaviour |
| `tsan` | Data races |
| `release` | Benchmarks: optimised, with debug symbols |

### If CMake cannot find PostgreSQL

On macOS, CMake asks Homebrew where `libpq` is. If yours is somewhere else, set `PostgreSQL_ROOT`:

```bash
cmake --preset debug -DPostgreSQL_ROOT=/path/to/libpq
```

## Documentation

- [Design](docs/DESIGN.md)
- [REST API](docs/API.md)
- [Testing](docs/TESTING.md)
- [Decisions](docs/DECISIONS.md)
- [Learning log](LEARNING_LOG.md)

## Licence

[MIT](LICENSE)
