// What the publishing PC and the installed copies of Oxide tell the dashboard.
//
// POST /ingest/ship     ship.ps1's progress, with `Authorization: Bearer <OPS_INGEST_TOKEN>`.
// POST /ingest/checkin  an installed Oxide's status, with its feed token, which the secret FEED_TOKENS lists as
//                       `label=<sha256 of the token>` (the same list as the feed Worker's). The PC is named by the label.

import { logEvent, nextSeq, upsertJob, upsertRun } from "./store.js";
import { RELEASE_ID, bearer, clip, isoOrNull, nowIso, parseJson, readBody, sameText, sha256Hex, text } from "./util.js";

const SHIP_LIMIT = 64 * 1024;
const CHECKIN_LIMIT = 16 * 1024;
const STEP_STATUSES = new Set(["queued", "in_progress", "completed"]);
const CONCLUSIONS = new Set(["success", "failure", "cancelled", "skipped"]);
// The launcher's states (Fork/stable/crates/oxide-core/src/state.rs, UpdateState).
const PC_STATES = new Set(["idle", "staging", "ready", "error"]);

// The label of the feed token the request carries, or null.
export async function feedTokenLabel(request, tokenList) {
    const token = bearer(request);
    if (!token || !tokenList) return null;
    const presented = await sha256Hex(token);
    let label = null;
    for (const entry of tokenList.split(",")) {
        const [name, hash] = entry.trim().split("=");
        if (!name || !/^[0-9a-f]{64}$/.test(hash || "")) continue;
        // Every entry is compared, so the time taken does not say which one matched.
        if (sameText(presented, hash) && label === null) label = name;
    }
    return label;
}

async function isIngestToken(request, expectedHash) {
    const token = bearer(request);
    if (!token || !expectedHash) return false;
    return sameText(await sha256Hex(token), expectedHash);
}

function releaseRef(value) {
    if (!value || typeof value !== "object") return null;
    const id = typeof value.id === "string" && RELEASE_ID.test(value.id) ? value.id : null;
    if (!id) return null;
    return { id, commit: clip(value.commit, 40), productVersion: clip(value.productVersion, 20) };
}

export async function handleCheckin(request, env) {
    const label = await feedTokenLabel(request, env.FEED_TOKENS);
    if (!label) return text("unknown token", 401);
    const body = await readBody(request, CHECKIN_LIMIT);
    if (body === null) return text("too large", 413);
    const report = parseJson(body);
    if (!report || typeof report !== "object") return text("not JSON", 400);

    const current = releaseRef(report.current);
    const previous = releaseRef(report.previous);
    const ready = releaseRef(report.ready);
    const state = PC_STATES.has(report.state) ? report.state : null;
    const row = {
        label: label.slice(0, 64),
        current_id: current?.id ?? null,
        previous_id: previous?.id ?? null,
        ready_id: ready?.id ?? null,
        state,
        error: clip(report.error, 300),
        launcher_version: clip(report.launcherVersion, 20),
        cloud_feed: report.cloudFeed === true ? 1 : report.cloudFeed === false ? 0 : null,
        checked_at: isoOrNull(report.checkedAt),
        reported_at: nowIso(),
    };

    const db = env.DB;
    const existing = await db.prepare("SELECT history_json FROM pc WHERE label = ?1").bind(row.label).first();
    let history = [];
    try {
        history = existing?.history_json ? JSON.parse(existing.history_json) : [];
    } catch {
        history = [];
    }
    const last = history[0];
    if (!last || last.current !== row.current_id || last.state !== row.state) {
        history.unshift({ at: row.reported_at, current: row.current_id, state: row.state });
        history = history.slice(0, 10);
        // Only a change goes into the Activity feed: a running Oxide checks in every minute.
        const what = row.state === "error" ? `error: ${row.error || "unknown"}` : row.ready_id ? `update ${row.ready_id} waiting` : row.state || "checked in";
        await logEvent(env.DB, { source: "pc", kind: "checkin", summary: `${row.label} · ${what} · runs ${row.current_id || "no release"}` });
    }
    const seq = await nextSeq(db);
    await db
        .prepare(
            "INSERT INTO pc (label, current_id, previous_id, ready_id, state, error, launcher_version, cloud_feed, checked_at, reported_at, history_json, change_seq) " +
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12) ON CONFLICT(label) DO UPDATE SET " +
                "current_id = excluded.current_id, previous_id = excluded.previous_id, ready_id = excluded.ready_id, state = excluded.state, " +
                "error = excluded.error, launcher_version = excluded.launcher_version, cloud_feed = excluded.cloud_feed, " +
                "checked_at = excluded.checked_at, reported_at = excluded.reported_at, history_json = excluded.history_json, change_seq = excluded.change_seq",
        )
        .bind(row.label, row.current_id, row.previous_id, row.ready_id, row.state, row.error, row.launcher_version, row.cloud_feed, row.checked_at, row.reported_at, JSON.stringify(history), seq)
        .run();
    return new Response(null, { status: 204 });
}

function shipStep(step) {
    if (!step || typeof step !== "object") return null;
    const name = clip(step.name, 80);
    if (!name) return null;
    return {
        name,
        status: STEP_STATUSES.has(step.status) ? step.status : "in_progress",
        conclusion: CONCLUSIONS.has(step.conclusion) ? step.conclusion : null,
        started_at: isoOrNull(step.startedAt),
        completed_at: isoOrNull(step.completedAt),
    };
}

// One event of a ship: `start`, `step` (a step started or ended) or `end`.
export async function handleShip(request, env) {
    if (!(await isIngestToken(request, env.OPS_INGEST_TOKEN_SHA256))) return text("unknown token", 401);
    const body = await readBody(request, SHIP_LIMIT);
    if (body === null) return text("too large", 413);
    const event = parseJson(body);
    if (!event || typeof event !== "object") return text("not JSON", 400);
    const shipId = typeof event.ship === "string" && /^[A-Za-z0-9-]{6,40}$/.test(event.ship) ? event.ship : null;
    if (!shipId || !["start", "step", "end"].includes(event.type)) return text("not a ship event", 400);

    const db = env.DB;
    const runId = `ship-${shipId}`;
    const jobId = `${runId}-job`;
    const now = nowIso();
    const existing = await db.prepare("SELECT steps_json FROM job WHERE id = ?1").bind(jobId).first();
    let steps = [];
    try {
        steps = existing?.steps_json ? JSON.parse(existing.steps_json) : [];
    } catch {
        steps = [];
    }
    const step = shipStep(event.step);
    if (step) {
        const index = steps.findIndex((known) => known.name === step.name);
        if (index >= 0) steps[index] = { ...steps[index], ...Object.fromEntries(Object.entries(step).filter(([, value]) => value !== null)) };
        else steps.push({ number: steps.length + 1, ...step });
    }

    const ending = event.type === "end";
    const conclusion = ending ? (CONCLUSIONS.has(event.conclusion) ? event.conclusion : "failure") : null;
    const releaseId = typeof event.releaseId === "string" && RELEASE_ID.test(event.releaseId) ? event.releaseId : null;
    const notes = Array.isArray(event.notes) ? event.notes.map((note) => clip(note, 200)).filter(Boolean).slice(0, 20) : null;
    const startedAt = isoOrNull(event.startedAt) || now;
    const summary = ending || event.type === "start" ? JSON.stringify({ notes, dirty: event.dirty === true, error: clip(event.error, 500), where: clip(event.where, 200) }) : null;

    await upsertRun(db, {
        id: runId,
        source: "ship",
        workflow: "Ship to stable",
        // NB: Only the events that carry notes or a title name the run; the others leave its name as it is.
        title: notes?.[0] || clip(event.title, 200) || (event.type === "start" ? "Ship to stable" : null),
        event: "ship",
        branch: clip(event.branch, 100),
        commit_sha: typeof event.commit === "string" && /^[0-9a-f]{7,40}$/.test(event.commit) ? event.commit : null,
        status: ending ? "completed" : "in_progress",
        conclusion,
        created_at: startedAt,
        started_at: startedAt,
        completed_at: ending ? now : null,
        heartbeat_at: now,
        release_id: releaseId,
        summary_json: summary,
    });
    await upsertJob(db, {
        id: jobId,
        run_id: runId,
        name: "Ship to stable",
        os: "windows",
        status: ending ? "completed" : "in_progress",
        conclusion,
        started_at: startedAt,
        completed_at: ending ? now : null,
        steps_json: JSON.stringify(steps),
    });
    let line;
    if (event.type === "start") line = `Ship started · ${notes?.[0] || clip(event.title, 200) || shipId}`;
    else if (ending) line = `Ship ${conclusion}${releaseId ? ` → ${releaseId}` : ""}${conclusion !== "success" && event.error ? ` · ${clip(event.error, 120)}` : ""}`;
    else line = step ? `${step.name} ${step.status === "completed" ? step.conclusion || "done" : "started"}` : "Ship step";
    await logEvent(db, { source: "ship", kind: `ship.${event.type}`, summary: line, runId });
    return new Response(null, { status: 204 });
}
