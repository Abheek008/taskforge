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
