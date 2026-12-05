-- Oxide Operations, part 2: what the run graph, the timelines and the trends need. See Fork/ops/README.md.

-- GitHub's run number (#9), the workflow's file, and the graph of its jobs read from that file at the run's commit:
-- [{ "key": "windows-build", "name": "Windows, build and test", "needs": ["windows-deps"] }, ...]. GitHub's API never
-- says which job waits for which, and it creates a waiting job only once the job it waits for has finished.
ALTER TABLE run ADD COLUMN run_number INTEGER;
ALTER TABLE run ADD COLUMN workflow_path TEXT;
ALTER TABLE run ADD COLUMN graph_json TEXT;

-- When GitHub made the job, so that the wait for a runner shows.
ALTER TABLE job ADD COLUMN created_at TEXT;

-- What the Worker received, for the page's Activity feed. The cron keeps seven days and at most 1,000 lines.
CREATE TABLE IF NOT EXISTS event_log (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    at TEXT NOT NULL,
    source TEXT NOT NULL,
    kind TEXT NOT NULL,
    summary TEXT NOT NULL,
    run_id TEXT
);
CREATE INDEX IF NOT EXISTS event_log_by_at ON event_log (at DESC);
