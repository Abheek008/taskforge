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
| Worker pool and handlers | Done |
| REST API: enqueue, status, list, health | Done |
| Leases, heartbeats, fencing, crash recovery | Done |
| Retries with backoff and jitter, dead jobs, graceful shutdown | Done |
| Delayed jobs, priorities with a fairness rule | Done |
| LISTEN/NOTIFY wake-ups | Done |
| Prometheus metrics, structured logs, Grafana dashboard | Done |
| Benchmarks and chaos report | Done |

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

Other options: `priority` (higher first), `delay` or `run_at` (start later), `queue` and `max_attempts`.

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

A handler returns `Success`, `Retry`, `Permanent` or `Cancelled`; an exception counts as `Retry`. One that takes more than a few seconds should check `context.cancelled()` and return `Cancelled` when it is true.

To build your own worker program, `run_worker_process()` in `taskforge/worker_process.h` also handles signals, logging and metrics.

## What TaskForge guarantees

- **At-least-once.** Once an enqueue commits, the job is kept until it is done or dead, and it may run more than once.
- **Not exactly-once.** If a worker sends an email and dies before saving the result, the job runs again and sends it again. No queue can prevent that for an outside system.
- **So handlers must be idempotent.** Give the outside service a stable key such as `job-<id>`, or record the effect in a table keyed by job ID, in the same transaction as the effect.
- **An idempotency key stops duplicate *jobs*,** not repeated runs of one job.
- **Fencing protects the job's row.** A worker that lost its lease cannot change the job, but nothing can undo an email it already sent.
- **Failures are kept.** A job that runs out of attempts becomes `dead`, with its last error, and can be retried through the API.

This assumes PostgreSQL keeps what it committed, and that at least one worker is running.

## Running it safely

- **Set `idle_in_transaction_session_timeout` on the database.** One forgotten open transaction, even in an unrelated tool, stops PostgreSQL from cleaning up. In a test, throughput was 13 times lower after 60,000 jobs.
- **Watch `oldest_due_job_age_seconds`.** If it keeps growing, jobs arrive faster than they are done.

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
| `TASKFORGE_NOTIFY` | 1 | Announce new jobs, and wake idle workers when one is announced; 0 turns it off. Set it for the API too |
| `TASKFORGE_FAIR_EVERY` | 10 | Every Nth claim takes the longest-waiting job, whatever its priority; 0 turns it off |
| `TASKFORGE_LEASE_MS` | 30000 | How long a job stays with a worker that has gone silent |
| `TASKFORGE_HEARTBEAT_MS` | 10000 | Time between renewals, at most a third of the lease |
| `TASKFORGE_REAP_MS` | 5000 | Time between searches for expired leases |
| `TASKFORGE_MAX_RUNTIME_MS` | 900000 | After this, a job is no longer renewed |
| `TASKFORGE_BACKOFF_BASE_MS` | 1000 | Retry wait: random, up to base × 2^attempt |
| `TASKFORGE_BACKOFF_CAP_MS` | 300000 | Longest retry wait |
| `TASKFORGE_SHUTDOWN_MS` | 25000 | Time allowed for running jobs on shutdown |
| `TASKFORGE_METRICS_PORT` | 9091 | Serves `/metrics` and `/healthz`; 0 turns it off |
| `TASKFORGE_LOG_LEVEL` | `info` | `debug`, `info`, `warning` or `error` |

A second worker on the same machine needs its own `TASKFORGE_METRICS_PORT`.

A running worker reconnects after a database outage, but one that cannot connect when it *starts* prints the reason and exits. Run workers under something that restarts them, such as systemd or Docker's restart policy.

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

### See the dashboard

This starts Prometheus and Grafana, about 640 MB to download the first time:

```bash
docker compose --env-file .env -f deploy/docker-compose.yml --profile monitoring up -d
```

Open <http://127.0.0.1:3000>. It shows the API on port 8080 and workers on ports 9091 and 9092. Nothing is kept between runs. To stop only the monitoring:

```bash
docker compose --env-file .env -f deploy/docker-compose.yml --profile monitoring rm -sf grafana prometheus
```

On Linux, containers cannot reach programs that listen only on `127.0.0.1`. Set `TASKFORGE_HTTP_HOST` to the Docker bridge address, usually `172.17.0.1`, and never to a public one.

### Test

```bash
ctest --preset debug
```

Each database test creates its own database on the server named by `TASKFORGE_TEST_DB` and drops it afterwards. It never touches your development data. Without that setting, database tests are skipped; `TASKFORGE_REQUIRE_DB=1` makes them fail instead. A test that is killed can leave a `taskforge_test_...` database behind, which is safe to drop.

To kill and freeze workers and PostgreSQL while jobs are being posted (it uses its own container):

```bash
tests/chaos/run.sh
```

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
- [Benchmarks](docs/BENCHMARKS.md)
- [Chaos test report](docs/CHAOS.md)
- [Bugs found](BUGS_FOUND.md)
- [Learning log](LEARNING_LOG.md)

## Licence

[MIT](LICENSE)
