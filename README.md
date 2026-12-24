# TaskForge

[![CI](https://github.com/Abheek008/taskforge/actions/workflows/ci.yml/badge.svg)](https://github.com/Abheek008/taskforge/actions/workflows/ci.yml)

A durable background job queue built with C++20 and PostgreSQL. A job can be added in the same database transaction as the business change that needs it, so both are saved or neither is.

**Status: early development.** This is not ready to use.

| Feature | Status |
|---|---|
| Build, pinned dependencies, local PostgreSQL | Done |
| Schema, migrations, test databases | Done |
| Job model and transactional enqueue | Done |
| Concurrent job claiming | Done |
| Worker pool, handlers, fixed-delay retries | Done |
| REST API: enqueue, status, list, health | Done |
| Heartbeats, backoff, crash recovery, dead-job retry, metrics | Planned |

## Enqueue a job

```cpp
#include "taskforge/client.h"

pqxx::work tx{connection};
tx.exec("INSERT INTO orders (id) VALUES ($1)", pqxx::params{order_id});
taskforge::enqueue(tx, {.type = "order_confirmation",
                        .payload = {{"order_id", order_id}},
                        .idempotency_key = "order-confirm-" + std::to_string(order_id)});
tx.commit();  // the order and the job are saved together
```

If the transaction rolls back, neither exists. This works only when the `jobs` table is in the same database as your own tables.

## Run jobs

```cpp
#include "taskforge/worker.h"

taskforge::HandlerRegistry handlers;
handlers.add("order_confirmation", [](taskforge::JobContext& context) -> taskforge::Result {
    send_email(context.job().payload.at("order_id"));
    return taskforge::Success{};
});

taskforge::WorkerPool pool({.database_url = database_url, .workers = 4}, std::move(handlers));
pool.start();
// ...
pool.stop();  // finishes running jobs first
```

A handler returns `Success`, `Retry` or `Permanent`; an exception counts as `Retry`. **A job can run more than once, so its effects must be safe to repeat.**

**Current limit:** if a worker process dies while running a job, that job stays in `running`. Crash recovery is planned.

## Setup

You need Docker, CMake 3.25+, Ninja and a C++20 compiler.

macOS:

```bash
brew install cmake ninja libpqxx
```

Ubuntu 24.04 or Debian 13:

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

### Build

```bash
cmake --preset debug
```

```bash
cmake --build --preset debug
```

### Create the schema

Load the settings from `.env` into your shell, then migrate:

```bash
set -a; source .env; set +a
```

```bash
./build/debug/taskforge migrate
```

This is safe to repeat: it applies only what is missing. If the database already has a `jobs` table that TaskForge did not create, it stops and changes nothing.

### Try the example

It queues three simulated emails, runs them, and shows a success, a retry and a permanent failure:

```bash
./build/debug/taskforge_email_example
```

To run a worker until you press Ctrl-C:

```bash
./build/debug/taskforge worker
```

| Setting | Default | Meaning |
|---|---|---|
| `TASKFORGE_QUEUE` | `default` | Queue to serve |
| `TASKFORGE_WORKERS` | 4 | Threads, 1 to 64, each with one connection |
| `TASKFORGE_POLL_MS` | 500 | Wait between checks when the queue is empty |
| `TASKFORGE_LEASE_MS` | 30000 | Lease recorded on each claim |

### Use the REST API

Start the API and a worker in two terminals:

```bash
./build/debug/taskforge api
```

```bash
./build/debug/taskforge worker
```

Then queue a job, and look it up with the ID you get back:

```bash
curl -i http://127.0.0.1:8080/v1/jobs -H 'Content-Type: application/json' -d '{"type": "email_notification", "payload": {"to": "asha@example.com", "subject": "Hello"}, "idempotency_key": "hello-asha"}'
```

```bash
curl http://127.0.0.1:8080/v1/jobs/1
```

The API has no authentication, so it listens on `127.0.0.1` by default. A job posted here is saved in its own transaction; to save a job together with your own data, use the C++ library. See [the API reference](docs/API.md).

| Setting | Default | Meaning |
|---|---|---|
| `TASKFORGE_HTTP_HOST` | `127.0.0.1` | Address to listen on |
| `TASKFORGE_HTTP_PORT` | 8080 | Port |
| `TASKFORGE_API_POOL_SIZE` | 8 | Database connections, 1 to 64 |

### Test

```bash
ctest --preset debug
```

Each database test creates its own database on the server named by `TASKFORGE_TEST_DB` and drops it afterwards. It never touches your development data. Without that setting, database tests are skipped; `TASKFORGE_REQUIRE_DB=1` makes them fail instead. A test that is killed can leave a `taskforge_test_...` database behind, which is safe to drop.

| Preset | Use |
|---|---|
| `debug` | Everyday work |
| `asan` | Memory errors and undefined behaviour |
| `tsan` | Data races |
| `release` | Benchmarks: optimised, with debug symbols |

### Changing the schema

Add the next numbered file to `migrations/`, such as `003_add_something.sql`, and rebuild. Never edit a migration that has been applied; `migrate` detects that and refuses to run.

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
