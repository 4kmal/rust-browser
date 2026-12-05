// What the page reads. Everything comes from D1; GitHub and the feed bucket are only read by the reconcile and the
// feed sync, which these requests start in the background when their leases allow.

import { compareCommits, hasToken } from "./github.js";
import { currentSeq, getState, getStateJson } from "./store.js";
import { json, nowIso } from "./util.js";

const DEV_BRANCH = "windows-perf";
const RUN_FIELDS =
    "id, source, workflow, title, event, branch, commit_sha, status, conclusion, created_at, started_at, completed_at, html_url, release_id, summary_json";

function parse(value, fallback = null) {
    if (!value) return fallback;
    try {
        return JSON.parse(value);
    } catch {
        return fallback;
    }
}

function runOut(row) {
    if (!row) return null;
    const { summary_json, ...rest } = row;
    return { ...rest, summary: parse(summary_json, {}) };
}

function jobOut(row) {
    if (!row) return null;
    const { steps_json, tests_json, ...rest } = row;
    return { ...rest, steps: parse(steps_json, []), tests: parse(tests_json) };
}

async function jobsOf(db, runId) {
    const jobs = await db
        .prepare(
            "SELECT id, run_id, github_job_id, name, os, status, conclusion, started_at, completed_at, html_url, steps_json, tests_json, tests_checked FROM job WHERE run_id = ?1 ORDER BY COALESCE(started_at, '9999'), name",
        )
        .bind(runId)
        .all();
    return jobs.results.map(jobOut);
}

function releaseOut(row) {
    if (!row) return null;
    const { notes_json, ...rest } = row;
    return { ...rest, notes: parse(notes_json, []) };
}

async function notShipped(env, db, live) {
    if (!live?.commit_sha) return { source: null, commits: [], aheadBy: 0 };
    const compared = await compareCommits(env, live.commit_sha, DEV_BRANCH).catch(() => null);
    if (compared) return { source: "github", ...compared };
    // Without a GitHub token, from the pushes the webhook saw.
    const base = await db.prepare("SELECT position FROM push_commit WHERE sha = ?1").bind(live.commit_sha).first();
    if (!base) return { source: null, commits: [], aheadBy: 0, unknown: true };
    const rows = await db
        .prepare("SELECT sha, message, committed_at AS committedAt, url FROM push_commit WHERE branch = ?1 AND position > ?2 ORDER BY position DESC LIMIT 30")
        .bind(DEV_BRANCH, base.position)
        .all();
    const count = await db.prepare("SELECT COUNT(*) AS count FROM push_commit WHERE branch = ?1 AND position > ?2").bind(DEV_BRANCH, base.position).first();
    return { source: "pushes", commits: rows.results, aheadBy: Number(count.count) };
}

async function platform(db, os) {
    const jobs = await db
        .prepare(
            "SELECT job.id, job.run_id, job.name, job.status, job.conclusion, job.started_at, job.completed_at, job.html_url, job.tests_json, job.tests_checked, " +
                "run.commit_sha, run.title, run.branch, run.html_url AS run_url FROM job JOIN run ON run.id = job.run_id " +
                "WHERE job.os = ?1 AND job.name LIKE '%build and test%' ORDER BY COALESCE(job.started_at, run.created_at) DESC LIMIT 6",
        )
        .bind(os)
        .all();
    const libraries = await db
        .prepare(
            "SELECT job.id, job.run_id, job.status, job.conclusion, job.started_at, job.completed_at, job.html_url FROM job " +
                "WHERE job.os = ?1 AND job.name LIKE '%third-party%' ORDER BY COALESCE(job.started_at, '0') DESC LIMIT 1",
        )
        .bind(os)
        .first();
    const rows = jobs.results.map((row) => {
        const { tests_json, ...rest } = row;
        return { ...rest, tests: parse(tests_json) };
    });
    return { latest: rows[0] || null, history: rows, libraries: libraries || null };
}

export async function overview(env) {
    const db = env.DB;
    const liveId = await getState(db, "feed_live_id");
    const live = liveId ? releaseOut(await db.prepare("SELECT * FROM release WHERE id = ?1").bind(liveId).first()) : null;
    const releases = (await db.prepare("SELECT * FROM release ORDER BY published_at DESC LIMIT 6").all()).results.map(releaseOut);
    const ships = (
        await db.prepare(`SELECT ${RUN_FIELDS} FROM run WHERE source = 'ship' ORDER BY created_at DESC LIMIT 20`).all()
    ).results.map(runOut);
    const shipOf = (id) => ships.find((ship) => ship.release_id === id) || null;
    const shipping = ships.find((ship) => ship.status === "in_progress" || ship.status === "queued") || null;

    const devRuns = (
        await db
            .prepare(`SELECT ${RUN_FIELDS} FROM run WHERE source = 'github' AND branch = ?1 ORDER BY created_at DESC LIMIT 6`)
            .bind(DEV_BRANCH)
            .all()
    ).results.map(runOut);
    const current = devRuns[0] ? { ...devRuns[0], jobs: await jobsOf(db, devRuns[0].id) } : null;
    const headCommit = await db
        .prepare("SELECT sha, message, committed_at AS committedAt, url FROM push_commit WHERE branch = ?1 ORDER BY position DESC LIMIT 1")
        .bind(DEV_BRANCH)
        .first();

    const pcs = (await db.prepare("SELECT * FROM pc ORDER BY reported_at DESC").all()).results.map((row) => {
        const { history_json, ...rest } = row;
        return { ...rest, history: parse(history_json, []) };
    });
    const inFlight = await db.prepare("SELECT COUNT(*) AS count FROM run WHERE status IN ('queued', 'in_progress')").first();

    return json({
        generatedAt: nowIso(),
        seq: await currentSeq(db),
        inFlight: Number(inFlight.count),
        config: {
            repository: env.GITHUB_REPOSITORY || "4kmal/rust-browser",
            githubToken: hasToken(env),
            webhook: Boolean(env.GITHUB_WEBHOOK_SECRET),
            feed: Boolean(env.FEED),
            ship: Boolean(env.OPS_INGEST_TOKEN_SHA256),
            checkin: Boolean(env.FEED_TOKENS),
        },
        github: { reconciledAt: await getState(db, "github_reconciled_at"), rate: await getStateJson(db, "github_rate") },
        stable: {
            live: live ? { ...live, ship: shipOf(live.id) } : null,
            shipping: shipping ? { ...shipping, jobs: await jobsOf(db, shipping.id) } : null,
            notShipped: await notShipped(env, db, live),
            history: releases.map((release) => ({ ...release, ship: shipOf(release.id), live: release.id === liveId })),
        },
        dev: { branch: DEV_BRANCH, head: headCommit || null, current, history: devRuns },
        pcs,
        platforms: { windows: await platform(db, "windows"), linux: await platform(db, "linux") },
        feed: { stats: await getStateJson(db, "feed_stats"), syncedAt: await getState(db, "feed_synced_at") },
    });
}

export async function runs(env, url) {
    const db = env.DB;
    const where = [];
    const values = [];
    const add = (clause, value) => {
        values.push(value);
        where.push(clause.replace("?", `?${values.length}`));
    };
    const before = url.searchParams.get("before");
    if (before && !Number.isNaN(Date.parse(before))) add("created_at < ?", before);
    const source = url.searchParams.get("source");
    if (source === "github" || source === "ship") add("source = ?", source);
    const status = url.searchParams.get("status");
    if (status === "running") where.push("status IN ('queued', 'in_progress')");
    else if (status === "success") where.push("conclusion = 'success'");
    else if (status === "failure") where.push("(conclusion IN ('failure', 'timed_out') OR status = 'lost')");
    else if (status === "cancelled") where.push("conclusion IN ('cancelled', 'skipped')");
    const os = url.searchParams.get("os");
    if (os === "windows" || os === "linux") add("EXISTS (SELECT 1 FROM job WHERE job.run_id = run.id AND job.os = ?)", os);
    const branch = url.searchParams.get("branch");
    if (branch && branch.length <= 100) add("branch = ?", branch);

    const sql = `SELECT ${RUN_FIELDS} FROM run ${where.length ? `WHERE ${where.join(" AND ")}` : ""} ORDER BY created_at DESC LIMIT 41`;
    const rows = (await db.prepare(sql).bind(...values).all()).results.map(runOut);
    const page = rows.slice(0, 40);
    for (const run of page) {
        const counts = await db
            .prepare(
                "SELECT COUNT(*) AS total, SUM(CASE WHEN status = 'completed' THEN 1 ELSE 0 END) AS done, " +
                    "SUM(CASE WHEN conclusion IN ('failure', 'timed_out') THEN 1 ELSE 0 END) AS failed, " +
                    "SUM(CASE WHEN COALESCE(json_extract(tests_json, '$.ctest.failed'), 0) + COALESCE(json_extract(tests_json, '$.web.failed'), 0) + " +
                    "COALESCE(json_extract(tests_json, '$.web.timedOut'), 0) + COALESCE(json_extract(tests_json, '$.web.crashed'), 0) > 0 THEN 1 ELSE 0 END) AS tests_failed " +
                    "FROM job WHERE run_id = ?1",
            )
            .bind(run.id)
            .first();
        run.jobs = {
            total: Number(counts.total || 0),
            done: Number(counts.done || 0),
            failed: Number(counts.failed || 0),
            testsFailed: Number(counts.tests_failed || 0),
        };
    }
    return json({ runs: page, more: rows.length > 40 });
}

export async function runDetail(env, id) {
    const db = env.DB;
    const run = runOut(await db.prepare(`SELECT ${RUN_FIELDS} FROM run WHERE id = ?1`).bind(id).first());
    if (!run) return json({ error: "no such run" }, 404);
    return json({ ...run, jobs: await jobsOf(db, id) });
}

export async function changes(env, url) {
    const db = env.DB;
    const since = Number(url.searchParams.get("since") || "0");
    const seq = await currentSeq(db);
    const inFlight = await db.prepare("SELECT COUNT(*) AS count FROM run WHERE status IN ('queued', 'in_progress')").first();
    return json({ seq, changed: seq !== since, inFlight: Number(inFlight.count) });
}
