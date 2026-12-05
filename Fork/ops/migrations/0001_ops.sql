-- Oxide Operations: what the dashboard knows. Every write takes the next value of the change counter (state
-- 'change_seq'), which the page polls to learn whether anything changed. See Fork/ops/README.md.

CREATE TABLE IF NOT EXISTS state (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
INSERT OR IGNORE INTO state (key, value) VALUES ('change_seq', '0');

-- A Fork CI run (source 'github', id 'gh-<run id>-<attempt>') or a ship to stable (source 'ship', id 'ship-<id>').
CREATE TABLE IF NOT EXISTS run (
    id TEXT PRIMARY KEY,
    source TEXT NOT NULL,
    github_run_id INTEGER,
    attempt INTEGER,
    workflow TEXT,
    title TEXT,
    event TEXT,
    branch TEXT,
    commit_sha TEXT,
    status TEXT NOT NULL,
    conclusion TEXT,
    created_at TEXT NOT NULL,
    started_at TEXT,
    completed_at TEXT,
    heartbeat_at TEXT,
    html_url TEXT,
    release_id TEXT,
    summary_json TEXT,
    change_seq INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS run_by_created ON run (created_at DESC);
CREATE INDEX IF NOT EXISTS run_by_change ON run (change_seq);

-- A job of a run, with its steps. A ship has one job, whose steps are the ship's.
CREATE TABLE IF NOT EXISTS job (
    id TEXT PRIMARY KEY,
    run_id TEXT NOT NULL,
    github_job_id INTEGER,
    name TEXT NOT NULL,
    os TEXT,
    status TEXT NOT NULL,
    conclusion TEXT,
    started_at TEXT,
    completed_at TEXT,
    html_url TEXT,
    steps_json TEXT,
    tests_json TEXT,
    tests_checked INTEGER NOT NULL DEFAULT 0,
    change_seq INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS job_by_run ON job (run_id);

-- Releases of the cloud feed, copied from their manifests, which never change once published.
CREATE TABLE IF NOT EXISTS release (
    id TEXT PRIMARY KEY,
    commit_sha TEXT,
    branch TEXT,
    product_version TEXT,
    dirty INTEGER NOT NULL DEFAULT 0,
    published_at TEXT,
    notes_json TEXT,
    size INTEGER,
    in_feed INTEGER NOT NULL DEFAULT 1,
    change_seq INTEGER NOT NULL
);

-- The last check-in of each installed Oxide, named by the label of its feed token.
CREATE TABLE IF NOT EXISTS pc (
    label TEXT PRIMARY KEY,
    current_id TEXT,
    previous_id TEXT,
    ready_id TEXT,
    state TEXT,
    error TEXT,
    launcher_version TEXT,
    cloud_feed INTEGER,
    checked_at TEXT,
    reported_at TEXT NOT NULL,
    history_json TEXT,
    change_seq INTEGER NOT NULL
);

-- Commits pushed to the branches CI runs on, in the order they arrived.
CREATE TABLE IF NOT EXISTS push_commit (
    sha TEXT PRIMARY KEY,
    branch TEXT NOT NULL,
    message TEXT,
    author TEXT,
    committed_at TEXT,
    url TEXT,
    position INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS push_commit_by_position ON push_commit (branch, position);

-- GitHub's delivery ids, so that a delivery that comes again is not counted twice.
CREATE TABLE IF NOT EXISTS webhook_delivery (
    id TEXT PRIMARY KEY,
    event TEXT,
    received_at TEXT NOT NULL
);
