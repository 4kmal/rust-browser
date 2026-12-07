// What GitHub tells the dashboard: webhook deliveries (workflow_run, workflow_job, push, ping), checked with the
// webhook's secret, and a reconcile through GitHub's REST API with a read-only token, which backfills runs, refreshes
// those still going, reads the test results from finished jobs' logs and fetches the pictures that jobs took of the
// browser they built.

import { parseTestSummary } from "./summary.js";
import { countProofTry, getState, getStateJson, logEvent, nextSeq, setJobProof, setJobTests, setState, takeLease, upsertJob, upsertRun } from "./store.js";
import { clip, hasToken, hex, isoOrNull, nowIso, parseJson, readBody, readText, repositoryOf, text } from "./util.js";
import { ensureGraph, workflowPathOrNull } from "./workflow.js";
import { imageInfo, unzip } from "./zip.js";

const API = "https://api.github.com";
const WEBHOOK_LIMIT = 5 * 1024 * 1024;
const LOG_LIMIT = 16 * 1024 * 1024;

// A job's picture of the browser it built (Fork/ci/proof.py): the artifact proof-<system>, uploaded by the step
// named here, holding proof.png or proof.jpg, and proof.json.
export const PROOF_STEP = "Keep the picture";
const PROOF_ARTIFACT_LIMIT = 3 * 1024 * 1024;
const PROOF_FILES = { "proof.png": 1_500_000, "proof.jpg": 1_500_000, "proof.json": 8192 };
const PROOF_TRIES = 5;
const PROOF_DAYS = 7;
const SYSTEM_NAMES = { windows: "Windows", macos: "macOS", linux: "Linux" };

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

// A run's title. GitHub titles a run that was started by hand with its workflow's name, and its commit says more.
export function titleOfRun(run) {
    const shown = String(run.display_title || "").split("\n")[0];
    const commit = String(run.head_commit?.message || "").split("\n")[0];
    return (shown && shown !== run.name ? shown : commit || shown) || null;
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
        title: titleOfRun(run),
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

async function githubFetch(env, path, { etag, accept = "application/vnd.github+json", redirect = "follow" } = {}) {
    const headers = {
        Accept: accept,
        Authorization: `Bearer ${env.GITHUB_TOKEN}`,
        "User-Agent": "oxide-ops",
        "X-GitHub-Api-Version": "2022-11-28",
    };
    if (etag) headers["If-None-Match"] = etag;
    const response = await fetch(`${API}${path}`, { headers, redirect });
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

// Whether a job has uploaded its picture. A job that is still going has, once the step that uploads it is done:
// the picture is taken before the tests, so that it need not wait for them.
export function proofIsUploaded(job) {
    if (job.status === "completed") return true;
    let steps;
    try {
        steps = JSON.parse(job.steps_json || "[]");
    } catch {
        return false;
    }
    return Array.isArray(steps) && steps.some((step) => step?.name === PROOF_STEP && step.status === "completed");
}

// Fetches a job's picture and stores it, or notes that the job has none. An answer from GitHub that may be different
// next time (a server error, a limit) settles nothing, and the job is tried again, up to PROOF_TRIES times.
export async function readProof(env, job) {
    const db = env.DB;
    const system = SYSTEM_NAMES[job.os] || job.os;
    const run = job.run_number ? `run #${job.run_number}` : "a run";
    const none = async (why) => {
        await setJobProof(db, job, null);
        await logEvent(db, { source: "github", kind: "picture", summary: `No picture of ${system} from ${run}: ${why}`, runId: job.run_id });
    };

    await countProofTry(db, job.id);
    const repository = repositoryOf(env);
    const list = await githubFetch(env, `/repos/${repository}/actions/runs/${job.github_run_id}/artifacts?name=proof-${job.os}&per_page=10`);
    if (list.status === 404 || list.status === 410) return none("GitHub has no artifacts of its run");
    if (!list.ok) return;
    const listed = await list.json().catch(() => null);
    const artifact = (Array.isArray(listed?.artifacts) ? listed.artifacts : [])
        // A run that was started again keeps the artifacts of its earlier tries.
        .filter((item) => item?.name === `proof-${job.os}` && !item.expired && (!item.created_at || item.created_at >= job.started_at))
        .sort((a, b) => ((a.created_at || "") < (b.created_at || "") ? 1 : -1))[0];
    if (!artifact) return none("its job uploaded none");
    if (!(Number(artifact.size_in_bytes) <= PROOF_ARTIFACT_LIMIT)) return none("its artifact is larger than 3 MB");

    // GitHub answers with the address of the archive in its file storage. That address is asked for without the
    // token: it is only for GitHub's API.
    const asked = await githubFetch(env, `/repos/${repository}/actions/artifacts/${Number(artifact.id)}/zip`, { redirect: "manual" });
    if (asked.status === 404 || asked.status === 410) return none("its artifact is gone");
    let download = asked;
    if (asked.status >= 300 && asked.status < 400) {
        let address;
        try {
            address = new URL(asked.headers.get("Location"));
        } catch {
            return;
        }
        if (address.protocol !== "https:" || address.hostname === new URL(API).hostname) return;
        download = await fetch(address, { headers: { "User-Agent": "oxide-ops" } });
    }
    if (!download.ok) return;
    const archive = await readBody(download, PROOF_ARTIFACT_LIMIT);
    if (!archive) return none("its artifact is larger than 3 MB");

    const files = await unzip(archive, PROOF_FILES);
    const image = files?.get("proof.png") || files?.get("proof.jpg");
    const info = image ? imageInfo(image) : null;
    if (!info) return none("its artifact holds no picture that can be read");
    const told = parseJson(files.get("proof.json") || new Uint8Array()) || {};
    const mode = told.mode === "window" || told.mode === "headless" ? told.mode : null;
    await setJobProof(db, job, {
        image,
        type: info.type,
        width: info.width,
        height: info.height,
        sha256: hex(await crypto.subtle.digest("SHA-256", image)),
        takenAt: isoOrNull(told.takenAt),
        mode,
        // What the job says of itself is only shown beside the picture; the system, run and commit come from GitHub.
        meta: { runner: clip(told.runner, 60), arch: clip(told.arch, 20), title: clip(told.title, 120), system: clip(told.system, 120) },
    });
    const how = mode === "window" ? "its window on the runner's screen" : mode === "headless" ? "the page drawn without a window" : "a picture";
    await logEvent(db, { source: "github", kind: "picture", summary: `Oxide on ${system} in ${run}: ${how}, ${Math.round(image.byteLength / 1024)} KB`, runId: job.run_id });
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

    // The picture of one test job, newest first: a job newer than the newest picture of its system, tried a few
    // times at most, and only while its artifact can still be there.
    const pictured = await db
        .prepare(
            "SELECT job.id, job.os, job.run_id, job.status, job.started_at, job.steps_json, run.github_run_id, run.run_number, run.commit_sha " +
                "FROM job JOIN run ON run.id = job.run_id WHERE job.github_job_id IS NOT NULL AND job.os IS NOT NULL AND job.name LIKE '%build and test%' " +
                "AND job.proof_checked = 0 AND job.proof_tries < ?1 AND job.started_at > ?2 AND run.github_run_id IS NOT NULL " +
                "AND (job.status = 'in_progress' OR (job.status = 'completed' AND job.conclusion IN ('success', 'failure'))) " +
                "AND NOT EXISTS (SELECT 1 FROM proof WHERE proof.os = job.os AND proof.job_started_at >= job.started_at) " +
                "ORDER BY job.started_at DESC LIMIT 8",
        )
        .bind(PROOF_TRIES, new Date(Date.now() - PROOF_DAYS * 24 * 3600 * 1000).toISOString())
        .all();
    const withPicture = pictured.results.find(proofIsUploaded);
    if (withPicture) await readProof(env, withPicture);

    await setState(db, "github_reconciled_at", nowIso());
    return { runs: runs.results.length, tests: jobs.results.length, pictures: withPicture ? 1 : 0 };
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
