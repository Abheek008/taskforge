# Configuration

Settings are environment variables. They are read once at start, and a wrong value stops the program with a message that names the setting but never shows its value.

## Connection

| Setting | Default | Meaning |
|---|---|---|
| `TASKFORGE_DATABASE_URL` | Required | PostgreSQL connection string. Add `connect_timeout=5`, and on a network `keepalives_idle=10 keepalives_interval=5 keepalives_count=3`, so that lost connections are noticed |
| `TASKFORGE_LOG_LEVEL` | `info` | `debug`, `info`, `warning` or `error` |
| `TASKFORGE_LOG_FORMAT` | `auto` | `text` writes sentences, `json` one JSON object per line, and `auto` sentences in a terminal and JSON everywhere else |
| `TASKFORGE_NOTIFY` | 1 | Announce new jobs, and wake idle workers when one is announced; 0 turns it off. Set the same value for the API and the workers |
| `TASKFORGE_HTTP_HOST` | `127.0.0.1` | Address for the API and for `/metrics` |

## API

| Setting | Default | Meaning |
|---|---|---|
| `TASKFORGE_HTTP_PORT` | 8080 | Port |
| `TASKFORGE_API_POOL_SIZE` | 8 | Database connections, 1 to 64 |

## Workers

| Setting | Default | Meaning |
|---|---|---|
| `TASKFORGE_QUEUE` | `default` | Queue to serve; run one process for each queue |
| `TASKFORGE_WORKERS` | 4 | Threads, 1 to 64 |
| `TASKFORGE_POLL_MS` | 500 | Wait between checks when the queue is empty |
| `TASKFORGE_FAIR_EVERY` | 10 | Every Nth claim takes the longest-waiting job, whatever its priority; 0 turns it off |
| `TASKFORGE_LEASE_MS` | 30000 | How long a job stays with a worker that has gone silent |
| `TASKFORGE_HEARTBEAT_MS` | 10000 | Time between renewals, at most a third of the lease |
| `TASKFORGE_REAP_MS` | 5000 | Time between searches for expired leases |
| `TASKFORGE_MAX_RUNTIME_MS` | 900000 | After this, a job is no longer renewed |
| `TASKFORGE_BACKOFF_BASE_MS` | 1000 | Retry wait: random, up to base × 2^attempt |
| `TASKFORGE_BACKOFF_CAP_MS` | 300000 | Longest retry wait |
| `TASKFORGE_SHUTDOWN_MS` | 25000 | Time allowed for stopping; also used by the API |
| `TASKFORGE_METRICS_PORT` | 9091 | Serves `/metrics` and `/healthz`; 0 turns it off. A second worker on the same machine needs another port |

A worker process uses its number of threads plus 3 connections. PostgreSQL allows 100 in total by default.

## Tests

| Setting | Meaning |
|---|---|
| `TASKFORGE_TEST_DB` | Server on which tests create and remove their own databases |
| `TASKFORGE_REQUIRE_DB` | 1 makes database tests fail instead of being skipped |

## Web dashboard

`taskforge api` serves it at its own address, so it needs no settings. `scripts/start.sh` runs the API and one worker together.

## Grafana

This starts Prometheus and Grafana, about 640 MB to download the first time:

```bash
docker compose --env-file .env -f deploy/docker-compose.yml --profile monitoring up -d
```

Open <http://127.0.0.1:3000>. It shows the API on port 8080 and workers on ports 9091 and 9092. Nothing is kept between runs. To stop only the monitoring:

```bash
docker compose --env-file .env -f deploy/docker-compose.yml --profile monitoring rm -sf grafana prometheus
```

On Linux, containers cannot reach programs that listen only on `127.0.0.1`. Set `TASKFORGE_HTTP_HOST` to the Docker bridge address, usually `172.17.0.1`, and never to a public one. This has not been tried.

## Changing the schema

Add the next numbered file to `migrations/`, such as `003_add_something.sql`, and rebuild: the SQL is part of the program. Never edit a migration that has been applied; `migrate` notices and refuses to run. It also refuses a database that already has a `jobs` table which TaskForge did not create.
