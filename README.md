# TaskForge

[![CI](https://github.com/Abheek008/taskforge/actions/workflows/ci.yml/badge.svg)](https://github.com/Abheek008/taskforge/actions/workflows/ci.yml)

A durable background job queue in C++20 that lives inside PostgreSQL. A job is saved in the same transaction as the business change that needs it, so there is never one without the other.

**Status:** version 0.1, a learning project. It is tested hard, but nobody has run it in production. Please read the [limitations](docs/LIMITATIONS.md) first.

![TaskForge's Grafana dashboard while one queue's worker is killed and later replaced](docs/images/dashboard.jpg)

*Real traffic on two queues for five minutes. The worker for `reports` was killed, 559 jobs piled up, and a new worker cleared them in half a minute. The dead jobs are of an unknown type, sent on purpose.*

## The problem

A shop saves an order and then has to send an email. Sending it inside the request is slow, and handing it to a separate queue leaves a gap: if the program crashes between the two, there is an order without an email, or an email for an order that was never saved.

If the team already runs PostgreSQL, the queue can live there too, and one transaction covers both:

```cpp
pqxx::work tx{connection};
tx.exec("INSERT INTO orders (id) VALUES ($1)", pqxx::params{order_id});
taskforge::enqueue(tx, {.type = "order_confirmation",
                        .payload = {{"order_id", order_id}},
                        .idempotency_key = "order-confirmation-" + std::to_string(order_id)});
tx.commit();  // both are saved, or neither is
```

There is no other server to run, back up or watch. In exchange, throughput is limited to what one database can do. That is thousands of jobs a second, not millions.

## Quickstart

You need Docker, CMake 3.25+, Ninja, a C++20 compiler and libpq ([how to install them](#install)).

```bash
git clone https://github.com/Abheek008/taskforge.git
cd taskforge
scripts/demo.sh
```

The script starts PostgreSQL, builds TaskForge and runs a small shop. The first build takes a few minutes.

```text
Placing three orders:
  Asha's keyboard: order and job saved together
  Ben's monitor: sold out, so neither order nor job exists
  Chen's mouse: order and job saved together
Starting two workers:
  worker: mail server is down, so Chen's email will be retried
  worker: emailed Asha (attempt 1)
  worker: emailed Chen (attempt 2)
Result: 2 orders, 2 finished jobs, 2 emails
```

Then start the web dashboard and a worker, and try it yourself:

```bash
scripts/start.sh
```

It opens <http://127.0.0.1:8080>. Each "Try it" button saves a real job that works, fails or takes a while, and the page shows what happens to it. Press Ctrl-C to stop.

![The web dashboard: jobs waiting, running, done and dead, with buttons that add demo jobs](docs/images/web-dashboard.jpg)

**See a crash being repaired:** press "Takes 15 seconds", then kill the worker from another terminal. The script starts a new worker, which takes the job over when its 30-second lease runs out and runs it again.

```bash
pkill -9 -f 'taskforge worker'
```

## Features

- **Transactional enqueue** in your own database transaction, with idempotency keys against duplicates
- **Many workers at once** without two of them taking the same job (`FOR UPDATE SKIP LOCKED`)
- **Crash recovery** with leases, heartbeats and a reaper
- **Fencing,** so a worker that stalled cannot overwrite the result of the one that replaced it
- **Retries** with exponential backoff and full jitter, then a dead state that keeps the error
- **Delays and priorities,** with a rule that keeps low priorities from waiting for ever
- **Fast starts** with `LISTEN/NOTIFY`, and polling as the safety net
- **Graceful shutdown** that finishes or hands back running jobs before a deadline
- **Web dashboard** to watch, add and retry jobs, served by the API with nothing else to install
- **REST API,** Prometheus metrics, a Grafana dashboard, and logs as sentences in a terminal or JSON elsewhere

## How it works

```mermaid
flowchart LR
    APP["Your application<br/>its own transaction"] -->|"enqueue(tx, job)"| DB
    HTTP["HTTP clients"] --> API["REST API"] --> DB
    DB[("PostgreSQL<br/>jobs table")]
    subgraph W["Worker process, one or more"]
        T["Worker threads<br/>claim, run, save"]
        H["Heartbeat<br/>renews leases"]
        R["Reaper<br/>recovers lost jobs"]
    end
    T <--> DB
    H --> DB
    R --> DB
```

Processes never talk to each other, only to PostgreSQL. Any of them can die without a handover.

```mermaid
stateDiagram-v2
    [*] --> pending: enqueue
    pending --> running: claim
    running --> done: success
    running --> pending: failure, expired lease or shutdown
    running --> dead: no attempts left, or a permanent failure
    dead --> pending: manual retry
```

A worker claims a job for 30 seconds and renews that lease every 10. If it dies, the lease runs out and another worker takes the job. Every change needs the current owner, attempt number and an unexpired lease. [DESIGN.md](docs/DESIGN.md) explains it all, and [DECISIONS.md](docs/DECISIONS.md) lists what was considered and rejected.

## What it guarantees

- **At-least-once.** Once an enqueue commits, the job is kept until it is done or dead, and it may run more than once.
- **Not exactly-once.** If a worker sends an email and dies before saving the result, the email is sent again. No queue can prevent that for an outside system.
- **So handlers must be idempotent.** Give the outside service a stable key such as `job-<id>`, or record the effect in a table keyed by job ID, in the same transaction.
- **Fencing protects the job's row,** not the outside world. It cannot take back an email.

This assumes that PostgreSQL keeps what it committed and that at least one worker is running.

## Results

Measured on one Apple M2 laptop (8 cores, 8 GB) running everything, with PostgreSQL 16 in Docker: medians of 5 runs, on a `-O2` build. [BENCHMARKS.md](docs/BENCHMARKS.md) has the method, the raw data and the caveats.

| Measurement | Result |
|---|---|
| Jobs per second, 16 threads, empty handlers | 4,442 |
| Wait before a job starts, at 500 jobs/s | 1.5 ms typical, 3.2 ms at the 99th percentile |
| The same with polling only | 236 ms typical, 477 ms at the 99th percentile |
| REST API at a constant 1,000 requests/s | 1.1 ms typical, 2.0 ms at the 99th percentile |
| 10,000 jobs, 8 threads | None claimed twice, none left, in 5 of 5 runs |

**Chaos tests:** 60 random runs injected 480 faults, killing and freezing workers and PostgreSQL while clients kept posting. All 97,672 acknowledged jobs were done and none was lost; about 3% ran more than once, as at-least-once delivery allows. [CHAOS.md](docs/CHAOS.md) says what was tested and what was not.

## Run your own jobs

```cpp
#include "taskforge/config.h"
#include "taskforge/worker_process.h"

int main() {
    taskforge::HandlerRegistry handlers;
    handlers.add("order_confirmation", [](taskforge::JobContext& context) -> taskforge::Result {
        send_email(context.job().payload.at("order_id"));
        return taskforge::Success{};
    });
    // Runs until SIGINT or SIGTERM, and serves /metrics and /healthz.
    return taskforge::run_worker_process(taskforge::load_config(), std::move(handlers));
}
```

A handler returns `Success`, `Retry`, `Permanent` or `Cancelled`, and an exception counts as `Retry`. One that takes more than a few seconds should check `context.cancelled()`. To run workers inside a larger program, use `taskforge::WorkerPool`.

## REST API

For programs that do not use the C++ library. A job posted here is saved in its own transaction.

```bash
./build/debug/taskforge api
```

This also serves the web dashboard at <http://127.0.0.1:8080>.

```bash
curl -i http://127.0.0.1:8080/v1/jobs -H 'Content-Type: application/json' -d '{"type": "email_notification", "payload": {"to": "asha@example.com", "subject": "Hello"}, "idempotency_key": "hello-asha"}'
```

```text
HTTP/1.1 201 Created
Location: /v1/jobs/1

{"created":true,"id":1}
```

You can also look up and list jobs and retry dead ones: see [API.md](docs/API.md). **The API has no login,** so it listens on `127.0.0.1` only.

## Install

macOS:

```bash
brew install cmake ninja libpqxx
```

Ubuntu 24.04 or Debian 13:

```bash
sudo apt install build-essential cmake ninja-build libpq-dev
```

CMake downloads the other libraries at fixed versions and checks their hashes. If libpqxx 8 is not installed, it builds that too.

### Step by step, without the demo script

```bash
cp .env.example .env    # then set your own password in it
```

```bash
docker compose --env-file .env -f deploy/docker-compose.yml up -d --wait
```

```bash
cmake --preset debug && cmake --build --preset debug
```

```bash
set -a; source .env; set +a
```

```bash
./build/debug/taskforge migrate
```

```bash
./build/debug/taskforge worker
```

[CONFIGURATION.md](docs/CONFIGURATION.md) lists every setting, and shows how to start Grafana.

If CMake cannot find PostgreSQL, tell it where libpq is: `cmake --preset debug -DPostgreSQL_ROOT=/path/to/libpq`.

## Test

```bash
ctest --preset debug --parallel 4
```

Each database test makes its own database on the server named by `TASKFORGE_TEST_DB` and removes it afterwards. Without that setting they are skipped, unless `TASKFORGE_REQUIRE_DB=1`.

| Command | What it does |
|---|---|
| `cmake --preset asan` or `tsan` | Builds with sanitizers for memory errors or data races |
| `scripts/check_code.sh` | Checks formatting and looks for likely bugs |
| `tests/chaos/run.sh` | One random chaos run, about 20 seconds |

Every pull request runs all the tests on Linux with GCC, and with Clang under both sanitizer builds, plus the examples and a chaos run. macOS gets a build and the tests that need no database. [TESTING.md](docs/TESTING.md) has the details.

## Before you rely on it

- **Set `idle_in_transaction_session_timeout` on the database.** One forgotten open transaction, even in an unrelated tool, stops PostgreSQL from cleaning up. In a test, throughput was 13 times lower after 60,000 jobs.
- **Run workers under something that restarts them,** such as systemd or Docker. One that cannot connect when it starts prints the reason and exits.
- **Watch `taskforge_oldest_due_job_age_seconds`.** If it keeps growing, jobs arrive faster than they are done.
- **Finished jobs stay in the table** until you delete them.

## What could come next

- Deleting or archiving finished jobs
- Claiming several jobs at once, which doubled the rate for very short jobs in a test
- Limits for each queue across processes
- Authentication for the API

## Technology

C++20, PostgreSQL 16, [libpqxx](https://github.com/jtv/libpqxx), [cpp-httplib](https://github.com/yhirose/cpp-httplib), [nlohmann/json](https://github.com/nlohmann/json), [spdlog](https://github.com/gabime/spdlog), [prometheus-cpp](https://github.com/jupp0r/prometheus-cpp), GoogleTest, CMake, Docker Compose, Grafana and GitHub Actions.

## Documentation

| | |
|---|---|
| [Design](docs/DESIGN.md) | Architecture, SQL and failure handling |
| [Decisions](docs/DECISIONS.md) | Alternatives and trade-offs |
| [Limitations](docs/LIMITATIONS.md) | What it does not do, and security |
| [API](docs/API.md), [Configuration](docs/CONFIGURATION.md) | Reference |
| [Testing](docs/TESTING.md), [Chaos report](docs/CHAOS.md), [Benchmarks](docs/BENCHMARKS.md) | Evidence |
| [Bugs found](BUGS_FOUND.md) | Real defects, their causes and their tests |
| [Learning log](LEARNING_LOG.md), [Changelog](CHANGELOG.md) | History |

## Licence

[MIT](LICENSE)
