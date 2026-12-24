# TaskForge decisions

Status: approved design. The README lists what is implemented so far. Each entry lists the choice, the alternatives and what the choice costs.

## 1. PostgreSQL as the queue

| Option | For | Against |
|---|---|---|
| **PostgreSQL table** | Atomic with business writes; nothing new to run | Throughput limited by one database; creates bloat |
| Redis or RabbitMQ | Fast, mature | A second system; needs an outbox to avoid losing jobs |
| Kafka | Very high throughput, replay | Heavy to run; per-job retry and delay are awkward |

**Revisit when** one database can no longer keep up with claims.

## 2. Claiming with `FOR UPDATE SKIP LOCKED`

| Option | For | Against |
|---|---|---|
| **`SKIP LOCKED`** | Concurrent workers get different jobs without waiting | No strict order |
| Plain `FOR UPDATE` | Closer to strict order | Workers queue behind one row |
| Optimistic update, retry on conflict | No explicit locks | Many wasted attempts under load |
| Advisory locks | Flexible | Easy to leak; not tied to the row's state |

## 3. Leases rather than long transactions

| Option | For | Against |
|---|---|---|
| **Lease with heartbeat** | Handlers hold no lock or transaction | Recovery waits for expiry; needs fencing |
| Hold the row lock while running | Instant recovery when the connection drops | One open transaction per job; blocks vacuum |
| Session advisory lock | No long transaction | Breaks with transaction-level poolers; a silent network failure hides a dead worker |

## 4. `attempts` as the fencing token

| Option | For | Against |
|---|---|---|
| **`lease_owner` + `attempts`, never reset** | No extra column; matches the specification | Manual retry must raise `max_attempts`; later backoff starts higher |
| Separate `claim_token` | Attempts can be reset freely | Another column doing nearly the same job |
| `lease_owner` only | Simplest | Fails when the same worker claims a job twice |
| Random token per claim | Never repeats | Carries no order; another column |

This replaces the `claim_token` suggested in the Phase 0 audit. The specification's approach is sound once `attempts` never decreases.

## 5. Reaper index on `id`, not `lease_until`

| Option | For | Against |
|---|---|---|
| **Partial index on `id` for running jobs** | Heartbeats can avoid index writes | Reaper reads every running row |
| Partial index on `lease_until` (specification) | Reaper reads only expired rows | Every heartbeat changes the index |

Running rows are limited by worker slots, so reading them all is cheap. In a scratch test, HOT heartbeats went from 0% to 91%. **Revisit if** tens of thousands of jobs run at once.

## 6. Each worker thread claims for itself

| Option | For | Against |
|---|---|---|
| **Claim per thread** | No in-memory queue; never holds more than it can run | More small queries when idle |
| One dispatcher feeding threads | Fewer queries, efficient batches | A queue to bound, drain and heartbeat; one point of failure |

**Revisit if** Phase 5 shows claim queries are the limit.

## 7. Polling first

| Option | For | Against |
|---|---|---|
| **Polling with jitter** | Simple; cannot miss a job | Up to 500 ms delay; idle queries |
| `LISTEN/NOTIFY` plus polling | Lower latency | Extra connection; notifications can be missed; commit contention |

NOTIFY is a Phase 4 option, and polling would remain as the fallback.

## 8. Status as text with a check

| Option | For | Against |
|---|---|---|
| **`TEXT` + `CHECK`** | Readable, easy to change | A few more bytes per row |
| PostgreSQL enum | Compact, typed | Values are hard to remove |
| Separate table per state | Small active table | Transitions move rows; dedupe across tables is harder |

## 9. Dead jobs stay in `jobs`

| Option | For | Against |
|---|---|---|
| **`dead` status** | One-row transition; easy retry; keeps the key | Table grows until cleaned |
| Separate dead-letter table | Main table stays small | Moving rows both ways; IDs and keys span two tables |

## 10. The caller owns the enqueue transaction

| Option | For | Against |
|---|---|---|
| **`enqueue(tx, job)`** | Truly atomic with business data | Caller must use libpqxx and the same database |
| Repository opens its own | Simple calls | Loses the project's main benefit |
| Separate outbox table and relay | Works across databases | Another process and more delay; redundant when the queue is in the same database |

## 11. Unknown job types fail with retry

| Option | For | Against |
|---|---|---|
| **Retry, then dead** | Visible; survives a short deploy gap | Uses attempts |
| Claim only known types | No wasted attempts | Unknown jobs wait forever, unnoticed |
| Dead immediately | Fast feedback | A rolling deploy kills valid jobs |

## 12. Shutdown gives back an attempt, and only when safe

| Option | For | Against |
|---|---|---|
| **Release handlers that stopped; let others expire** | Deploys do not exhaust jobs; no deliberate overlap | An uncooperative job waits for its lease |
| Release everything at the deadline (specification) | Faster restart | The old handler may still be running |
| Release nothing | Simplest | Every deploy delays jobs and uses attempts |

The attempt is returned by raising `max_attempts`, so `attempts` still never decreases.

## 13. Synchronous HTTP server

| Option | For | Against |
|---|---|---|
| **cpp-httplib** | Small, simple, matches blocking libpqxx | One thread per active connection |
| Drogon | Asynchronous, faster | Large framework; more to learn and build |

The API is not the performance target; the queue is.

## 14. `std::thread` with our own cancel flag

| Option | For | Against |
|---|---|---|
| **`std::thread` + atomic flag** | Works with the installed Apple Clang 15 | We write joining and cancellation |
| `std::jthread` + `std::stop_token` | Standard | Missing from that compiler's library |

## 15. Only the last error is stored

| Option | For | Against |
|---|---|---|
| **`last_error` in the row, every failure in the logs** | No extra writes; one place to look | Earlier errors need the logs |
| A `job_attempts` table | Full history in SQL | Another insert and update for every attempt, including successes |

**Revisit if** people regularly need earlier errors.

## 16. An expired lease is lost at once

| Option | For | Against |
|---|---|---|
| **Require an unexpired lease for every change** | One simple rule; does not depend on when the reaper runs | A job that finishes during a long outage runs again |
| Allow changes until the reaper takes the job | Fewer repeated runs | Ownership depends on timing |

This replaces the Phase 1 design, which allowed a late finish.

## 17. A failed save is retried until the lease ends

| Option | For | Against |
|---|---|---|
| **Keep trying, then check whether it was saved** | A short outage does not repeat work | The thread waits meanwhile |
| Give up at once | Simple | Every connection problem repeats a job |
| Keep the result in memory and move on | The thread stays busy | Results pile up, and a crash loses them |
