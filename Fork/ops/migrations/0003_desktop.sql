-- Oxide Operations, part 3: what the Desktop builds cards need. See Fork/ops/README.md.

-- A picture of the browser running on a runner, which the job that built it uploads as the artifact proof-<system>
-- (Fork/ci/proof.py). The Worker fetches it once and keeps the newest few of each system: artifacts expire.
-- `job_started_at` is the job's start, which says which picture of a system is the newest.
CREATE TABLE IF NOT EXISTS proof (
    job_id TEXT PRIMARY KEY,
    run_id TEXT NOT NULL,
    os TEXT NOT NULL,
    run_number INTEGER,
    commit_sha TEXT,
    job_started_at TEXT NOT NULL,
    taken_at TEXT,
    mode TEXT,                          -- window (the runner's screen) | headless (the page drawn without a window)
    content_type TEXT NOT NULL,         -- image/png | image/jpeg
    width INTEGER,
    height INTEGER,
    bytes INTEGER NOT NULL,
    sha256 TEXT NOT NULL,
    meta_json TEXT,                     -- { runner, arch, title, system } as the job told them
    image BLOB NOT NULL,
    stored_at TEXT NOT NULL,
    change_seq INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS proof_by_os ON proof (os, job_started_at DESC);

-- Whether a job's picture has been settled (stored, or found to be missing), and how often it was tried.
ALTER TABLE job ADD COLUMN proof_checked INTEGER NOT NULL DEFAULT 0;
ALTER TABLE job ADD COLUMN proof_tries INTEGER NOT NULL DEFAULT 0;
-- The jobs from before Fork CI took pictures have none: its run #45 was the first that did.
UPDATE job SET proof_checked = 1
WHERE run_id NOT IN (SELECT id FROM run WHERE source = 'github' AND run_number >= 45);

-- The release's package, from its manifest. NULL: not read yet; '': the manifest has none.
ALTER TABLE release ADD COLUMN package_name TEXT;
ALTER TABLE release ADD COLUMN package_sha256 TEXT;
