-- Claiming: columns match WHERE queue, then ORDER BY priority DESC, run_at, id.
CREATE INDEX jobs_claim ON jobs (queue, priority DESC, run_at, id) WHERE status = 'pending';

-- Reaper. lease_until is deliberately not indexed, so heartbeats can avoid index writes.
CREATE INDEX jobs_running ON jobs (id) WHERE status = 'running';

-- Listing dead jobs by queue.
CREATE INDEX jobs_dead ON jobs (queue, id) WHERE status = 'dead';

-- One job per idempotency key in each queue.
CREATE UNIQUE INDEX jobs_idempotency ON jobs (queue, idempotency_key) WHERE idempotency_key IS NOT NULL;
