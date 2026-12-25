# TaskForge REST API

Status: approved design. The README lists what is implemented so far.

- Base path `/v1`. Requests and responses are JSON; times are UTC in ISO 8601.
- There is **no authentication**. The server listens on `127.0.0.1` by default.
- An API enqueue runs in its own transaction. It is not atomic with changes your application makes elsewhere; use the C++ library for that.

| Method and path | Purpose |
|---|---|
| `POST /v1/jobs` | Enqueue |
| `GET /v1/jobs/{id}` | Job status |
| `GET /v1/jobs` | List jobs |
| `POST /v1/jobs/{id}/retry` | Retry a dead job |
| `GET /v1/queues` | Job counts for each queue |
| `GET /` | The web dashboard, which uses only the routes above |
| `GET /healthz` | Process is alive |
| `GET /readyz` | Process can reach the database |
| `GET /metrics` | Prometheus text format |

## Enqueue: `POST /v1/jobs`

```json
{
  "queue": "email",
  "type": "order_confirmation",
  "payload": {"order_id": 42},
  "priority": 0,
  "delay_ms": 0,
  "max_attempts": 5,
  "idempotency_key": "order-confirm-42"
}
```

| Field | Rule |
|---|---|
| `type` | Required, 1–128 characters |
| `queue` | 1–128 characters, default `default` |
| `payload` | JSON object, default `{}`, at most 64 levels deep, no NUL characters |
| `priority` | -1000 to 1000, default 0; higher runs first, apart from the [fairness rule](DESIGN.md#order-and-fairness) |
| `delay_ms` | 0 to 366 days, default 0 |
| `run_at` | UTC time such as `2026-12-26T10:00:00Z`, within 366 days, instead of `delay_ms`. A past time means now |
| `max_attempts` | 1–100, default 5 |
| `idempotency_key` | 1–255 characters, optional but recommended |

Unknown fields are rejected, so a misspelled `idempotency_key` cannot be silently ignored.

**201 Created** for a new job, with a `Location` header. **200 OK** if the key already exists; the original job is returned unchanged.

```json
{"id": 1001, "created": true}
```

## Get a job: `GET /v1/jobs/{id}`

```json
{
  "id": 1001,
  "queue": "email",
  "type": "order_confirmation",
  "payload": {"order_id": 42},
  "status": "running",
  "priority": 0,
  "attempts": 2,
  "max_attempts": 5,
  "run_at": "2026-12-26T10:00:04.120Z",
  "lease_owner": "host-4312-9f2c11ab",
  "lease_until": "2026-12-26T10:00:35.300Z",
  "heartbeat_at": "2026-12-26T10:00:05.300Z",
  "idempotency_key": "order-confirm-42",
  "last_error": "SMTP timeout",
  "created_at": "2026-12-26T10:00:00.000Z",
  "updated_at": "2026-12-26T10:00:05.300Z",
  "started_at": "2026-12-26T10:00:05.300Z",
  "completed_at": null
}
```

## List jobs: `GET /v1/jobs`

Query parameters: `queue`, `status`, `limit` (1–100, default 50) and `cursor`. Newest first.

```json
{"jobs": [{"id": 1001, "queue": "email", "type": "order_confirmation", "status": "dead"}], "next_cursor": "1001"}
```

List items contain every job field except `payload`. `next_cursor` is `null` on the last page. Pages continue from an ID rather than an offset, so new jobs do not shift them. Filtering for a rare status other than `dead` may scan many rows.

## Count jobs: `GET /v1/queues`

```json
{
  "queues": [
    {"queue": "email", "pending": 12, "scheduled": 3, "running": 4, "dead": 1, "recent_done": 950, "oldest_due_seconds": 0.8}
  ],
  "recent_jobs": 10000
}
```

`scheduled` is the part of `pending` that is not due yet. `recent_done` counts only the newest `recent_jobs` jobs of all queues, because no index covers done jobs and there can be millions. `oldest_due_seconds` is how long the longest-waiting job has been due, or 0.

With 1.1 million jobs, 100,000 of them pending, this took about 10 ms on a laptop.

## Retry a dead job: `POST /v1/jobs/{id}/retry`

Send `{"extra_attempts": 5}` (1–100), or `{}` for the default of 5. The `Content-Type` must be `application/json`.

**200 OK** returns the job, now `pending`. `attempts` is not reset; `max_attempts` becomes `attempts + extra_attempts`. If two people retry at once, one succeeds and the other receives 409.

## Health

- `GET /healthz` returns 200 `{"status": "ok"}` without touching the database, so a database outage does not cause pointless restarts.
- `GET /readyz` returns 200, or 503 if the database cannot be reached.

## Errors

```json
{"error": {"code": "invalid_field", "message": "type is required", "field": "type"}}
```

| Status | Code | Meaning |
|---|---|---|
| 400 | `invalid_json`, `invalid_field`, `unknown_field` | Fix the request |
| 404 | `not_found` | No such job or route |
| 409 | `not_dead` | Only dead jobs can be retried |
| 413 | `payload_too_large` | Body is over 256 KiB |
| Other 4xx | `http_error` | The request was malformed at the HTTP level |
| 415 | `unsupported_media_type` | Send `application/json` |
| 500 | `internal` | Unexpected; details are logged, not returned |
| 503 | `unavailable` | Database unavailable, busy or too slow; nothing was written |
| 503 | `outcome_unknown` | Connection failed during commit; the job may exist |

After `outcome_unknown` or a client timeout, enqueue again with the **same idempotency key**. Without one, that can create a second job. For a retry of a dead job, look at the job first.
