// Writes to the D1 database. Every write takes the next value of the change counter, which the page polls.

// How far a status has come; a delivery that arrives late never takes a run or job back.
function rank(column) {
    return `(CASE ${column} WHEN 'completed' THEN 3 WHEN 'lost' THEN 3 WHEN 'in_progress' THEN 2 ELSE 1 END)`;
}

export async function nextSeq(db) {
    const row = await db
        .prepare("UPDATE state SET value = CAST(value AS INTEGER) + 1 WHERE key = 'change_seq' RETURNING value")
        .first();
    return Number(row.value);
}

export async function currentSeq(db) {
    const row = await db.prepare("SELECT value FROM state WHERE key = 'change_seq'").first();
    return row ? Number(row.value) : 0;
}

export async function getState(db, key) {
    const row = await db.prepare("SELECT value FROM state WHERE key = ?1").bind(key).first();
    return row ? row.value : null;
}

export async function getStateJson(db, key) {
    const value = await getState(db, key);
    if (value === null) return null;
    try {
        return JSON.parse(value);
    } catch {
        return null;
    }
}

export async function setState(db, key, value) {
    const stored = typeof value === "string" ? value : JSON.stringify(value);
    await db
        .prepare("INSERT INTO state (key, value) VALUES (?1, ?2) ON CONFLICT(key) DO UPDATE SET value = excluded.value")
        .bind(key, stored)
        .run();
}

// Takes a lease of `seconds` named `key`, unless one is still held. Answers whether it was taken.
export async function takeLease(db, key, seconds, now = Date.now()) {
    const until = String(now + seconds * 1000);
    const result = await db
        .prepare(
            "INSERT INTO state (key, value) VALUES (?1, ?2) ON CONFLICT(key) DO UPDATE SET value = excluded.value " +
                "WHERE CAST(state.value AS INTEGER) <= ?3",
        )
        .bind(key, until, now)
        .run();
    return (result.meta?.changes ?? 0) > 0;
}

const RUN_COLUMNS = [
    "id", "source", "github_run_id", "attempt", "run_number", "workflow", "workflow_path", "title", "event", "branch",
    "commit_sha", "status", "conclusion", "created_at", "started_at", "completed_at", "heartbeat_at", "html_url",
    "release_id", "summary_json",
];

export async function upsertRun(db, run) {
    const seq = await nextSeq(db);
    const newer = `${rank("excluded.status")} >= ${rank("run.status")}`;
    const sql =
        `INSERT INTO run (${RUN_COLUMNS.join(", ")}, change_seq) VALUES (${RUN_COLUMNS.map((_, i) => `?${i + 1}`).join(", ")}, ?${RUN_COLUMNS.length + 1}) ` +
        "ON CONFLICT(id) DO UPDATE SET " +
        "run_number = COALESCE(excluded.run_number, run.run_number), workflow_path = COALESCE(excluded.workflow_path, run.workflow_path), " +
        "workflow = COALESCE(excluded.workflow, run.workflow), title = COALESCE(excluded.title, run.title), " +
        "event = COALESCE(excluded.event, run.event), branch = COALESCE(excluded.branch, run.branch), " +
        "commit_sha = COALESCE(excluded.commit_sha, run.commit_sha), " +
        `status = CASE WHEN ${newer} THEN excluded.status ELSE run.status END, ` +
        `conclusion = CASE WHEN ${newer} THEN excluded.conclusion ELSE run.conclusion END, ` +
        // NB: A job's event can come before its run's, and its placeholder run takes the job's time; the run was made
        //     no later than any of its jobs, so the earliest time is the run's own.
        "created_at = MIN(run.created_at, excluded.created_at), started_at = COALESCE(run.started_at, excluded.started_at), " +
        `completed_at = CASE WHEN ${newer} THEN COALESCE(excluded.completed_at, run.completed_at) ELSE run.completed_at END, ` +
        "heartbeat_at = COALESCE(excluded.heartbeat_at, run.heartbeat_at), html_url = COALESCE(excluded.html_url, run.html_url), " +
        "release_id = COALESCE(excluded.release_id, run.release_id), summary_json = COALESCE(excluded.summary_json, run.summary_json), " +
        "change_seq = excluded.change_seq";
    await db
        .prepare(sql)
        .bind(...RUN_COLUMNS.map((column) => run[column] ?? null), seq)
        .run();
}

const JOB_COLUMNS = ["id", "run_id", "github_job_id", "name", "os", "status", "conclusion", "created_at", "started_at", "completed_at", "html_url", "steps_json"];

export async function upsertJob(db, job) {
    const seq = await nextSeq(db);
    const newer = `${rank("excluded.status")} >= ${rank("job.status")}`;
    const sql =
        `INSERT INTO job (${JOB_COLUMNS.join(", ")}, change_seq) VALUES (${JOB_COLUMNS.map((_, i) => `?${i + 1}`).join(", ")}, ?${JOB_COLUMNS.length + 1}) ` +
        "ON CONFLICT(id) DO UPDATE SET name = excluded.name, os = COALESCE(excluded.os, job.os), " +
        `status = CASE WHEN ${newer} THEN excluded.status ELSE job.status END, ` +
        `conclusion = CASE WHEN ${newer} THEN excluded.conclusion ELSE job.conclusion END, ` +
        "created_at = COALESCE(job.created_at, excluded.created_at), started_at = COALESCE(job.started_at, excluded.started_at), " +
        `completed_at = CASE WHEN ${newer} THEN COALESCE(excluded.completed_at, job.completed_at) ELSE job.completed_at END, ` +
        "html_url = COALESCE(excluded.html_url, job.html_url), " +
        `steps_json = CASE WHEN ${newer} THEN COALESCE(excluded.steps_json, job.steps_json) ELSE job.steps_json END, ` +
        "change_seq = excluded.change_seq";
    await db
        .prepare(sql)
        .bind(...JOB_COLUMNS.map((column) => job[column] ?? null), seq)
        .run();
}

export async function setJobTests(db, jobId, tests) {
    const seq = await nextSeq(db);
    await db
        .prepare("UPDATE job SET tests_json = ?2, tests_checked = 1, change_seq = ?3 WHERE id = ?1")
        .bind(jobId, tests ? JSON.stringify(tests) : null, seq)
        .run();
}

// Stores the graph of a run's jobs (see workflow.js); "[]" when its workflow file could not be read as one.
export async function setRunGraph(db, runId, graph) {
    const seq = await nextSeq(db);
    await db.prepare("UPDATE run SET graph_json = ?2, change_seq = ?3 WHERE id = ?1").bind(runId, JSON.stringify(graph || []), seq).run();
}

const EVENT_KEEP_DAYS = 7;
const EVENT_KEEP_ROWS = 1000;

// A line for the page's Activity feed: what the Worker received, from where.
export async function logEvent(db, { source, kind, summary, runId = null }, now = Date.now()) {
    await db
        .prepare("INSERT INTO event_log (at, source, kind, summary, run_id) VALUES (?1, ?2, ?3, ?4, ?5)")
        .bind(new Date(now).toISOString(), String(source).slice(0, 20), String(kind).slice(0, 60), String(summary).slice(0, 300), runId ? String(runId).slice(0, 80) : null)
        .run();
}

export async function trimEvents(db, now = Date.now()) {
    await db.prepare("DELETE FROM event_log WHERE at < ?1").bind(new Date(now - EVENT_KEEP_DAYS * 24 * 3600 * 1000).toISOString()).run();
    await db.prepare("DELETE FROM event_log WHERE id <= (SELECT MAX(id) FROM event_log) - ?1").bind(EVENT_KEEP_ROWS).run();
}

// Runs that stopped reporting: a ship without word for 20 minutes, a GitHub run unfinished after a day.
export async function sweepLost(db, now = Date.now()) {
    const shipCutoff = new Date(now - 20 * 60 * 1000).toISOString();
    const githubCutoff = new Date(now - 24 * 3600 * 1000).toISOString();
    const stale = await db
        .prepare(
            "SELECT id FROM run WHERE status IN ('queued', 'in_progress') AND " +
                "((source = 'ship' AND COALESCE(heartbeat_at, created_at) < ?1) OR (source = 'github' AND created_at < ?2))",
        )
        .bind(shipCutoff, githubCutoff)
        .all();
    for (const row of stale.results) {
        const seq = await nextSeq(db);
        await db.prepare("UPDATE run SET status = 'lost', change_seq = ?2 WHERE id = ?1").bind(row.id, seq).run();
        await db
            .prepare("UPDATE job SET status = 'lost', change_seq = ?2 WHERE run_id = ?1 AND status IN ('queued', 'in_progress')")
            .bind(row.id, seq)
            .run();
    }
    await db
        .prepare("DELETE FROM webhook_delivery WHERE received_at < ?1")
        .bind(new Date(now - 7 * 24 * 3600 * 1000).toISOString())
        .run();
    await trimEvents(db, now);
    return stale.results.length;
}
