import assert from "node:assert/strict";
import { test } from "node:test";
import { syncFeed } from "../src/feed.js";
import { currentSeq, sweepLost, takeLease, upsertJob, upsertRun } from "../src/store.js";
import worker from "../src/worker.js";
import { makeDb } from "./d1.mjs";

// A stand-in for an R2 bucket binding, holding the feed's files.
function bucket(files) {
    return {
        async get(key) {
            return key in files ? { text: async () => files[key] } : null;
        },
        async list({ prefix }) {
            const objects = Object.keys(files)
                .filter((key) => key.startsWith(prefix))
                .map((key) => ({ key, size: files[key].length }));
            return { objects, truncated: false };
        },
    };
}

const manifest = (id, commit, notes) =>
    JSON.stringify({ schema: 1, id, productVersion: "0.1.0", commit, branch: "windows-perf", dirty: false, publishedAt: `${id.slice(0, 4)}-${id.slice(4, 6)}-${id.slice(6, 8)}T00:00:00Z`, notes, package: { name: "oxide.zip", size: 89598382, sha256: "0".repeat(64) } });

function feedFiles() {
    const a = "20261205-081833-18007a5";
    const b = "20261205-082529-e617419";
    return {
        "latest.json": manifest(b, "e".repeat(40), ["Fork: Tell a redirected root by where it really is"]),
        "releases.json": JSON.stringify({ schema: 1, releases: [{ id: b }, { id: a }] }),
        [`releases/${a}/manifest.json`]: manifest(a, "1".repeat(40), ["Fork: Keep Ladybird's vcpkg on the Windows runners"]),
        [`releases/${b}/manifest.json`]: manifest(b, "e".repeat(40), ["Fork: Tell a redirected root by where it really is"]),
        [`releases/${b}/oxide.zip`]: "zip bytes",
    };
}

function environment() {
    return { DB: makeDb(), FEED: bucket(feedFiles()), DEV_ALLOW_LOCAL: "1", GITHUB_REPOSITORY: "4kmal/rust-browser" };
}

async function get(env, path, host = "http://127.0.0.1:8787") {
    const pending = [];
    const response = await worker.fetch(new Request(`${host}${path}`), env, { waitUntil: (promise) => pending.push(promise) });
    await Promise.all(pending);
    return response;
}

test("a lease is held until it runs out", async () => {
    const db = makeDb();
    assert.equal(await takeLease(db, "lease:test", 60, 1000), true);
    assert.equal(await takeLease(db, "lease:test", 60, 2000), false);
    assert.equal(await takeLease(db, "lease:test", 60, 1000 + 61000), true);
});

test("the feed's releases are copied, and the live one is known", async () => {
    const env = environment();
    await syncFeed(env, { minimumSeconds: 0 });
    const releases = (await env.DB.prepare("SELECT id, commit_sha, in_feed FROM release ORDER BY id").all()).results;
    assert.equal(releases.length, 2);
    const body = await (await get(env, "/api/overview")).json();
    assert.equal(body.stable.live.id, "20261205-082529-e617419");
    assert.deepEqual(body.stable.live.notes, ["Fork: Tell a redirected root by where it really is"]);
    assert.equal(body.stable.history.length, 2);
    assert.equal(body.stable.history[0].live, true);
    assert.equal(body.feed.stats.releases, 2);
});

test("a release's package is known by name and hash, also of releases stored before those were kept", async () => {
    const env = environment();
    const hash = "5f".repeat(32);
    const older = "20261205-081833-18007a5";
    env.FEED = bucket({ ...feedFiles(), [`releases/${older}/manifest.json`]: manifest(older, "1".repeat(40), ["An older one"]).replace("0".repeat(64), hash.toUpperCase()).replace("oxide.zip", "../oxide.zip") });
    // As the Worker stored it before: no name and no hash.
    await env.DB.prepare("INSERT INTO release (id, commit_sha, in_feed, change_seq) VALUES (?1, ?2, 1, 1)").bind(older, "1".repeat(40)).run();
    const before = await currentSeq(env.DB);
    await syncFeed(env, { minimumSeconds: 0 });
    const rows = (await env.DB.prepare("SELECT id, package_name, package_sha256 FROM release ORDER BY id").all()).results.map((row) => ({ ...row }));
    assert.deepEqual(rows, [
        // A name that is no plain file name is not kept; the hash is, in lower case.
        { id: older, package_name: "", package_sha256: hash },
        { id: "20261205-082529-e617419", package_name: "oxide.zip", package_sha256: "0".repeat(64) },
    ]);
    assert.ok((await currentSeq(env.DB)) > before);
    // Nothing is read a second time.
    let reads = 0;
    const feed = env.FEED;
    env.FEED = { get: (key) => ((reads += key.endsWith("/manifest.json") ? 1 : 0), feed.get(key)), list: (options) => feed.list(options) };
    await syncFeed(env, { minimumSeconds: 0 });
    assert.equal(reads, 0);
});

test("each system has its card: the stable release on Windows, and the newest builds of all three", async () => {
    const env = environment();
    await syncFeed(env, { minimumSeconds: 0 });
    const run = (number, commit) => upsertRun(env.DB, { id: `gh-${number}-1`, source: "github", run_number: number, workflow: "Fork CI", branch: "windows-perf", commit_sha: commit, status: "completed", conclusion: "success", created_at: `2026-12-05T0${number}:00:00Z` });
    const job = (id, number, name, os) => upsertJob(env.DB, { id, run_id: `gh-${number}-1`, github_job_id: Number(id.slice(3)), name, os, status: "completed", conclusion: "success", started_at: `2026-12-05T0${number}:05:00Z`, completed_at: `2026-12-05T0${number}:45:00Z` });
    for (const [number, commit] of [[1, "a".repeat(40)], [2, "e".repeat(40)], [3, "b".repeat(40)], [4, "c".repeat(40)]]) {
        await run(number, commit);
        await job(`gh-${number}1`, number, "Windows, third-party libraries", "windows");
        await job(`gh-${number}2`, number, "Windows, build and test", "windows");
        if (number > 2) await job(`gh-${number}3`, number, "macOS, build and test", "macos");
    }
    const { platforms } = await (await get(env, "/api/overview")).json();
    assert.deepEqual(Object.keys(platforms), ["windows", "macos", "linux"]);
    assert.equal(platforms.windows.stable.supported, true);
    assert.deepEqual([platforms.windows.stable.live.id, platforms.windows.stable.live.package_name, platforms.windows.stable.live.size], ["20261205-082529-e617419", "oxide.zip", 89598382]);
    assert.deepEqual(platforms.macos.stable, { supported: false });
    assert.deepEqual(platforms.linux, { os: "linux", stable: { supported: false }, latest: null, history: [], proof: null });
    // The newest three, and the one built from the commit that is live says so.
    assert.deepEqual(platforms.windows.history.map((row) => [row.id, row.run_number, row.live]), [["gh-42", 4, false], ["gh-32", 3, false], ["gh-22", 2, true]]);
    assert.equal(platforms.windows.latest.id, "gh-42");
    assert.deepEqual(platforms.macos.history.map((row) => row.id), ["gh-43", "gh-33"]);
    assert.equal(platforms.macos.latest.proof_checked, 0);

    const macRuns = await (await get(env, "/api/runs?os=macos")).json();
    assert.deepEqual(macRuns.runs.map((row) => row.id), ["gh-4-1", "gh-3-1"]);
    assert.equal((await (await get(env, "/api/runs?os=plan9")).json()).runs.length, 4, "a system the page does not know filters nothing");
});

test("not shipped yet: the commits pushed after the live one, without a GitHub token", async () => {
    const env = environment();
    await syncFeed(env, { minimumSeconds: 0 });
    const insert = (sha, message, position) =>
        env.DB.prepare("INSERT INTO push_commit (sha, branch, message, position) VALUES (?1, 'windows-perf', ?2, ?3)").bind(sha, message, position).run();
    await insert("e".repeat(40), "the live one", 1);
    await insert("f".repeat(40), "after it", 2);
    await insert("9".repeat(40), "and another", 3);
    const body = await (await get(env, "/api/overview")).json();
    assert.equal(body.stable.notShipped.source, "pushes");
    assert.equal(body.stable.notShipped.aheadBy, 2);
    assert.deepEqual(body.stable.notShipped.commits.map((commit) => commit.message), ["and another", "after it"]);
});

test("the change counter moves with every write, and the page sees it", async () => {
    const env = environment();
    const first = await (await get(env, "/api/changes?since=0")).json();
    await upsertRun(env.DB, { id: "gh-1-1", source: "github", status: "in_progress", created_at: "2026-12-05T09:00:00Z", branch: "windows-perf" });
    const second = await (await get(env, `/api/changes?since=${first.seq}`)).json();
    assert.equal(second.changed, true);
    assert.equal(second.inFlight, 1);
    assert.equal(second.seq, await currentSeq(env.DB));
    const third = await (await get(env, `/api/changes?since=${second.seq}`)).json();
    assert.equal(third.changed, false);
});

test("runs can be filtered, and a run's detail has its jobs", async () => {
    const env = environment();
    await upsertRun(env.DB, { id: "gh-1-1", source: "github", status: "completed", conclusion: "failure", created_at: "2026-12-05T09:00:00Z", branch: "windows-perf", title: "CI one" });
    await upsertRun(env.DB, { id: "ship-a1b2c3", source: "ship", status: "completed", conclusion: "success", created_at: "2026-12-05T09:10:00Z", title: "A ship" });
    await upsertJob(env.DB, { id: "gh-11", run_id: "gh-1-1", name: "Linux, build and test", os: "linux", status: "completed", conclusion: "failure" });
    await env.DB.prepare("UPDATE job SET tests_json = ?1 WHERE id = 'gh-11'").bind(JSON.stringify({ ctest: { failed: 2 }, web: { failed: 1, timedOut: 0, crashed: 0 } })).run();
    const all = await (await get(env, "/api/runs")).json();
    assert.deepEqual(all.runs.map((run) => run.id), ["ship-a1b2c3", "gh-1-1"]);
    const failed = await (await get(env, "/api/runs?status=failure&os=linux")).json();
    assert.deepEqual(failed.runs.map((run) => run.id), ["gh-1-1"]);
    assert.deepEqual(failed.runs[0].jobs, { total: 1, done: 1, failed: 1, testsFailed: 1 });
    const detail = await (await get(env, "/api/run/gh-1-1")).json();
    assert.equal(detail.jobs[0].name, "Linux, build and test");
    assert.equal((await get(env, "/api/run/nothing")).status, 404);
});

test("runs that stopped reporting are marked lost", async () => {
    const db = makeDb();
    const now = Date.parse("2026-12-05T12:00:00Z");
    await upsertRun(db, { id: "ship-old123", source: "ship", status: "in_progress", created_at: "2026-12-05T11:00:00Z", heartbeat_at: "2026-12-05T11:30:00Z" });
    await upsertRun(db, { id: "ship-new123", source: "ship", status: "in_progress", created_at: "2026-12-05T11:55:00Z", heartbeat_at: "2026-12-05T11:59:00Z" });
    assert.equal(await sweepLost(db, now), 1);
    assert.equal((await db.prepare("SELECT status FROM run WHERE id = 'ship-old123'").first()).status, "lost");
    assert.equal((await db.prepare("SELECT status FROM run WHERE id = 'ship-new123'").first()).status, "in_progress");
});

test("a run that GitHub never started is marked lost once a newer one has started", async () => {
    const db = makeDb();
    const now = Date.parse("2026-12-07T23:15:00Z");
    const run = (id, status, created_at, more = {}) => upsertRun(db, { id, source: "github", workflow: "Fork CI", branch: "windows-perf", status, created_at, ...more });
    // Fork CI's run 47: queued for hours without a job, while run 48 after it is going.
    await run("gh-47-1", "queued", "2026-12-07T19:22:31Z");
    await run("gh-48-1", "in_progress", "2026-12-07T23:09:32Z");
    // Not lost: a run that waits behind the one going, one on another branch, one that has a job, one just made.
    await run("gh-49-1", "queued", "2026-12-07T23:12:00Z");
    await run("gh-30-1", "queued", "2026-12-07T19:00:00Z", { branch: "another" });
    await run("gh-31-1", "queued", "2026-12-07T19:05:00Z");
    await upsertJob(db, { id: "gh-311", run_id: "gh-31-1", name: "Linux, third-party libraries", os: "linux", status: "queued" });
    await run("gh-50-1", "queued", "2026-12-07T23:00:00Z", { workflow: "Another workflow" });
    await run("gh-51-1", "in_progress", "2026-12-07T23:10:00Z", { workflow: "Another workflow" });

    assert.equal(await sweepLost(db, now), 1);
    const states = await db.prepare("SELECT id, status FROM run ORDER BY id").all();
    assert.deepEqual(
        states.results.map((row) => `${row.id} ${row.status}`),
        ["gh-30-1 queued", "gh-31-1 queued", "gh-47-1 lost", "gh-48-1 in_progress", "gh-49-1 queued", "gh-50-1 queued", "gh-51-1 in_progress"],
    );
    // GitHub goes on calling the run queued, and that does not bring it back.
    await run("gh-47-1", "queued", "2026-12-07T19:22:31Z");
    assert.equal((await db.prepare("SELECT status FROM run WHERE id = 'gh-47-1'").first()).status, "lost");
    assert.equal(await sweepLost(db, now), 0);
});

test("the page and its API stay closed without Access, and every answer carries the security headers", async () => {
    const env = { DB: makeDb(), ACCESS_TEAM_DOMAIN: "oxide-tests.cloudflareaccess.com", ACCESS_AUD: "aud" };
    const api = await get(env, "/api/overview", "https://oxide-ops.example.workers.dev");
    assert.equal(api.status, 403);
    assert.match(api.headers.get("Content-Security-Policy"), /default-src 'self'/);
    const pageResponse = await get(env, "/", "https://oxide-ops.example.workers.dev");
    assert.equal(pageResponse.status, 403);
    const hook = await worker.fetch(new Request("https://oxide-ops.example.workers.dev/hooks/github"), env, {});
    assert.equal(hook.status, 405);
    const ingest = await worker.fetch(new Request("https://oxide-ops.example.workers.dev/ingest/checkin", { method: "POST", body: "{}" }), env, {});
    assert.equal(ingest.status, 401);
});
