// What the page reads. Everything comes from D1; GitHub and the feed bucket are only read by the reconcile and the
// feed sync, which these requests start in the background when their leases allow. The one exception is a run's
// graph, read once from its workflow file the first time the page shows the run (see workflow.js).
//
// The pictures that Fork CI's jobs take of the browser they built are served from D1 too (proofImage).

import { compareCommits } from "./github.js";
import { currentSeq, getState, getStateJson } from "./store.js";
import { hasToken, json, nowIso, repositoryOf } from "./util.js";
import { ensureGraph } from "./workflow.js";

const DEV_BRANCH = "windows-perf";
const CI_WORKFLOW = "Fork CI";

// The systems Fork CI builds Oxide for, in the order the page shows them.
export const PLATFORMS = ["windows", "macos", "linux"];
// The systems that have a stable release: the launcher and the update feed are for Windows.
const STABLE_ON = ["windows"];
// A picture is asked for by the id of the job that took it.
const PROOF_ID = /^gh-\d{1,20}$/;
const RUN_FIELDS =
    "id, source, run_number, workflow, title, event, branch, commit_sha, status, conclusion, created_at, started_at, completed_at, html_url, release_id, summary_json, graph_json";
const JOB_FIELDS =
    "id, run_id, github_job_id, name, os, status, conclusion, created_at, started_at, completed_at, html_url, steps_json, tests_json, tests_checked";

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
    const { summary_json, graph_json, ...rest } = row;
    return { ...rest, summary: parse(summary_json, {}), graph: parse(graph_json) };
}

function jobOut(row) {
    if (!row) return null;
    const { steps_json, tests_json, ...rest } = row;
    return { ...rest, steps: parse(steps_json, []), tests: parse(tests_json) };
}

async function jobsOf(db, runId) {
    const jobs = await db
        .prepare(`SELECT ${JOB_FIELDS} FROM job WHERE run_id = ?1 ORDER BY COALESCE(started_at, '9999'), name`)
        .bind(runId)
        .all();
    return jobs.results.map(jobOut);
}

// A run with its jobs, and its graph read if it has none yet.
async function withJobs(env, run) {
    if (!run) return null;
    let graph = run.graph;
    if (graph === null && run.source === "github") graph = await ensureGraph(env, run.id).catch(() => null);
    return { ...run, graph, jobs: await jobsOf(env.DB, run.id) };
}

function releaseOut(row) {
    if (!row) return null;
    const { notes_json, ...rest } = row;
    return { ...rest, notes: parse(notes_json, []) };
}

// ---- times ----

export function secondsBetween(start, end) {
    const from = Date.parse(start);
    const to = Date.parse(end);
    if (Number.isNaN(from) || Number.isNaN(to) || to < from) return null;
    return Math.round((to - from) / 1000);
}

export function median(values) {
    const sorted = values.filter((value) => typeof value === "number" && Number.isFinite(value)).sort((a, b) => a - b);
    if (!sorted.length) return null;
    const middle = Math.floor(sorted.length / 2);
    return sorted.length % 2 ? sorted[middle] : Math.round((sorted[middle - 1] + sorted[middle]) / 2);
}

// How long each job and each of its steps usually takes: the median of the last `perName` passed jobs of that name.
// `rows` are passed jobs, newest first.
export function usualFrom(rows, perName = 5) {
    const byName = new Map();
    for (const row of rows) {
        const list = byName.get(row.name) || [];
        if (list.length < perName) list.push(row);
        byName.set(row.name, list);
    }
    const usual = {};
    for (const [name, list] of byName) {
        const steps = new Map();
        for (const row of list) {
            for (const step of parse(row.steps_json, [])) {
                if (step.status !== "completed" || step.conclusion !== "success") continue;
                const seconds = secondsBetween(step.started_at, step.completed_at);
                if (seconds === null) continue;
                steps.set(step.name, [...(steps.get(step.name) || []), seconds]);
            }
        }
        usual[name] = {
            seconds: median(list.map((row) => secondsBetween(row.started_at, row.completed_at))),
            runs: list.length,
            steps: Object.fromEntries([...steps].map(([step, values]) => [step, median(values)])),
        };
    }
    return usual;
}

async function usualTimes(db) {
    const rows = await db
        .prepare(
            "SELECT name, started_at, completed_at, steps_json FROM job WHERE status = 'completed' AND conclusion = 'success' " +
                "AND started_at IS NOT NULL AND completed_at IS NOT NULL ORDER BY completed_at DESC LIMIT 300",
        )
        .all();
    return usualFrom(rows.results);
}

// How long a run waited before its first job was made (Fork CI runs one at a time), and for which run.
export function waitOf(run, jobs, others) {
    const firstJob = jobs
        .map((job) => job.created_at || job.started_at)
        .filter(Boolean)
        .sort()[0];
    if (!firstJob) return null;
    const seconds = secondsBetween(run.created_at, firstJob);
    if (seconds === null || seconds < 60) return null;
    const blocker = others
        .filter((other) => other.id !== run.id && other.completed_at && other.completed_at >= run.created_at && other.completed_at <= firstJob)
        .sort((a, b) => (a.completed_at < b.completed_at ? 1 : -1))[0];
    return { seconds, forRun: blocker ? { id: blocker.id, run_number: blocker.run_number, title: blocker.title } : null };
}

// ---- overview ----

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

// One system's card: its stable release (Windows only), its newest builds in Fork CI, and the newest picture of the
// browser running on its runner. A build of the commit that the live release was built from is marked `live`.
async function platform(db, os, live, proof) {
    const jobs = await db
        .prepare(
            "SELECT job.id, job.run_id, job.name, job.status, job.conclusion, job.started_at, job.completed_at, job.html_url, job.tests_json, job.tests_checked, " +
                "job.proof_checked, run.commit_sha, run.title, run.branch, run.run_number, run.html_url AS run_url FROM job JOIN run ON run.id = job.run_id " +
                "WHERE job.os = ?1 AND job.name LIKE '%build and test%' ORDER BY COALESCE(job.started_at, run.created_at) DESC LIMIT 3",
        )
        .bind(os)
        .all();
    const rows = jobs.results.map((row) => {
        const { tests_json, ...rest } = row;
        return { ...rest, tests: parse(tests_json), live: Boolean(live?.commit_sha && rest.commit_sha === live.commit_sha) };
    });
    return {
        os,
        stable: STABLE_ON.includes(os) ? { supported: true, live: live || null } : { supported: false },
        latest: rows[0] || null,
        history: rows,
        proof: proof || null,
    };
}

// The newest picture of each system, without the picture itself.
async function newestProofs(db) {
    const rows = await db
        .prepare(
            "SELECT job_id, run_id, os, run_number, commit_sha, job_started_at, taken_at, mode, content_type, width, height, bytes, meta_json " +
                "FROM proof ORDER BY job_started_at DESC LIMIT 30",
        )
        .all();
    const newest = {};
    for (const row of rows.results) {
        if (newest[row.os]) continue;
        const { meta_json, ...rest } = row;
        newest[row.os] = { ...rest, meta: parse(meta_json, {}), url: `/api/proof/${row.job_id}` };
    }
    return newest;
}

// What D1 hands back for a BLOB: an array of numbers. (The tests' SQLite gives bytes.)
export function bytesOf(value) {
    if (value instanceof Uint8Array) return value;
    if (value instanceof ArrayBuffer) return new Uint8Array(value);
    if (Array.isArray(value)) return Uint8Array.from(value);
    return null;
}

// A job's picture. It never changes once stored, so the browser may keep it.
export async function proofImage(env, request, id) {
    const row = PROOF_ID.test(id) ? await env.DB.prepare("SELECT content_type, sha256, image FROM proof WHERE job_id = ?1").bind(id).first() : null;
    const bytes = row ? bytesOf(row.image) : null;
    if (!bytes) return json({ error: "no such picture" }, 404);
    const headers = {
        "Cache-Control": "private, max-age=31536000, immutable",
        ETag: `"${row.sha256}"`,
        "Cross-Origin-Resource-Policy": "same-origin",
    };
    if (request.headers.get("If-None-Match") === headers.ETag) return new Response(null, { status: 304, headers });
    return new Response(bytes, {
        headers: { ...headers, "Content-Type": row.content_type === "image/jpeg" ? "image/jpeg" : "image/png", "Content-Disposition": "inline" },
    });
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
            .prepare(`SELECT ${RUN_FIELDS} FROM run WHERE source = 'github' AND branch = ?1 ORDER BY created_at DESC LIMIT 8`)
            .bind(DEV_BRANCH)
            .all()
    ).results.map(runOut);
    const current = devRuns[0] ? { ...devRuns[0], jobs: await jobsOf(db, devRuns[0].id) } : null;
    const headCommit = await db
        .prepare("SELECT sha, message, committed_at AS committedAt, url FROM push_commit WHERE branch = ?1 ORDER BY position DESC LIMIT 1")
        .bind(DEV_BRANCH)
        .first();

    // The pipeline shows the run that is going (a newer push waits for it), or else the newest.
    const pipelineRow = devRuns.find((run) => run.status === "in_progress") || devRuns[0] || null;
    let pipeline = null;
    if (pipelineRow) {
        const run = await withJobs(env, pipelineRow);
        pipeline = {
            run,
            waited: waitOf(run, run.jobs, devRuns),
            waiting: devRuns
                .filter((other) => other.id !== run.id && other.status === "queued" && other.created_at >= run.created_at)
                .map((other) => ({ id: other.id, run_number: other.run_number, title: other.title, created_at: other.created_at })),
        };
    }

    const pcs = (await db.prepare("SELECT * FROM pc ORDER BY reported_at DESC").all()).results.map((row) => {
        const { history_json, ...rest } = row;
        return { ...rest, history: parse(history_json, []) };
    });
    const inFlight = await db.prepare("SELECT COUNT(*) AS count FROM run WHERE status IN ('queued', 'in_progress')").first();

    const liveRelease = live ? { ...live, ship: shipOf(live.id) } : null;
    const proofs = await newestProofs(db);
    const platforms = {};
    for (const os of PLATFORMS) platforms[os] = await platform(db, os, liveRelease, proofs[os]);

    return json({
        generatedAt: nowIso(),
        seq: await currentSeq(db),
        inFlight: Number(inFlight.count),
        config: {
            repository: repositoryOf(env),
            githubToken: hasToken(env),
            webhook: Boolean(env.GITHUB_WEBHOOK_SECRET),
            feed: Boolean(env.FEED),
            ship: Boolean(env.OPS_INGEST_TOKEN_SHA256),
            checkin: Boolean(env.FEED_TOKENS),
        },
        github: { reconciledAt: await getState(db, "github_reconciled_at"), rate: await getStateJson(db, "github_rate") },
        stable: {
            live: liveRelease,
            shipping: shipping ? { ...shipping, jobs: await jobsOf(db, shipping.id) } : null,
            notShipped: await notShipped(env, db, live),
            history: releases.map((release) => ({ ...release, ship: shipOf(release.id), live: release.id === liveId })),
        },
        dev: { branch: DEV_BRANCH, head: headCommit || null, current, history: devRuns.slice(0, 6) },
        pipeline,
        usual: await usualTimes(db),
        pcs,
        platforms,
        feed: { stats: await getStateJson(db, "feed_stats"), syncedAt: await getState(db, "feed_synced_at") },
    });
}

// ---- runs ----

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
    if (PLATFORMS.includes(os)) add("EXISTS (SELECT 1 FROM job WHERE job.run_id = run.id AND job.os = ?)", os);
    const branch = url.searchParams.get("branch");
    if (branch && branch.length <= 100) add("branch = ?", branch);

    const sql = `SELECT ${RUN_FIELDS} FROM run ${where.length ? `WHERE ${where.join(" AND ")}` : ""} ORDER BY created_at DESC LIMIT 41`;
    const rows = (await db.prepare(sql).bind(...values).all()).results.map(runOut);
    const page = rows.slice(0, 40);
    for (const run of page) {
        delete run.graph;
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
    const detailed = await withJobs(env, run);
    // A run that waited was waiting for another of its branch, which finished while it waited.
    const finishedSince = run.source === "github"
        ? (await db.prepare(`SELECT ${RUN_FIELDS} FROM run WHERE source = 'github' AND branch IS ?1 AND id != ?2 AND completed_at >= ?3 ORDER BY completed_at LIMIT 4`).bind(run.branch, run.id, run.created_at).all()).results.map(runOut)
        : [];
    return json({ ...detailed, waited: run.source === "github" ? waitOf(detailed, detailed.jobs, finishedSince) : null, usual: await usualTimes(db) });
}

export async function changes(env, url) {
    const db = env.DB;
    const since = Number(url.searchParams.get("since") || "0");
    const seq = await currentSeq(db);
    const inFlight = await db.prepare("SELECT COUNT(*) AS count FROM run WHERE status IN ('queued', 'in_progress')").first();
    return json({ seq, changed: seq !== since, inFlight: Number(inFlight.count) });
}

// ---- trends ----

function stepSeconds(job, pattern) {
    const step = (job?.steps || []).find((candidate) => pattern.test(candidate.name || ""));
    return step ? secondsBetween(step.started_at, step.completed_at) : null;
}

function testsFailedOf(tests) {
    if (!tests) return false;
    return (tests.ctest?.failed || 0) + (tests.web ? tests.web.failed + tests.web.timedOut + tests.web.crashed : 0) > 0;
}

// Fork CI's runs over time, from rows of D1: per run and platform where the time went, the tests and the compiler
// cache; the headline figures; and the tests that failed in more than one run. `runs` are newest first.
export function trendsFrom(runs, jobs, ships, now = Date.now()) {
    const jobsByRun = new Map();
    for (const job of jobs) jobsByRun.set(job.run_id, [...(jobsByRun.get(job.run_id) || []), job]);

    const failures = new Map();
    const testedRuns = Object.fromEntries(PLATFORMS.map((os) => [os, 0]));
    const rows = runs.map((run) => {
        const runJobs = jobsByRun.get(run.id) || [];
        const platforms = {};
        for (const os of PLATFORMS) {
            const libraries = runJobs.find((job) => job.os === os && /third-party/i.test(job.name));
            const buildAndTest = runJobs.find((job) => job.os === os && /build and test/i.test(job.name));
            if (!libraries && !buildAndTest) continue;
            const done = (job) => job && job.status === "completed";
            const librariesSeconds = done(libraries) ? secondsBetween(libraries.started_at, libraries.completed_at) : null;
            const jobSeconds = done(buildAndTest) ? secondsBetween(buildAndTest.started_at, buildAndTest.completed_at) : null;
            const build = done(buildAndTest) ? stepSeconds(buildAndTest, /^Build$/) : null;
            const tests = done(buildAndTest) ? stepSeconds(buildAndTest, /^Tests$/) : null;
            const other = jobSeconds === null ? null : Math.max(0, jobSeconds - (build || 0) - (tests || 0));
            const summary = buildAndTest?.tests || null;
            if (summary && (summary.ctest || summary.web)) {
                testedRuns[os] += 1;
                const names = [
                    ...(summary.ctest?.failedNames || []).map((failure) => ({ name: failure.name, kind: "group" })),
                    ...(summary.web?.failedNames || []).map((failure) => ({ name: failure.name, kind: "page" })),
                ];
                for (const failure of names) {
                    const key = `${os}|${failure.kind}|${failure.name}`;
                    const entry = failures.get(key) || { os, kind: failure.kind, name: failure.name, runs: [] };
                    entry.runs.push(run.run_number ?? run.id);
                    failures.set(key, entry);
                }
            }
            platforms[os] = {
                conclusion: buildAndTest?.status === "completed" ? buildAndTest.conclusion : libraries?.status === "completed" && libraries.conclusion !== "success" ? libraries.conclusion : null,
                phases: { libraries: librariesSeconds, build, tests, other },
                tests: summary && (summary.ctest || summary.web)
                    ? {
                          groupsFailed: summary.ctest?.failed ?? null,
                          groupsTotal: summary.ctest?.total ?? null,
                          pagesFailed: summary.web ? summary.web.failed + summary.web.timedOut + summary.web.crashed : null,
                          pagesPassed: summary.web?.passed ?? null,
                      }
                    : null,
                testsFailed: testsFailedOf(summary),
                testsChecked: Boolean(buildAndTest?.tests_checked),
                cache: summary?.cache ? { hitRate: summary.cache.hitRate, hits: summary.cache.hits, misses: summary.cache.misses, uncacheable: summary.cache.uncacheable ?? 0 } : null,
            };
        }
        const finished = run.status === "completed";
        const anyTestsFailed = Object.values(platforms).some((entry) => entry.testsFailed);
        return {
            id: run.id,
            run_number: run.run_number,
            title: run.title,
            commit_sha: run.commit_sha,
            created_at: run.created_at,
            status: run.status,
            conclusion: run.conclusion,
            passed: finished && run.conclusion === "success" && !anyTestsFailed,
            seconds: finished ? secondsBetween(run.created_at, run.completed_at) : null,
            wait: runJobs.length ? (waitOf(run, runJobs, [])?.seconds ?? 0) : null,
            platforms,
        };
    });

    const finished = rows.filter((row) => row.status === "completed");
    const cancelled = finished.filter((row) => row.conclusion === "cancelled" || row.conclusion === "skipped");
    const judged = finished.filter((row) => !cancelled.includes(row));
    const passed = judged.filter((row) => row.passed);
    const weekAgo = new Date(now - 7 * 24 * 3600 * 1000).toISOString();
    const recentShips = ships.filter((ship) => ship.created_at >= weekAgo);
    const shipTimes = recentShips.filter((ship) => ship.conclusion === "success").map((ship) => secondsBetween(ship.created_at, ship.completed_at));

    return {
        runs: rows.slice().reverse(),
        kpis: {
            passed: { passed: passed.length, judged: judged.length, cancelled: cancelled.length, strip: judged.slice(0, 20).reverse().map((row) => ({ id: row.id, run_number: row.run_number, passed: row.passed })) },
            typical: { seconds: median(passed.map((row) => row.seconds)), spark: finished.slice(0, 20).reverse().map((row) => ({ id: row.id, run_number: row.run_number, seconds: row.seconds })) },
            waiting: { seconds: median(rows.filter((row) => row.wait !== null).map((row) => row.wait)), longest: Math.max(0, ...rows.map((row) => row.wait || 0)) },
            ships: { count: recentShips.length, seconds: median(shipTimes) },
        },
        recurring: [...failures.values()]
            .filter((entry) => entry.runs.length >= 2)
            .map((entry) => ({ ...entry, of: testedRuns[entry.os] }))
            .sort((a, b) => b.runs.length - a.runs.length || a.name.localeCompare(b.name))
            .slice(0, 20),
        testedRuns,
    };
}

export async function trends(env, url) {
    const db = env.DB;
    const limit = Math.min(50, Math.max(5, Number(url.searchParams.get("limit")) || 20));
    const runRows = (
        await db.prepare(`SELECT ${RUN_FIELDS} FROM run WHERE source = 'github' AND workflow = ?1 ORDER BY created_at DESC LIMIT ?2`).bind(CI_WORKFLOW, limit).all()
    ).results.map(runOut);
    const jobRows = (
        await db
            .prepare(
                `SELECT ${JOB_FIELDS} FROM job WHERE run_id IN (SELECT id FROM run WHERE source = 'github' AND workflow = ?1 ORDER BY created_at DESC LIMIT ?2)`,
            )
            .bind(CI_WORKFLOW, limit)
            .all()
    ).results.map(jobOut);
    const ships = (
        await db.prepare("SELECT id, status, conclusion, created_at, completed_at FROM run WHERE source = 'ship' ORDER BY created_at DESC LIMIT 50").all()
    ).results;
    return json({ ...trendsFrom(runRows, jobRows, ships), githubToken: hasToken(env) });
}

// ---- activity ----

export async function events(env, url) {
    const limit = Math.min(200, Math.max(1, Number(url.searchParams.get("limit")) || 50));
    const before = Number(url.searchParams.get("before")) || null;
    const rows = before
        ? await env.DB.prepare("SELECT id, at, source, kind, summary, run_id FROM event_log WHERE id < ?1 ORDER BY id DESC LIMIT ?2").bind(before, limit).all()
        : await env.DB.prepare("SELECT id, at, source, kind, summary, run_id FROM event_log ORDER BY id DESC LIMIT ?1").bind(limit).all();
    return json({ events: rows.results });
}
