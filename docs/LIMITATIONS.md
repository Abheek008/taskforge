# Limitations

## Maturity

TaskForge is a learning project. It has been tested with real crashes and faults, but only on one laptop and on GitHub's test machines, in runs of seconds and minutes. Nobody has used it in production.

## Delivery

- **Jobs can run more than once.** A worker may die after its work and before saving that. Handlers must be idempotent.
- **Exactly-once is not offered,** and no queue can offer it for effects outside its own database.
- **Order is approximate.** Jobs are taken by priority and then due time, but locked jobs are skipped, retries move back, and every tenth claim ignores priority.
- **Transactional enqueue needs the same database.** It works through the C++ library, with the caller's own transaction. The REST API uses a transaction of its own.
- **An idempotency key lasts as long as its job's row.** Deleting old jobs also ends that protection. A repeated key returns the first job, even if the payload is different.
- **PostgreSQL must keep what it commits.** With `synchronous_commit = off`, or after a failover to a replica that was behind, acknowledged jobs can be lost.

## Running jobs

- **A handler cannot be stopped by force.** One that ignores cancellation keeps its thread until the process restarts. Another worker recovers the job, so two copies can overlap.
- **A handler that crashes the process** takes the other jobs in that process with it. They are recovered after their leases expire, and each loses an attempt.
- **Recovery takes up to about 35 seconds** with the default settings, plus the retry wait.
- **A database outage longer than the lease** makes running jobs run again.

## Scale

- **One database is the limit.** Splitting queues over several databases is not supported.
- **A forgotten open transaction slows claiming down severely.** See [BENCHMARKS.md](BENCHMARKS.md#the-danger-a-forgotten-open-transaction).
- **Finished jobs are never deleted,** so the table grows by about 160 bytes for each.
- **Each priority with waiting jobs adds a lookup to every claim.** Use a few, not hundreds.
- **NOTIFY limits very high enqueue rates.** Turn it off above a few thousand jobs a second.
- **Listing jobs by a rare combination** can read the whole table.

## Web dashboard

- **It cannot cancel, change or delete a job,** because the API cannot.
- **Its chart covers only the time the page has been open.** Use Grafana for history.
- **It shows a job's latest state,** not each earlier try, because the table keeps no history.
- **It has no automated browser tests.** The API behind it does.

## Security

- **The API and the web dashboard have no login.** Anyone who can reach them can read every payload, add jobs and retry dead ones. They listen on `127.0.0.1` by default. Do not expose them; put an authenticating proxy in front if others need it.
- **Other programs and users on the same computer can reach it.** So could a web page that uses DNS rebinding; requiring a JSON content type stops only simpler attacks.
- **Payloads, error texts and idempotency keys are stored as plain text.** Store references instead of secrets. Error texts from handlers are visible through the API.
- **There is no rate limit.** A client can fill the table, and many slow connections can occupy the API's threads. Body size, nesting, reading time and query time are limited.
- **Connections to PostgreSQL are only encrypted if you ask for it.** Add `sslmode=verify-full` to the connection string on a network.

What is in place: every value reaches SQL as a parameter, input is checked before any query, internal errors are not sent to clients, passwords do not appear in logs or error messages, and the containers listen on this computer only.

## Out of scope

Cron schedules, jobs that depend on other jobs, limits for each queue across processes, more than one customer on one installation, and clients in other languages.
