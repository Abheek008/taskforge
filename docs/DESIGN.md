# TaskForge design

Status: approved design. The README lists what is implemented so far.

TaskForge is a durable background job queue that lives inside PostgreSQL. A job can be inserted in the same transaction as the business change that needs it, so both commit or neither does. Delivery is **at-least-once**: a job can run more than once, so handlers must be idempotent.

## 1. System architecture

```mermaid
flowchart TB
    APP["Application code<br/>caller-owned transaction"]
    CLIENT["HTTP client"]

    subgraph API["API process"]
        HTTP["REST server"]
        SVC["Job service"]
        POOL["Connection pool"]
        HTTP --> SVC --> POOL
    end

    subgraph WP["Worker process, one or more"]
        THREADS["Worker threads<br/>claim, run, finish"]
        REG["Handler registry"]
        FAIL["Retry and failure manager"]
        HB["Lease and heartbeat manager"]
        MAINT["Maintenance thread<br/>reaper and depth sampler"]
        THREADS --> REG
        THREADS --> FAIL
        THREADS -.->|"held jobs"| HB
    end

    REPO["Job repository<br/>SQL functions"]
    DB[("PostgreSQL 16<br/>jobs table")]
    PROM["Prometheus"]

    CLIENT --> HTTP
    APP -->|"enqueue(tx, job)"| REPO
    POOL --> REPO
    THREADS --> REPO
    FAIL --> REPO
    HB --> REPO
    MAINT --> REPO
    REPO --> DB
    PROM -.->|"/metrics"| API
    PROM -.->|"/metrics"| WP
```

PostgreSQL is the only coordination point. Processes never talk to each other, so any of them can die without a handover.

| Component | Responsibility | Must not do |
|---|---|---|
| REST API server | Parse, validate limits, map results to HTTP | Contain SQL or job rules |
| Job service | Validate input, own transactions for API calls, count metrics | Know about HTTP |
| Job repository | One function per SQL statement, taking a transaction | Open, commit or roll back |
| Worker pool | Claim, run and finish jobs on N threads | Hold a transaction while a handler runs |
| Handler registry | Map job type to handler; read-only after start | Change while workers run |
| Lease and heartbeat manager | Renew leases for held jobs, cancel lost ones | Decide ownership from local clocks |
| Retry and failure manager | Classify failures, compute backoff | Sleep; delays live in `run_at` |
| Reaper | Return expired jobs to pending or dead | Assume it is the only reaper |
| Metrics and logging | Counters, histograms, structured logs | Act as the source of truth |
| Configuration | Read and validate environment once at start | Be read again later |

The binary is `taskforge`, with subcommands `migrate`, `api` and `worker`. API and workers are separate processes so that killing a worker never takes down the API. Real handlers are compiled into an application's own worker binary, which links `taskforge_core`; the bundled `worker` contains only demo handlers.

### Dependencies

| Dependency | Purpose |
|---|---|
| libpqxx (over libpq) | PostgreSQL connections, transactions, parameters |
| cpp-httplib | REST API, plus `/metrics` and health on workers |
| nlohmann/json | Payloads and API bodies |
| spdlog | Levelled, structured logs |
| prometheus-cpp, **core library only** | Counters, histograms and text output. cpp-httplib serves them, so its bundled web server is not needed |
| GoogleTest | Tests only |
| Docker Compose, CMake, Ninja, GitHub Actions | Database, build and CI |

Libraries are pinned by version and hash. CI builds libpqxx 8 from source because the code uses its current `exec(query, params)` form; a local Homebrew copy is accepted.

## 2. Database

### `001_create_jobs.sql`

```sql
CREATE TABLE jobs (
    id              BIGINT      GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    queue           TEXT        NOT NULL DEFAULT 'default',
    type            TEXT        NOT NULL,
    payload         JSONB       NOT NULL DEFAULT '{}',
    status          TEXT        NOT NULL DEFAULT 'pending',
    priority        INTEGER     NOT NULL DEFAULT 0,
    attempts        INTEGER     NOT NULL DEFAULT 0,
    max_attempts    INTEGER     NOT NULL DEFAULT 5,
    run_at          TIMESTAMPTZ NOT NULL DEFAULT now(),
    lease_owner     TEXT,
    lease_until     TIMESTAMPTZ,
    heartbeat_at    TIMESTAMPTZ,
    idempotency_key TEXT,
    last_error      TEXT,
    created_at      TIMESTAMPTZ NOT NULL DEFAULT now(),
    updated_at      TIMESTAMPTZ NOT NULL DEFAULT now(),
    started_at      TIMESTAMPTZ,
    completed_at    TIMESTAMPTZ,

    CONSTRAINT jobs_status_valid    CHECK (status IN ('pending','running','done','dead')),
    CONSTRAINT jobs_queue_length    CHECK (char_length(queue) BETWEEN 1 AND 128),
    CONSTRAINT jobs_type_length     CHECK (char_length(type) BETWEEN 1 AND 128),
    CONSTRAINT jobs_key_length      CHECK (char_length(idempotency_key) BETWEEN 1 AND 255),
    CONSTRAINT jobs_payload_object  CHECK (jsonb_typeof(payload) = 'object'),
    CONSTRAINT jobs_attempts_valid  CHECK (max_attempts > 0 AND attempts BETWEEN 0 AND max_attempts),
    CONSTRAINT jobs_pending_budget  CHECK (status <> 'pending' OR attempts < max_attempts),
    CONSTRAINT jobs_lease_state     CHECK (
        (status = 'running') = (lease_owner IS NOT NULL)
        AND (status = 'running') = (lease_until IS NOT NULL)
        AND (status = 'running') = (heartbeat_at IS NOT NULL)),
    CONSTRAINT jobs_completed_state CHECK (
        (status IN ('done','dead')) = (completed_at IS NOT NULL))
) WITH (fillfactor = 80);
```

### `002_indexes.sql`

```sql
CREATE INDEX jobs_claim ON jobs (queue, priority DESC, run_at, id) WHERE status = 'pending';
CREATE INDEX jobs_running ON jobs (id) WHERE status = 'running';
CREATE INDEX jobs_dead ON jobs (queue, id) WHERE status = 'dead';
CREATE UNIQUE INDEX jobs_idempotency ON jobs (queue, idempotency_key) WHERE idempotency_key IS NOT NULL;
```

### Fields that need explaining

| Field | Meaning |
|---|---|
| `id` | 64-bit identity primary key. Not a secret and not proof of order |
| `attempts` | Total claims so far. **Never decreases**, so it doubles as the fencing token |
| `max_attempts` | Attempt budget. Raised, never lowered, by manual retry and clean release |
| `run_at` | Earliest start time. Serves both delayed jobs and retry backoff |
| `lease_owner` | Worker process: host, PID and a random suffix chosen at start |
| `lease_until` | When the claim lapses, in database time |
| `heartbeat_at` | Last renewal, for diagnosing slow or hung jobs |
| `updated_at` | Last state transition; heartbeats leave it alone |
| `started_at` | Start of the latest attempt |
| `completed_at` | When the job became done or dead |

There are no foreign keys. A job refers to business data through its payload, and the queue must work with any application schema. An effects table should not reference `jobs` either, because it has to outlive deleted jobs.

The state checks make impossible rows impossible: a running job always has an owner and lease, a finished job always has a completion time, and a pending job always has an attempt left.

### Indexes

| Index | Query it serves | Why this shape |
|---|---|---|
| Primary key | Every update by ID, `GET /v1/jobs/{id}`, listing | |
| `jobs_claim` | Claim, pending depth | Column order matches `WHERE queue` then `ORDER BY`. Partial, so finished jobs cost nothing |
| `jobs_running` | Reaper, running depth | Holds only running rows, so it stays about as small as the number of worker slots |
| `jobs_dead` | Listing dead jobs by queue, dead count | Small, and used when something is wrong |
| `jobs_idempotency` | Duplicate detection | Unique, and skips jobs without a key |

### Bloat

PostgreSQL never updates in place. Each claim, heartbeat and completion leaves a dead row version for vacuum to remove.

- **Heartbeats avoid index writes.** `lease_until` is deliberately not indexed. An update that touches no indexed column can be a heap-only (HOT) update. In a small scratch test on PostgreSQL 17, 91% of heartbeats were HOT with this design and 0% with an index on `lease_until`. The heap was not smaller in that short run.
- `fillfactor = 80` leaves room on each page for those new versions.
- PostgreSQL's default autovacuum keeps up: 300,000 jobs at 2,500 a second left claims as fast as before.
- Finished jobs are never removed yet, so the table grows. A cleanup task would also end idempotency protection for the jobs it deletes. It costs about 160 bytes for each job, and does not slow down claims.
- **A long transaction anywhere in the database is the main operational danger.** It stops vacuum, finished jobs stay in the claim index, and every claim steps over them. In a test, throughput fell 13 times after 60,000 jobs. Set `idle_in_transaction_session_timeout`.

## 3. Job lifecycle

```mermaid
stateDiagram-v2
    [*] --> pending: enqueue
    pending --> running: claim
    running --> running: heartbeat
    running --> done: complete
    running --> pending: fail with attempts left
    running --> pending: lease expired with attempts left
    running --> pending: clean release at shutdown
    running --> dead: permanent failure or no attempts left
    running --> dead: lease expired with no attempts left
    dead --> pending: manual retry
    done --> [*]
```

Each transition is one SQL statement in one short transaction. Any other transition is a bug.

| Transition | Done by | Guard | Changes |
|---|---|---|---|
| none → pending | Enqueue, in the **caller's** transaction | Key not already used | Insert |
| pending → running | Worker claim | Due, row lock obtained | `attempts + 1`, owner, lease, `started_at` |
| running → running | Heartbeat | Owner and attempt match | `lease_until`, `heartbeat_at` |
| running → done | Worker complete | Owner and attempt match | Clear lease, `completed_at` |
| running → pending | Worker fail | Match, attempts left | `run_at` plus backoff, `last_error` |
| running → dead | Worker fail | Match, and permanent or exhausted | `completed_at`, `last_error` |
| running → pending or dead | Reaper | Lease expired | As for fail |
| running → pending | Worker release | Owner and attempt match | `max_attempts + 1`, due now |
| dead → pending | Operator | Status is dead | `max_attempts = attempts + extra` |

What happens when:

- **A job is enqueued:** it is invisible to workers until the surrounding transaction commits.
- **A worker claims it:** the claim commits before the handler starts, so no lock is held while it runs.
- **It succeeds:** a guarded update marks it done.
- **It fails:** it returns to pending with a delay, or becomes dead.
- **The worker crashes:** nothing happens until the lease expires. The reaper then returns the job.
- **A lease expires but the reaper has not run:** the worker has already lost the job. It can no longer renew, finish or release it.
- **Attempts run out:** the job becomes dead, stays in the table with `last_error`, and waits for a person.

## 4. Concurrency and correctness

### Claim

```sql
WITH RECURSIVE levels (level) AS (        -- priorities that have pending jobs, highest first
    (SELECT priority FROM jobs WHERE queue = $1 AND status = 'pending'
     ORDER BY priority DESC LIMIT 1)
    UNION ALL
    SELECT (SELECT priority FROM jobs
            WHERE queue = $1 AND status = 'pending' AND priority < level
            ORDER BY priority DESC LIMIT 1)
    FROM levels WHERE level IS NOT NULL
),
claimed AS (
    SELECT claimed_id
    FROM levels CROSS JOIN LATERAL (
        SELECT id AS claimed_id FROM jobs
        WHERE queue = $1 AND status = 'pending' AND priority = level AND run_at <= now()
        ORDER BY run_at, id
        LIMIT $2
        FOR UPDATE SKIP LOCKED
    ) AS due
    WHERE level IS NOT NULL
    LIMIT $2
)
UPDATE jobs
SET status = 'running', attempts = attempts + 1,
    lease_owner = $3, lease_until = now() + $4 * interval '1 ms',
    heartbeat_at = now(), started_at = now(), updated_at = now()
FROM claimed
WHERE id = claimed_id
RETURNING ...;  -- every column, read into a Job
```

- **Why `SKIP LOCKED`:** with plain `FOR UPDATE`, every worker would queue behind the same first row. Skipping locked rows gives concurrent workers different jobs without waiting.
- **Why two workers cannot win the same job:** the row lock allows one claimer at a time. After it commits, the status is `running`; PostgreSQL rechecks the condition on the newest row version, so a later claimer no longer matches.
- **When locks are released:** at commit, rollback or connection loss. If the worker dies before commit, the job is still pending.
- **Why leases as well:** a row lock lasts only as long as its transaction. Holding one while a handler runs would tie up a connection and block vacuum. The lock protects the instant of claiming; the lease protects the period of work.
- **Order:** roughly by priority, then due time. Locked jobs are skipped, so it is not strict FIFO, and `RETURNING` order is not guaranteed, so a batch is sorted in memory.

- **Why one priority at a time:** the index is ordered by priority, then due time. A plain `ORDER BY priority DESC, run_at` reads every *future* job of a high priority before it reaches a due job of a lower one. With 100,000 such jobs that was 1,092 pages in a trial. Within one priority, the search stops at the first job that is not due, and the same trial read 17. The cost grows with the number of different priorities that have pending jobs, so use a few levels, not hundreds.

### Order and fairness

Jobs run by priority, then due time. Strict priority lets a steady stream of important jobs block the others for ever, so every tenth claim (`TASKFORGE_FAIR_EVERY`) takes the job that has been due longest, at any priority. A low-priority job can therefore wait long, but not for ever, and about 10% of the work goes to the longest-waiting jobs.

That query offers the longest-due job of each priority, and locks only the oldest of them. If another worker takes that one first, the claim falls back to the normal order.

### Zombies and fencing

A zombie is a worker that stalls, loses its lease and then wakes up believing it still owns the job. Database time cannot stop it from *running*, but fencing stops it from *writing*.

```sql
-- complete
UPDATE jobs
SET status = 'done', completed_at = now(), updated_at = now(),
    lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
WHERE id = $1 AND lease_owner = $2 AND attempts = $3
  AND status = 'running' AND lease_until > now();

-- fail: $4 permanent, $5 delay in ms, $6 error
UPDATE jobs
SET status       = CASE WHEN $4 OR attempts >= max_attempts THEN 'dead' ELSE 'pending' END,
    completed_at = CASE WHEN $4 OR attempts >= max_attempts THEN now() END,
    run_at       = CASE WHEN $4 OR attempts >= max_attempts THEN run_at
                        ELSE now() + $5 * interval '1 ms' END,
    last_error   = left($6, 4096), updated_at = now(),
    lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
WHERE id = $1 AND lease_owner = $2 AND attempts = $3
  AND status = 'running' AND lease_until > now()
RETURNING status;
```

Zero rows changed means ownership was lost. The worker discards its result and logs it.

The token works only because `attempts` never goes down. If a manual retry reset it to zero, the same worker could hold the same owner and attempt number twice, and an old completion would be accepted. Manual retry therefore raises the budget instead:

```sql
UPDATE jobs
SET status = 'pending', max_attempts = attempts + $2, run_at = now(),
    completed_at = NULL, updated_at = now()
WHERE id = $1 AND status = 'dead'
RETURNING id;
```

`last_error` is kept as history. One cost: backoff continues from the higher attempt number, so a job that fails again after a manual retry waits longer.

### Heartbeat, release and reaper

```sql
-- heartbeat: one statement for every job this process holds
UPDATE jobs j
SET lease_until = now() + $4 * interval '1 ms', heartbeat_at = now()
FROM unnest($1::bigint[], $2::int[]) AS h(id, attempts)
WHERE j.id = h.id AND j.attempts = h.attempts
  AND j.lease_owner = $3 AND j.status = 'running' AND j.lease_until > now()
RETURNING j.id, j.lease_owner, j.attempts;

-- clean release: gives the interrupted attempt back
UPDATE jobs
SET status = 'pending', max_attempts = max_attempts + 1, run_at = now(),
    updated_at = now(), lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
WHERE id = $1 AND lease_owner = $2 AND attempts = $3
  AND status = 'running' AND lease_until > now();

-- reaper: $1 batch, $2 cap seconds, $3 base seconds
WITH e AS (
    SELECT id FROM jobs
    WHERE status = 'running' AND lease_until <= now()
    ORDER BY lease_until LIMIT $1
    FOR UPDATE SKIP LOCKED
)
UPDATE jobs j
SET status       = CASE WHEN attempts >= max_attempts THEN 'dead' ELSE 'pending' END,
    completed_at = CASE WHEN attempts >= max_attempts THEN now() END,
    run_at       = CASE WHEN attempts >= max_attempts THEN run_at
                        ELSE now() + random() * least($2, $3 * power(2, least(attempts, 20)))
                             * interval '1 s' END,
    last_error   = 'lease expired; the worker ' || lease_owner || ' stopped responding',
    updated_at   = now(),
    lease_owner = NULL, lease_until = NULL, heartbeat_at = NULL
FROM e WHERE j.id = e.id
RETURNING j.id, j.queue, j.type, j.status, j.attempts;
```

A worker tracks jobs by claim, meaning job, owner and attempt, because one process can hold an old and a new claim on the same job. Any claim missing from the heartbeat result is lost, and its handler is cancelled. Several reapers can run at once. The reaper never waits for a row lock, so it cannot deadlock with a multi-row heartbeat.

All statements run under READ COMMITTED. Under REPEATABLE READ a claim fails with a serialization error when a job it sees as pending has just been taken, instead of moving on to the next. `ClaimTest.IsolationLevelDecidesWhatHappensToATakenJob` shows both.

## 5. Transactional enqueue

```cpp
struct NewJob {
    std::string queue = "default";
    std::string type;
    nlohmann::json payload = nlohmann::json::object();
    int priority = 0;
    int max_attempts = 5;
    std::chrono::milliseconds delay{0};
    std::optional<std::string> idempotency_key;
};
struct EnqueueResult { std::int64_t id; bool created; };

// Runs inside the caller's transaction. Never commits or rolls back.
EnqueueResult enqueue(pqxx::transaction_base& tx, const NewJob& job);
```

```cpp
pqxx::work tx{connection};
tx.exec("INSERT INTO orders (id, email) VALUES ($1, $2)", pqxx::params{order.id, order.email});
taskforge::enqueue(tx, {.type = "order_confirmation",
                        .payload = {{"order_id", order.id}},
                        .idempotency_key = "order-confirm-" + std::to_string(order.id)});
tx.commit();   // the order and the job become visible together
```

**Ownership rule:** whoever opens the transaction ends it.

- `enqueue(tx, job)`: the caller owns it. Validation errors are thrown before any SQL runs, so the transaction stays usable. A database error aborts it, as with any statement.
- `JobService::enqueue(job)`: the service opens and commits its own. The REST API uses this.

**What this does not give you.** It works only when `jobs` and the business tables are in the same database and use the same connection. `POST /v1/jobs` runs in its own transaction. If an application commits an order and then calls the API, a crash between the two loses the job. An idempotency key makes retrying that call safe, but does not make the pair atomic.

### Idempotency keys

```sql
INSERT INTO jobs (queue, type, payload, priority, max_attempts, run_at, idempotency_key)
VALUES ($1, $2, $3::jsonb, $4, $5, now() + $6 * interval '1 ms', $7)
ON CONFLICT (queue, idempotency_key) WHERE idempotency_key IS NOT NULL
DO NOTHING
RETURNING id;
```

If no row returns, a second statement selects the existing job by queue and key. It must be separate so that READ COMMITTED gives it a fresh snapshot. If that row was deleted in between, the insert is tried again, up to three times.

- A key is unique within a queue for as long as the job row exists, including done and dead jobs.
- The first request wins. A duplicate returns the existing ID with `created = false`, even if its payload differs.
- If another transaction has inserted the same key but not committed, the second insert waits for it. If the first rolls back, the second succeeds.
- Text and payloads must be valid UTF-8 without NUL characters. JSON allows `\u0000`, but PostgreSQL's `jsonb` rejects it, which would abort the caller's transaction.
- Inside a caller's REPEATABLE READ transaction, a conflict can raise a serialization error. The caller retries its whole transaction.

Enqueue keys stop duplicate *jobs*. They do not stop one job from *running* twice.

## 6. Workers

### Threads and connections

| Thread | Count | Connection |
|---|---|---|
| Main: starts everything, waits for signals | 1 | None |
| Worker: claim, run, finish | N, default 4 | One each |
| Heartbeat | 1 | One |
| Maintenance: reaper, depth sampling | 1 | One |
| Listener: waits for announced jobs | 1 | One |
| HTTP for metrics and health | Small | None |

A worker process therefore uses **N + 3** connections. The API process uses a fixed pool, default 8. A pool request that waits over 2 seconds returns 503, as does a statement that runs over 5 seconds. PostgreSQL allows 100 connections by default, so the total across processes must stay below that.

A `pqxx::connection` is not thread-safe. Workers own theirs outright; only the API shares, through a mutex-guarded pool that lends each connection to one request at a time.

Shared state is small: the read-only registry, the mutex-guarded table of held jobs, atomic cancel flags and the stop flag. Metrics and logging are internally thread-safe.

### Handler interface

```cpp
struct Success {};
struct Retry     { std::string error; };   // try again with backoff
struct Permanent { std::string error; };   // go straight to dead
struct Cancelled {};                       // stopped because cancellation was requested
using Result = std::variant<Success, Retry, Permanent, Cancelled>;

class JobContext {
public:
    const Job& job() const;
    bool cancelled() const;                        // poll this in long handlers
    bool sleep_for(std::chrono::milliseconds);     // false if cancelled
};
using Handler = std::function<Result(JobContext&)>;

HandlerRegistry registry;
registry.add("order_confirmation", send_confirmation);   // duplicate type throws
```

One handler object is called from several threads, so its own state must be thread-safe. An unknown type counts as a retryable failure with a clear error, which gives a rolling deploy time to catch up.

### Loop

1. Claim one job, with a single statement.
2. Register it with the heartbeat manager.
3. Run each handler with no transaction open.
4. Complete, fail or release, again with a single statement, then unregister.
5. If nothing was claimed, wait for the poll interval (500 ms, with ±20% jitter), an announced job, or shutdown.

PostgreSQL runs a single statement as a transaction of its own. Leaving out BEGIN and COMMIT saves four of six network round trips for each job, and made workers about 70% faster ([measured](BENCHMARKS.md)).

Each thread claims for itself, so a process never holds more than it can run. Claiming several jobs at once would suit very short jobs. Measured on empty handlers it doubles the rate; for handlers of 10 ms or more it gains about 5% at most, so it is left out.

### Wake-ups

Enqueue calls `pg_notify` inside the caller's transaction, so PostgreSQL announces the job only if it commits. A listening worker wakes one idle thread.

**Notifications are only hints.** PostgreSQL does not store them, and any sent while a worker is disconnected are lost. Workers always keep polling, so a lost one costs at most a poll interval. Three details matter:

- PostgreSQL merges equal notifications from one transaction, so a hundred new jobs may arrive as one. Each worker that finds a job therefore wakes one more.
- An announcement can arrive after a worker finds nothing but before it waits. Wake-ups are counted, so it is not missed.
- After reconnecting, the listener wakes a worker, in case something was missed.

Delayed jobs and retries are not announced; polling finds them when they are due. LISTEN needs a session of its own, so it does not work through a pooler in transaction mode; set `TASKFORGE_NOTIFY=0` there. PostgreSQL lets only one transaction that notifies commit at a time. With 16 clients adding jobs without a pause, that cost 41% of the rate; at moderate rates it is not noticeable. Above a few thousand jobs a second, use `TASKFORGE_NOTIFY=0` and a shorter poll interval.

### Exceptions

- Any exception from a handler is caught and treated as `Retry`. A crash such as a segmentation fault kills the process; leases recover its jobs.
- A lost connection is reopened with capped backoff.
- **If the connection drops while completing**, the outcome is unknown. The worker reconnects and repeats the guarded update. If that changes no rows, it reads the job: `done` with the same attempt number means the first try committed. Anything else means ownership was lost.
- A claim whose commit outcome is unknown may leave a job running that nobody is working on. It is not heartbeated, so the reaper returns it.

### Heartbeats

The heartbeat thread renews all held jobs every 10 seconds. It cancels a handler when the database says the lease is lost, when it has been unable to renew for a full lease period, or when the job exceeds its maximum runtime (default 15 minutes). In that last case it also stops renewing, so a hung job is recovered elsewhere.

C++ cannot safely kill a thread. A handler that ignores cancellation keeps its slot until the process restarts, and a metric reports it.

### Shutdown

`SIGTERM` and `SIGINT` are blocked in all threads and received by `sigwait` in the main thread, which avoids unsafe signal-handler code.

1. Stop claiming. Heartbeats continue.
2. Let running jobs finish. After 20 seconds, request cancellation.
3. Release any job whose handler returns `Cancelled`, and any claimed job that had not started.
4. At 25 seconds, exit. A job whose handler is still running is **not** released, because releasing it could start a second copy while the first is alive. Its lease expires instead.

Calls to the database get the same deadline. If the network has silently stopped, they would wait for ever, so the process exits without them.

A second signal exits at once. Compose needs `stop_grace_period: 30s`, since Docker's default of 10 seconds is shorter than this sequence.

## 7. Reliability

| Setting | Default | Reason |
|---|---|---|
| Lease | 30 s | Bounds how long a crashed job waits |
| Heartbeat | 10 s | Two renewals can fail before the lease is lost |
| Reaper interval | 5 s | Adds at most 5 s to recovery |
| Attempts | 5 | From the specification |
| Backoff base and cap | 1 s and 5 min | Short first retry, bounded load |

**Time.** `now()` in SQL decides every lease and schedule. Worker clocks are used only to pace local work.

**Backoff.** `delay = random(0, min(cap, base × 2^attempts))`. The random source is injected so tests can seed it. A single wait can be close to zero, which is the price of full jitter; the growing range and the attempt limit are what prevent a hot loop. An expired lease backs off in the same way, so a job that crashes its workers does not come straight back.

**Crash recovery time** is at most about 35 seconds (remaining lease plus one reaper interval), then backoff and polling.

### Guarantee

> Once an enqueue has committed, TaskForge keeps the job until it is done or dead, and may run it more than once. This assumes PostgreSQL keeps its committed data and at least one worker process is running.

### Failure windows

| Failure | Result |
|---|---|
| Worker dies before the side effect | Runs again |
| Worker dies after the side effect, before completion | **Side effect repeats** unless the handler is idempotent |
| Worker stalls past its lease | Two copies may overlap; only the current owner can record a result |
| Database is down longer than a lease | Running jobs may run again after recovery |
| Client loses the response to an enqueue | Unknown outcome; safe to retry only with a key |
| `synchronous_commit = off`, or failover to a lagging replica | Recently committed jobs can be lost |

Fencing protects the `jobs` row, not outside systems. For an external effect, pass a stable key such as `job-<id>` to a service that supports one. For an effect in this database, insert a row keyed by job ID in the same transaction as the effect, and skip the work if the row already exists.

### What history is kept

A dead job keeps its last error, number of attempts, and its created, started and completed times. A manual retry leaves the last error in place. Earlier errors are only in the logs, one line per failed attempt; decision 15 explains why.

## 8. Observability

**Logs** are one JSON object per line, or a sentence for each event in a terminal: `ts`, `level`, `event`, and, where they apply, `worker_id`, `job_id`, `queue`, `type`, `attempt`, `status` and `error`. Payloads, connection strings and idempotency keys are never logged. Successful `GET` requests are logged at `debug` only, because dashboards repeat them.

**The web dashboard** is three static files, compiled into the program and served by the API. It asks the API about once a second while its tab is visible, and waits longer if answers are slow, so that it spends at most a tenth of its time asking. See decision 22.

| Metric (prefix `taskforge_`) | Type | Labels |
|---|---|---|
| `jobs_enqueued_total` | Counter | `queue`, `result` (created, duplicate) |
| `jobs_completed_total` | Counter | `queue`, `type` |
| `job_failures_total` | Counter | `queue`, `type` |
| `job_retries_total`, `jobs_dead_total` | Counter | `queue` |
| `jobs_given_back_total` | Counter | `queue` |
| `leases_expired_total` | Counter | `queue`, `now` (pending means recovered, or dead) |
| `results_discarded_total` | Counter | `queue` |
| `heartbeat_failures_total` | Counter | None |
| `queue_depth` | Gauge | `queue`, `status` (pending, running, dead) |
| `oldest_due_job_age_seconds` | Gauge | `queue` |
| `worker_slots`, `worker_slots_busy`, `worker_slots_overdue` | Gauge | None |
| `enqueue_to_start_seconds` | Histogram | `queue` |
| `execution_seconds` | Histogram | `queue`, `type`, `outcome` |

- Counters are kept in memory, so a crash loses recent counts. The database is the source of truth.
- `jobs_enqueued_total` covers API requests only. A library call cannot know whether its caller will commit.
- Enqueue-to-start is `started_at - greatest(created_at, run_at)` on the first attempt only. `created_at` is when the enqueuing transaction *began*, so a long transaction inflates it.
- Depth is sampled every 15 seconds with one count per status. Each worker process reports the same database-wide value, so dashboards must use `max`, not `sum`.
- Workers publish their counters at zero when they start, and those for recovered jobs for every queue that they see. Prometheus measures increases, so it would otherwise miss the first event of each kind.
- Job IDs are never labels. Workers report unregistered types as `unknown`, so `type` cannot grow without limit. `queue` comes from clients, which is acceptable only while the API is local.

## 9. Configuration

Settings come from environment variables, are checked once at start, and stop the process with a clear message if invalid.

[CONFIGURATION.md](CONFIGURATION.md) lists them all. Two rules are checked: the heartbeat must be at most a third of the lease, and the backoff cap must not be below its base.

A worker process serves one queue; run more processes for more queues.

## 10. Security

The API requires `Content-Type: application/json`, which stops other web pages from posting jobs through a user's browser. Payload depth is limited to 64 levels because copying or writing JSON recurses. The API has no authentication, so it and PostgreSQL bind to `127.0.0.1` by default. SQL always uses parameters. Bodies are limited to 256 KiB. Payloads are stored unencrypted, so they should carry references rather than secrets. PostgreSQL's errors about a malformed connection string can quote the password, so they are replaced.

The dashboard shows text chosen by whoever adds jobs, so it never inserts it as HTML. As a second barrier, its Content Security Policy allows no inline script, nothing from other sites, and no embedding in another page.

[LIMITATIONS.md](LIMITATIONS.md#security) lists what is not protected.

## 11. Code layout

```text
include/taskforge/  what an application uses: client.h to enqueue, worker.h or
                    worker_process.h to run jobs, and the types they need
src/                job_repository.cpp   all SQL about jobs
                    enqueue.cpp          duplicate handling on top of it
                    worker_pool.cpp      claim, run, save, shut down
                    heartbeat.cpp        lease renewal
                    maintenance.cpp      reaper and queue measurements
                    listener.cpp         LISTEN
                    job_service.cpp      transactions for the API
                    http_api.cpp         REST API, and serves dashboard/
dashboard/          the web page, compiled into the program
migrations/         SQL files, compiled into the program
examples/           orders_app/ and email_notification/
tests/              one file for each subject; chaos/ for the fault scripts
bench/              measurements and their raw results
```

`taskforge migrate` applies migrations in order, each in its own transaction together with its `schema_migrations` record. An advisory lock stops two runs from overlapping. The SQL is compiled into the binary. A stored checksum detects applied migrations that were edited later, and a database newer than the program is refused.

`JobRepository` holds the SQL and runs inside a transaction it is given. `enqueue()` in `client.h` adds validation and duplicate handling on top.

## 12. Limitations

See [LIMITATIONS.md](LIMITATIONS.md).
