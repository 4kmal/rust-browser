// What GitHub tells the dashboard: webhook deliveries (workflow_run, workflow_job, push, ping), checked with the
// webhook's secret, and a reconcile through GitHub's REST API with a read-only token, which backfills runs, refreshes
// those still going and reads the test results from finished jobs' logs.

import { parseTestSummary } from "./summary.js";
import { getState, getStateJson, logEvent, nextSeq, setJobTests, setState, takeLease, upsertJob, upsertRun } from "./store.js";
import { hasToken, nowIso, parseJson, readBody, readText, repositoryOf, text } from "./util.js";
import { ensureGraph, workflowPathOrNull } from "./workflow.js";

const API = "https://api.github.com";
const WEBHOOK_LIMIT = 5 * 1024 * 1024;
const LOG_LIMIT = 16 * 1024 * 1024;

export function osOfJob(name) {
    if (/windows/i.test(name || "")) return "windows";
    if (/linux/i.test(name || "")) return "linux";
    if (/macos/i.test(name || "")) return "macos";
    return null;
}

export function isTestJob(name) {
    return /build and test/i.test(name || "");
}

function status(value) {
    if (value === "completed") return "completed";
    if (value === "in_progress") return "in_progress";
    return "queued";
}

export function runRowFromGitHub(run) {
    const done = run.status === "completed";
    return {
        id: `gh-${run.id}-${run.run_attempt || 1}`,
        source: "github",
        github_run_id: run.id,
        attempt: run.run_attempt || 1,
        run_number: Number.isInteger(run.run_number) ? run.run_number : null,
        workflow: run.name || null,
        workflow_path: workflowPathOrNull(run.path),
        title: (run.display_title || run.head_commit?.message || "").split("\n")[0] || null,
        event: run.event || null,
        branch: run.head_branch || null,
        commit_sha: run.head_sha || null,
        status: status(run.status),
        conclusion: done ? run.conclusion || null : null,
        created_at: run.created_at || nowIso(),
        started_at: run.run_started_at || null,
        completed_at: done ? run.updated_at || null : null,
        html_url: run.html_url || null,
    };
}

export function jobRowFromGitHub(job) {
    const done = job.status === "completed";
    const steps = Array.isArray(job.steps)
        ? job.steps.map((step) => ({
              number: step.number,
              name: step.name,
              status: status(step.status),
              conclusion: step.conclusion || null,
              started_at: step.started_at || null,
              completed_at: step.completed_at || null,
          }))
        : null;
    return {
        id: `gh-${job.id}`,
        run_id: `gh-${job.run_id}-${job.run_attempt || 1}`,
        github_job_id: job.id,
        name: job.name || "job",
        os: osOfJob(job.name),
        status: status(job.status),
        conclusion: done ? job.conclusion || null : null,
        created_at: job.created_at || null,
        started_at: job.started_at || null,
        completed_at: done ? job.completed_at || null : null,
        html_url: job.html_url || null,
        steps_json: steps ? JSON.stringify(steps) : null,
    };
}

export async function verifySignature(secret, body, header) {
    const match = /^sha256=([0-9a-f]{64})$/.exec(header || "");
    if (!secret || !match) return false;
    const key = await crypto.subtle.importKey("raw", new TextEncoder().encode(secret), { name: "HMAC", hash: "SHA-256" }, false, ["verify"]);
    const signature = Uint8Array.from(match[1].match(/../g), (pair) => parseInt(pair, 16));
    return crypto.subtle.verify("HMAC", key, signature, body);
}

async function recordPush(db, payload) {
    const branch = (payload.ref || "").replace(/^refs\/heads\//, "");
    if (!branch || !Array.isArray(payload.commits)) return;
    const last = await db.prepare("SELECT MAX(position) AS position FROM push_commit WHERE branch = ?1").bind(branch).first();
    let position = Number(last?.position ?? 0);
    for (const commit of payload.commits.slice(0, 200)) {
        if (typeof commit.id !== "string" || !/^[0-9a-f]{40}$/.test(commit.id)) continue;
        position += 1;
        await db
            .prepare(
                "INSERT INTO push_commit (sha, branch, message, author, committed_at, url, position) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) " +
                    "ON CONFLICT(sha) DO NOTHING",
            )
            .bind(
                commit.id,
                branch,
                (commit.message || "").split("\n")[0].slice(0, 300),
                (commit.author?.name || "").slice(0, 100),
                commit.timestamp || null,
                commit.url || null,
                position,
            )
            .run();
    }
    await setState(db, `head:${branch}`, payload.after || payload.head_commit?.id || "");
    await nextSeq(db);
}

const firstLine = (value) => String(value || "").split("\n")[0];

// One line for the Activity feed about a delivery.
export function describeDelivery(event, payload) {
    if (event === "workflow_run" && payload.workflow_run) {
        const run = payload.workflow_run;
        const number = Number.isInteger(run.run_number) ? ` #${run.run_number}` : "";
        const outcome = run.status === "completed" && run.conclusion ? ` · ${run.conclusion}` : "";
        return { kind: `workflow_run.${payload.action || "event"}`, summary: `${run.name || "Workflow"}${number} ${payload.action || run.status}${outcome} · ${firstLine(run.display_title)}`, runId: `gh-${run.id}-${run.run_attempt || 1}` };
    }
    if (event === "workflow_job" && payload.workflow_job) {
        const job = payload.workflow_job;
        const running = (job.steps || []).find((step) => step.status === "in_progress");
        const outcome = job.status === "completed" && job.conclusion ? ` · ${job.conclusion}` : running ? ` · ${running.name}` : "";
        return { kind: `workflow_job.${payload.action || "event"}`, summary: `${job.name || "Job"} → ${payload.action || job.status}${outcome}`, runId: `gh-${job.run_id}-${job.run_attempt || 1}` };
    }
    if (event === "push") {
        const branch = (payload.ref || "").replace(/^refs\/heads\//, "");
        const count = Array.isArray(payload.commits) ? payload.commits.length : 0;
        return { kind: "push", summary: `${count} commit${count === 1 ? "" : "s"} to ${branch || "?"} · ${firstLine(payload.head_commit?.message)}`, runId: null };
    }
    if (event === "ping") return { kind: "ping", summary: "GitHub checked the webhook", runId: null };
    return { kind: event || "event", summary: `${event || "An event"} (not used)`, runId: null };
}

export async function handleWebhook(request, env, ctx) {
    const body = await readBody(request, WEBHOOK_LIMIT);
    if (body === null) return text("too large", 413);
    // NB: Nothing is looked at before the signature checks out.
    if (!(await verifySignature(env.GITHUB_WEBHOOK_SECRET, body, request.headers.get("X-Hub-Signature-256")))) {
        return text("bad signature", 401);
    }
    const payload = parseJson(body);
    if (!payload || typeof payload !== "object") return text("not JSON", 400);
    if (payload.repository?.full_name !== repositoryOf(env)) return text("another repository", 403);

    const db = env.DB;
    const event = request.headers.get("X-GitHub-Event") || "";
    const delivery = request.headers.get("X-GitHub-Delivery") || "";
    if (delivery) {
        const inserted = await db
            .prepare("INSERT INTO webhook_delivery (id, event, received_at) VALUES (?1, ?2, ?3) ON CONFLICT(id) DO NOTHING")
            .bind(delivery.slice(0, 100), event.slice(0, 50), nowIso())
            .run();
        if ((inserted.meta?.changes ?? 0) === 0) return text("already seen", 200);
    }
    const line = describeDelivery(event, payload);
    await logEvent(db, { source: "github", ...line });

    switch (event) {
        case "ping":
            return text("pong", 200);
        case "workflow_run":
            if (payload.workflow_run) {
                const row = runRowFromGitHub(payload.workflow_run);
                await upsertRun(db, row);
                // The graph of the run's jobs, from its workflow file; the webhook answers without waiting for it.
                const work = ensureGraph(env, row.id).catch(() => {});
                if (ctx?.waitUntil) ctx.waitUntil(work);
                else await work;
            }
            return text("ok", 202);
        case "workflow_job":
            if (payload.workflow_job) {
                const job = payload.workflow_job;
                // The run may not be known yet; a placeholder keeps the job attached until the run's own event comes.
                await upsertRun(db, {
                    id: `gh-${job.run_id}-${job.run_attempt || 1}`,
                    source: "github",
                    github_run_id: job.run_id,
                    attempt: job.run_attempt || 1,
                    workflow: job.workflow_name || null,
                    branch: job.head_branch || null,
                    commit_sha: job.head_sha || null,
                    status: "queued",
                    created_at: job.created_at || nowIso(),
                });
                await upsertJob(db, jobRowFromGitHub(job));
            }
            return text("ok", 202);
        case "push":
            await recordPush(db, payload);
            return text("ok", 202);
        default:
            return text("ignored", 202);
    }
}

// ---- REST ----

export { hasToken };

async function githubFetch(env, path, { etag, accept = "application/vnd.github+json" } = {}) {
    const headers = {
        Accept: accept,
        Authorization: `Bearer ${env.GITHUB_TOKEN}`,
        "User-Agent": "oxide-ops",
        "X-GitHub-Api-Version": "2022-11-28",
    };
    if (etag) headers["If-None-Match"] = etag;
    const response = await fetch(`${API}${path}`, { headers, redirect: "follow" });
    const remaining = response.headers.get("X-RateLimit-Remaining");
    if (remaining !== null) {
        await setState(env.DB, "github_rate", { remaining: Number(remaining), reset: Number(response.headers.get("X-RateLimit-Reset") || 0) });
    }
    return response;
}

async function refreshJobs(env, run) {
    const response = await githubFetch(env, `/repos/${repositoryOf(env)}/actions/runs/${run.github_run_id}/attempts/${run.attempt || 1}/jobs?per_page=100`);
    if (!response.ok) return;
    const body = await response.json();
    for (const job of body.jobs || []) await upsertJob(env.DB, jobRowFromGitHub(job));
}

async function readTests(env, job) {
    const response = await githubFetch(env, `/repos/${repositoryOf(env)}/actions/jobs/${job.github_job_id}/logs`, { accept: "application/vnd.github+json" });
    if (response.status === 404 || response.status === 410) {
        await setJobTests(env.DB, job.id, null);
        return;
    }
    if (!response.ok) return;
    const { text: log } = await readText(response, LOG_LIMIT);
    await setJobTests(env.DB, job.id, parseTestSummary(log));
}

// Reads what changed on GitHub. `minimumSeconds` keeps it from running more often than that.
export async function reconcile(env, { minimumSeconds = 5 } = {}) {
    if (!hasToken(env)) return { skipped: "no GitHub token" };
    const db = env.DB;
    if (!(await takeLease(db, "lease:github", minimumSeconds))) return { skipped: "ran recently" };
    const rate = await getStateJson(db, "github_rate");
    if (rate && rate.remaining < 100 && rate.reset * 1000 > Date.now()) return { skipped: "GitHub's limit is nearly used up" };

    const etag = await getState(db, "github_runs_etag");
    const response = await githubFetch(env, `/repos/${repositoryOf(env)}/actions/runs?per_page=30`, { etag });
    if (response.status === 200) {
        const body = await response.json();
        for (const run of body.workflow_runs || []) await upsertRun(db, runRowFromGitHub(run));
        const newEtag = response.headers.get("ETag");
        if (newEtag) await setState(db, "github_runs_etag", newEtag);
    } else if (response.status !== 304) {
        return { error: `GitHub answered ${response.status}` };
    }

    // Jobs of the runs that are going, or finished in the last hour without their jobs finished too.
    const recent = new Date(Date.now() - 3600 * 1000).toISOString();
    const runs = await db
        .prepare(
            "SELECT id, github_run_id, attempt FROM run WHERE source = 'github' AND (status IN ('queued', 'in_progress') OR " +
                "(completed_at > ?1 AND EXISTS (SELECT 1 FROM job WHERE job.run_id = run.id AND job.status != 'completed')) OR " +
                "(created_at > ?1 AND NOT EXISTS (SELECT 1 FROM job WHERE job.run_id = run.id))) ORDER BY created_at DESC LIMIT 5",
        )
        .bind(recent)
        .all();
    for (const run of runs.results) await refreshJobs(env, run);

    // Graphs of the newest runs that have none yet, one at a time.
    const graphless = await db
        .prepare("SELECT id FROM run WHERE source = 'github' AND graph_json IS NULL AND commit_sha IS NOT NULL ORDER BY created_at DESC LIMIT 1")
        .first();
    if (graphless) await ensureGraph(env, graphless.id).catch(() => {});

    // Test results of finished test jobs, two at a time.
    const jobs = await db
        .prepare(
            "SELECT id, github_job_id, name FROM job WHERE github_job_id IS NOT NULL AND status = 'completed' AND tests_checked = 0 " +
                "AND conclusion IN ('success', 'failure') AND name LIKE '%build and test%' ORDER BY completed_at DESC LIMIT 2",
        )
        .all();
    for (const job of jobs.results) await readTests(env, job);
    await setState(db, "github_reconciled_at", nowIso());
    return { runs: runs.results.length, tests: jobs.results.length };
}

// The commits on `branch` after `base`, newest first, from GitHub's compare (cached for ten minutes per pair).
export async function compareCommits(env, base, branch) {
    if (!hasToken(env) || !base) return null;
    const db = env.DB;
    const head = (await getState(db, `head:${branch}`)) || branch;
    const cacheKey = `compare:${base}:${head}`;
    const cached = await getStateJson(db, "compare_cache");
    if (cached && cached.key === cacheKey && Date.parse(cached.at) > Date.now() - 600 * 1000) return cached.value;
    const response = await githubFetch(env, `/repos/${repositoryOf(env)}/compare/${base}...${branch}`);
    if (!response.ok) return null;
    const body = await response.json();
    const value = {
        aheadBy: body.ahead_by ?? 0,
        commits: (body.commits || [])
            .slice(-30)
            .reverse()
            .map((commit) => ({
                sha: commit.sha,
                message: (commit.commit?.message || "").split("\n")[0],
                committedAt: commit.commit?.committer?.date || null,
                url: commit.html_url || null,
            })),
    };
    await setState(db, "compare_cache", { key: cacheKey, at: nowIso(), value });
    return value;
}
