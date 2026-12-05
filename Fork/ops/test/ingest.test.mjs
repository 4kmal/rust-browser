import assert from "node:assert/strict";
import { test } from "node:test";
import { feedTokenLabel, handleCheckin, handleShip } from "../src/ingest.js";
import { sha256Hex } from "../src/util.js";
import { makeDb } from "./d1.mjs";

const PC_TOKEN = "pc-token-for-tests-only-0123456789";
const OTHER_TOKEN = "other-token-for-tests-only-0123456789";
const INGEST_TOKEN = "ingest-token-for-tests-only-0123456789";

async function environment() {
    return {
        DB: makeDb(),
        FEED_TOKENS: `this-pc=${await sha256Hex(PC_TOKEN)}, laptop=${await sha256Hex(OTHER_TOKEN)}`,
        OPS_INGEST_TOKEN_SHA256: await sha256Hex(INGEST_TOKEN),
    };
}

function post(path, token, body) {
    return new Request(`https://ops.example${path}`, {
        method: "POST",
        headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
        body: typeof body === "string" ? body : JSON.stringify(body),
    });
}

const report = {
    label: "a name the PC chose, which is ignored",
    current: { id: "20261205-082529-e617419", commit: "e6174195dc248f5be717ffc245c4a93dd1a99247", productVersion: "0.1.0" },
    previous: { id: "20261205-081833-18007a5" },
    ready: null,
    state: "idle",
    error: null,
    launcherVersion: "0.1.0",
    cloudFeed: true,
    checkedAt: "2026-12-05T08:28:12Z",
};

test("a feed token's label names the PC", async () => {
    const env = await environment();
    assert.equal(await feedTokenLabel(post("/x", OTHER_TOKEN, {}), env.FEED_TOKENS), "laptop");
    assert.equal(await feedTokenLabel(post("/x", "unknown-token-0123456789abcdef", {}), env.FEED_TOKENS), null);
    assert.equal(await feedTokenLabel(new Request("https://ops.example/x", { method: "POST" }), env.FEED_TOKENS), null);
});

test("a check-in is stored under the token's label, with a short history", async () => {
    const env = await environment();
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, report), env)).status, 204);
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, report), env)).status, 204);
    const updated = { ...report, ready: { id: "20261205-083533-22ff2ba" }, state: "ready" };
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, updated), env)).status, 204);
    const pc = await env.DB.prepare("SELECT * FROM pc").first();
    assert.equal(pc.label, "this-pc");
    assert.equal(pc.current_id, "20261205-082529-e617419");
    assert.equal(pc.ready_id, "20261205-083533-22ff2ba");
    assert.equal(pc.state, "ready");
    assert.equal(pc.cloud_feed, 1);
    // The repeated report adds nothing to the history; the change of state does.
    assert.equal(JSON.parse(pc.history_json).length, 2);
    // Nor to the Activity feed: a running Oxide checks in every minute.
    const events = (await env.DB.prepare("SELECT source, summary FROM event_log ORDER BY id").all()).results.map((row) => ({ ...row }));
    assert.deepEqual(events, [
        { source: "pc", summary: "this-pc · idle · runs 20261205-082529-e617419" },
        { source: "pc", summary: "this-pc · update 20261205-083533-22ff2ba waiting · runs 20261205-082529-e617419" },
    ]);
});

test("a check-in without a known token, too large, or not JSON is refused", async () => {
    const env = await environment();
    assert.equal((await handleCheckin(post("/ingest/checkin", "unknown-token-0123456789abcdef", report), env)).status, 401);
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, "x".repeat(20000)), env)).status, 413);
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, "not json"), env)).status, 400);
    assert.equal((await env.DB.prepare("SELECT COUNT(*) AS count FROM pc").first()).count, 0);
});

test("a check-in's values are checked, not trusted", async () => {
    const env = await environment();
    const odd = { ...report, current: { id: "../../etc" }, state: "hacking", error: "e".repeat(1000), launcherVersion: 7 };
    assert.equal((await handleCheckin(post("/ingest/checkin", PC_TOKEN, odd), env)).status, 204);
    const pc = await env.DB.prepare("SELECT * FROM pc").first();
    assert.equal(pc.current_id, null);
    assert.equal(pc.state, null);
    assert.equal(pc.error.length, 300);
    assert.equal(pc.launcher_version, null);
});

test("a ship's events make one run with its steps", async () => {
    const env = await environment();
    const send = (event) => handleShip(post("/ingest/ship", INGEST_TOKEN, { ship: "20261205-090000-abc", ...event }), env);
    assert.equal((await send({ type: "start", startedAt: "2026-12-05T09:00:00Z", commit: "22ff2ba", branch: "windows-perf", notes: ["Compositor: Leave WebGL extensions disabled"] })).status, 204);
    await send({ type: "step", step: { name: "Building the browser", status: "in_progress", startedAt: "2026-12-05T09:00:05Z" } });
    await send({ type: "step", step: { name: "Building the browser", status: "completed", conclusion: "success", completedAt: "2026-12-05T09:01:00Z" } });
    await send({ type: "step", step: { name: "Testing WebGL pages", status: "in_progress", startedAt: "2026-12-05T09:01:00Z" } });
    let run = await env.DB.prepare("SELECT * FROM run WHERE id = 'ship-20261205-090000-abc'").first();
    assert.equal(run.status, "in_progress");
    assert.equal(run.title, "Compositor: Leave WebGL extensions disabled");

    await send({ type: "end", conclusion: "success", releaseId: "20261205-090230-22ff2ba", where: "the local feed and the cloud feed" });
    run = await env.DB.prepare("SELECT * FROM run WHERE id = 'ship-20261205-090000-abc'").first();
    assert.deepEqual([run.status, run.conclusion, run.release_id], ["completed", "success", "20261205-090230-22ff2ba"]);
    const job = await env.DB.prepare("SELECT * FROM job WHERE run_id = 'ship-20261205-090000-abc'").first();
    const steps = JSON.parse(job.steps_json);
    assert.deepEqual(steps.map((step) => [step.name, step.status]), [["Building the browser", "completed"], ["Testing WebGL pages", "in_progress"]]);
    assert.equal(steps[0].started_at, "2026-12-05T09:00:05Z");
    const events = (await env.DB.prepare("SELECT kind, summary FROM event_log ORDER BY id").all()).results;
    assert.deepEqual(events.map((event) => event.summary), [
        "Ship started · Compositor: Leave WebGL extensions disabled",
        "Building the browser started",
        "Building the browser success",
        "Testing WebGL pages started",
        "Ship success → 20261205-090230-22ff2ba",
    ]);
});

test("ship events need the ingest token and a ship id", async () => {
    const env = await environment();
    assert.equal((await handleShip(post("/ingest/ship", PC_TOKEN, { ship: "20261205-090000-abc", type: "start" }), env)).status, 401);
    assert.equal((await handleShip(post("/ingest/ship", INGEST_TOKEN, { ship: "../x", type: "start" }), env)).status, 400);
    assert.equal((await handleShip(post("/ingest/ship", INGEST_TOKEN, { ship: "20261205-090000-abc", type: "explode" }), env)).status, 400);
});
