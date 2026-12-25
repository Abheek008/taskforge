# Changelog

## 0.1.0 (25/12/26)

The first version.

### Added

- Enqueue inside the caller's transaction, with idempotency keys, delays, exact start times and priorities
- Workers with leases, heartbeats, fencing, retries with full jitter, a dead state and graceful shutdown
- A reaper that recovers jobs from workers that died
- LISTEN/NOTIFY to start jobs quickly, with polling as the safety net
- A REST API to add, look up, list, count and retry jobs
- A web dashboard, served by `taskforge api`, to watch, add and retry jobs
- Prometheus metrics and a Grafana dashboard
- Logs as sentences in a terminal and JSON everywhere else; see `TASKFORGE_LOG_FORMAT`
- `taskforge migrate`, `taskforge api` and `taskforge worker`
- Orders and email examples
- `scripts/demo.sh`, which runs the orders example from a fresh clone, and `scripts/start.sh`, which runs the API, the dashboard and a worker
- Unit, integration, model-based, crash and chaos tests, and benchmarks with raw results

### Known limits

See [LIMITATIONS.md](docs/LIMITATIONS.md).
