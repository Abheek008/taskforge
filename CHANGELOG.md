# Changelog

## Unreleased

### Added

- A web dashboard, served by `taskforge api`, to watch, add and retry jobs
- `scripts/start.sh`, which runs everything with one command and replaces a worker that dies
- `GET /v1/queues`, with job counts for each queue
- `take_ms` in the demo email's payload, to watch a job while it runs
- The log events `job_started`, `worker_stopping` and `api_ready`, and `retry_in_ms` in `job_failed`

### Changed

- Logs are sentences in a terminal. Files and pipes still get JSON; see `TASKFORGE_LOG_FORMAT`
- Successful `GET` requests are logged only at the `debug` level

## 0.1.0 (25/12/26)

The first version.

### Added

- Enqueue inside the caller's transaction, with idempotency keys, delays, exact start times and priorities
- Workers with leases, heartbeats, fencing, retries with full jitter, a dead state and graceful shutdown
- A reaper that recovers jobs from workers that died
- LISTEN/NOTIFY to start jobs quickly, with polling as the safety net
- A REST API to add, look up, list and retry jobs
- Prometheus metrics, a Grafana dashboard and structured logs
- `taskforge migrate`, `taskforge api` and `taskforge worker`
- Orders and email examples, and a script that runs the first from a fresh clone
- Unit, integration, model-based, crash and chaos tests, and benchmarks with raw results

### Known limits

See [LIMITATIONS.md](docs/LIMITATIONS.md).
