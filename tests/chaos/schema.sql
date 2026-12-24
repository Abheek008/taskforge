-- What the test worker records. runs has one row for every time a job started.
CREATE TABLE runs (job_id BIGINT NOT NULL, attempt INTEGER NOT NULL);
CREATE TABLE unprotected_effects (job_id BIGINT NOT NULL);
CREATE TABLE protected_effects (job_id BIGINT PRIMARY KEY);
