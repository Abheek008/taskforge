# Changelog

## 0.1.0 (not released yet)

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
