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

Measured in Phase 5: waiting for the network and the disk is the limit, not the number of claim queries.

## 7. Polling, with NOTIFY as a hint

| Option | For | Against |
|---|---|---|
| **Polling plus `LISTEN/NOTIFY`** | Starts jobs in a few milliseconds; a lost notification only adds delay | One more connection per process; brief lock at commit |
| Polling only | Simplest; cannot miss a job | Up to 500 ms delay, or many idle queries |
| `LISTEN/NOTIFY` only | No idle queries | Loses jobs when a notification is lost |

In a trial, the typical wait fell from 83 ms to 2.5 ms with the same idle load. Phase 1 chose polling only; this was added in Phase 4.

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

## 18. Fairness by an occasional claim out of order

| Option | For | Against |
|---|---|---|
| **Every Nth claim takes the longest-due job** | No new index or background work; easy to explain and turn off | Priority is not absolute |
| Raise priority as jobs age | Smooth | Rewrites waiting rows again and again, or needs a computed order that no index serves |
| Strict priority only | Simple | Low priorities can wait for ever |
| Separate queues and workers | Full control | Idle workers in one queue cannot help another |

## 19. No per-queue concurrency limit yet

| Option | For | Against |
|---|---|---|
| **Leave it out** | Claims stay fast and simple | A limit across processes is not possible |
| Count running jobs, then claim | Little code | Wrong: in a trial, a limit of 5 let through 27 to 32 |
| Lock the queue, count, then claim | Correct | Claims on that queue were about 5 times slower |

A queue served by one worker process is already limited by its number of threads. **Revisit if** a real queue needs more than one process and a limit.

## 20. Claims and results are single statements

| Option | For | Against |
|---|---|---|
| **One statement, no explicit transaction** | Two round trips for each job instead of six; row locks are held for less time | Only works while each step is one statement |
| BEGIN, statement, COMMIT | Room for more statements | 41 to 43% slower in the comparison |
| Prepared statements as well | Another 9 to 12% | Fails with some poolers; PostgreSQL may choose a worse general plan |

Jobs are still enqueued inside the caller's transaction, which is the point of TaskForge.

## 21. Shutdown does not wait for the network

| Option | For | Against |
|---|---|---|
| **Give background threads the same deadline as handlers** | The process always ends in time | It may leave without closing its connections |
| Wait for them | Tidy | Never ends if the network has silently stopped |
| Set TCP timeouts only | Also helps running workers | Differs between systems, and still takes many seconds |

## 22. The web dashboard is plain files served by the API

| Option | For | Against |
|---|---|---|
| **HTML, CSS and JavaScript inside the program** | Nothing to install, build or host; same address as the API, so no cross-site access to allow | Drawing code is written by hand |
| React or similar | Familiar, and better for a large interface | A second toolchain and hundreds of packages for one page |
| Grafana only | Already there; good for trends | Cannot show, add or retry a single job |

An admin page was left out in Phase 4. It was added because logs and Grafana did not show what happens to a single job. The page polls instead of using WebSockets, because one small query a second is cheap and has no connection to repair. **Revisit if** many people use it at once.
