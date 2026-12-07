import assert from "node:assert/strict";
import { test } from "node:test";
import { handleWebhook, jobRowFromGitHub, osOfJob, runRowFromGitHub, titleOfRun, verifySignature } from "../src/github.js";
import { makeDb } from "./d1.mjs";

const SECRET = "webhook-secret-for-tests-only";
const REPOSITORY = "4kmal/rust-browser";

async function sign(body, secret = SECRET) {
    const key = await crypto.subtle.importKey("raw", new TextEncoder().encode(secret), { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
    const signature = await crypto.subtle.sign("HMAC", key, new TextEncoder().encode(body));
    return `sha256=${[...new Uint8Array(signature)].map((byte) => byte.toString(16).padStart(2, "0")).join("")}`;
}

async function deliver(env, event, payload, { delivery = crypto.randomUUID(), signature } = {}) {
    const body = JSON.stringify(payload);
    const request = new Request("https://ops.example/hooks/github", {
        method: "POST",
        body,
        headers: {
            "X-GitHub-Event": event,
            "X-GitHub-Delivery": delivery,
            "X-Hub-Signature-256": signature ?? (await sign(body)),
            "Content-Type": "application/json",
        },
    });
    return handleWebhook(request, env);
}

function environment() {
    return { DB: makeDb(), GITHUB_WEBHOOK_SECRET: SECRET, GITHUB_REPOSITORY: REPOSITORY };
}

const repository = { full_name: REPOSITORY };
const workflowRun = (overrides = {}) => ({
    id: 47499863104,
    run_attempt: 1,
    name: "Fork CI",
    display_title: "Compositor: Leave WebGL extensions disabled until asked for on Linux",
    event: "push",
    head_branch: "windows-perf",
    head_sha: "22ff2ba405741d31a2558771e3a8bbb6c5b90e5a",
    status: "in_progress",
    conclusion: null,
    created_at: "2026-12-05T08:35:07Z",
    run_started_at: "2026-12-05T08:35:07Z",
    updated_at: "2026-12-05T08:40:00Z",
    html_url: "https://github.com/4kmal/rust-browser/actions/runs/47499863104",
    ...overrides,
});
const workflowJob = (overrides = {}) => ({
    id: 145600000001,
    run_id: 47499863104,
    run_attempt: 1,
    workflow_name: "Fork CI",
    head_branch: "windows-perf",
    head_sha: "22ff2ba405741d31a2558771e3a8bbb6c5b90e5a",
    name: "Linux, build and test",
    status: "in_progress",
    conclusion: null,
    created_at: "2026-12-05T08:37:30Z",
    started_at: "2026-12-05T08:37:37Z",
    completed_at: null,
    html_url: "https://github.com/4kmal/rust-browser/actions/runs/47499863104/job/145600000001",
    steps: [
        { number: 1, name: "Set up job", status: "completed", conclusion: "success", started_at: "2026-12-05T08:37:37Z", completed_at: "2026-12-05T08:37:40Z" },
        { number: 2, name: "Build", status: "in_progress", conclusion: null, started_at: "2026-12-05T08:39:00Z", completed_at: null },
    ],
    ...overrides,
});

test("only a correct signature is accepted", async () => {
    const body = new TextEncoder().encode("{}");
    assert.equal(await verifySignature(SECRET, body, await sign("{}")), true);
    assert.equal(await verifySignature(SECRET, body, await sign("{}", "another secret")), false);
    assert.equal(await verifySignature(SECRET, body, "sha256=00"), false);
    assert.equal(await verifySignature("", body, await sign("{}")), false);
});

test("a delivery with a wrong signature is refused before anything is stored", async () => {
    const env = environment();
    const response = await deliver(env, "workflow_run", { repository, workflow_run: workflowRun() }, { signature: await sign("something else") });
    assert.equal(response.status, 401);
    assert.equal((await env.DB.prepare("SELECT COUNT(*) AS count FROM run").first()).count, 0);
    assert.equal((await env.DB.prepare("SELECT COUNT(*) AS count FROM webhook_delivery").first()).count, 0);
});

test("a delivery about another repository is refused", async () => {
    const env = environment();
    const response = await deliver(env, "workflow_run", { repository: { full_name: "someone/else" }, workflow_run: workflowRun() });
    assert.equal(response.status, 403);
});

test("ping answers, and a delivery that comes again is counted once", async () => {
    const env = environment();
    assert.equal(await (await deliver(env, "ping", { repository, zen: "Keep it logically awesome." }, { delivery: "d-1" })).text(), "pong");
    const again = await deliver(env, "ping", { repository }, { delivery: "d-1" });
    assert.equal(await again.text(), "already seen");
});

test("runs and jobs are stored, and a late delivery never takes them back", async () => {
    const env = environment();
    await deliver(env, "workflow_job", { repository, workflow_job: workflowJob() });
    // The job arrived before its run: the run exists as a placeholder.
    let run = await env.DB.prepare("SELECT * FROM run WHERE id = 'gh-47499863104-1'").first();
    assert.equal(run.status, "queued");
    await deliver(env, "workflow_run", { repository, workflow_run: workflowRun() });
    run = await env.DB.prepare("SELECT * FROM run WHERE id = 'gh-47499863104-1'").first();
    assert.equal(run.status, "in_progress");
    assert.equal(run.title, "Compositor: Leave WebGL extensions disabled until asked for on Linux");

    const finished = workflowJob({ status: "completed", conclusion: "success", completed_at: "2026-12-05T09:30:00Z" });
    await deliver(env, "workflow_job", { repository, workflow_job: finished });
    // An older "in progress" delivery that arrives after the job finished.
    await deliver(env, "workflow_job", { repository, workflow_job: workflowJob() });
    const job = await env.DB.prepare("SELECT * FROM job WHERE id = 'gh-145600000001'").first();
    assert.equal(job.status, "completed");
    assert.equal(job.conclusion, "success");
    assert.equal(job.os, "linux");
    assert.equal(JSON.parse(job.steps_json).length, 2);

    await deliver(env, "workflow_run", { repository, workflow_run: workflowRun({ status: "completed", conclusion: "failure", updated_at: "2026-12-05T10:00:00Z" }) });
    run = await env.DB.prepare("SELECT * FROM run WHERE id = 'gh-47499863104-1'").first();
    assert.deepEqual([run.status, run.conclusion, run.completed_at], ["completed", "failure", "2026-12-05T10:00:00Z"]);
});

test("pushes are kept in the order they came", async () => {
    const env = environment();
    const commit = (id, message) => ({ id, message, timestamp: "2026-12-05T08:00:00Z", url: `https://github.com/x/${id}`, author: { name: "4kmal" } });
    await deliver(env, "push", { repository, ref: "refs/heads/windows-perf", after: "b".repeat(40), commits: [commit("a".repeat(40), "First\n\nbody"), commit("b".repeat(40), "Second")] });
    await deliver(env, "push", { repository, ref: "refs/heads/windows-perf", after: "c".repeat(40), commits: [commit("c".repeat(40), "Third")] });
    const rows = (await env.DB.prepare("SELECT sha, message, position FROM push_commit ORDER BY position").all()).results;
    assert.deepEqual(rows.map((row) => [row.message, row.position]), [["First", 1], ["Second", 2], ["Third", 3]]);
});

test("a run keeps its number, its workflow file and its real start; a job when it was made; each delivery a line in the feed", async () => {
    const env = environment();
    // The job's event comes first, and its placeholder run takes the job's time.
    await deliver(env, "workflow_job", { repository, action: "in_progress", workflow_job: workflowJob() });
    let run = await env.DB.prepare("SELECT * FROM run WHERE id = 'gh-47499863104-1'").first();
    assert.equal(run.created_at, "2026-12-05T08:37:30Z");
    await deliver(env, "workflow_run", { repository, action: "requested", workflow_run: workflowRun({ run_number: 6, path: ".github/workflows/fork-ci.yml", created_at: "2026-12-05T08:14:26Z" }) });
    run = await env.DB.prepare("SELECT * FROM run WHERE id = 'gh-47499863104-1'").first();
    assert.deepEqual([run.run_number, run.workflow_path, run.created_at], [6, ".github/workflows/fork-ci.yml", "2026-12-05T08:14:26Z"]);
    // Its graph could not be read (the tests have no network), so it is tried again later.
    assert.equal(run.graph_json, null);
    const job = await env.DB.prepare("SELECT created_at FROM job WHERE id = 'gh-145600000001'").first();
    assert.equal(job.created_at, "2026-12-05T08:37:30Z");

    await deliver(env, "push", { repository, ref: "refs/heads/windows-perf", after: "a".repeat(40), head_commit: { message: "Fork: Something\n\nbody" }, commits: [{ id: "a".repeat(40), message: "Fork: Something" }] });
    const events = (await env.DB.prepare("SELECT source, kind, summary, run_id FROM event_log ORDER BY id").all()).results.map((row) => ({ ...row }));
    assert.deepEqual(events, [
        { source: "github", kind: "workflow_job.in_progress", summary: "Linux, build and test → in_progress · Build", run_id: "gh-47499863104-1" },
        { source: "github", kind: "workflow_run.requested", summary: "Fork CI #6 requested · Compositor: Leave WebGL extensions disabled until asked for on Linux", run_id: "gh-47499863104-1" },
        { source: "github", kind: "push", summary: "1 commit to windows-perf · Fork: Something", run_id: null },
    ]);
    // A path that is not a workflow file is not kept.
    assert.equal(runRowFromGitHub(workflowRun({ path: "../secrets.yml" })).workflow_path, null);
});

test("rows from GitHub's objects", () => {
    assert.equal(osOfJob("Windows, third-party libraries"), "windows");
    assert.equal(osOfJob("Oxide's launcher and cloud feed"), null);
    const run = runRowFromGitHub(workflowRun({ run_attempt: 2 }));
    assert.equal(run.id, "gh-47499863104-2");
    assert.equal(run.completed_at, null);
    const job = jobRowFromGitHub(workflowJob({ status: "queued", steps: undefined }));
    assert.equal(job.status, "queued");
    assert.equal(job.steps_json, null);
});

test("a run started by hand is titled by its commit", () => {
    const message = "Fork: Write down Fork CI's run 46" + String.fromCharCode(10, 10) + "The first run with macOS's caches warm.";
    // GitHub gives such a run its workflow's name as its title.
    assert.equal(titleOfRun({ name: "Fork CI", display_title: "Fork CI", event: "workflow_dispatch", head_commit: { message } }), "Fork: Write down Fork CI's run 46");
    assert.equal(runRowFromGitHub(workflowRun({ display_title: "Fork CI", event: "workflow_dispatch", head_commit: { message } })).title, "Fork: Write down Fork CI's run 46");
    // A push's title is its commit's already, and a title someone gave a run is kept.
    assert.equal(titleOfRun({ name: "Fork CI", display_title: "Compositor: Smooth corners", head_commit: { message: "Something else" } }), "Compositor: Smooth corners");
    // Without a commit there is only the workflow's name, and without either, nothing.
    assert.equal(titleOfRun({ name: "Fork CI", display_title: "Fork CI" }), "Fork CI");
    assert.equal(titleOfRun({ name: "Fork CI" }), null);
});
