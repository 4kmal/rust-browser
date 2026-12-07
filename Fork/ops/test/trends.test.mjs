import assert from "node:assert/strict";
import { test } from "node:test";
import { median, trendsFrom, usualFrom, waitOf } from "../src/api.js";
import { logEvent, trimEvents, upsertJob, upsertRun } from "../src/store.js";
import worker from "../src/worker.js";
import { makeDb } from "./d1.mjs";

const MINUTE = 60000;
const BASE = Date.parse("2026-12-05T00:00:00Z");
const at = (minutes) => new Date(BASE + minutes * MINUTE).toISOString().replace(/\.\d{3}Z$/, "Z");
const step = (name, from, to, conclusion = "success") => ({ name, status: "completed", conclusion, started_at: at(from), completed_at: at(to) });

test("median, and the usual time of a job and of each of its steps", () => {
    assert.equal(median([]), null);
    assert.equal(median([5, 1, 3]), 3);
    assert.equal(median([4, 1, 3, 10]), 4);
    const rows = [0, 1, 2, 3, 4, 5].map((index) => ({
        name: "Linux, build and test",
        started_at: at(index * 100),
        completed_at: at(index * 100 + 30 + index),
        steps_json: JSON.stringify([step("Build", index * 100, index * 100 + 10), step("Tests", index * 100 + 10, index * 100 + 30 + index)]),
    }));
    const usual = usualFrom(rows, 5);
    // The five newest rows (the first five), 30 to 34 minutes.
    assert.deepEqual(usual["Linux, build and test"], { seconds: 32 * 60, runs: 5, steps: { Build: 600, Tests: 22 * 60 } });
});

test("a run's wait before its first job, and the run it waited for", () => {
    const run = { id: "b", created_at: at(0) };
    const jobs = [{ created_at: at(26), started_at: at(26) }, { created_at: at(27) }];
    const before = { id: "a", run_number: 6, title: "earlier", completed_at: at(25) };
    assert.deepEqual(waitOf(run, jobs, [before, { id: "c", completed_at: at(40) }]), { seconds: 26 * 60, forRun: { id: "a", run_number: 6, title: "earlier" } });
    assert.equal(waitOf(run, [{ created_at: at(0.5) }], []), null, "under a minute is no wait");
    assert.equal(waitOf(run, [], []), null);
});

function runRow(number, start, conclusion, extra = {}) {
    return { id: `gh-${number}-1`, run_number: number, title: `run ${number}`, commit_sha: "a".repeat(40), status: "completed", conclusion, created_at: at(start), completed_at: at(start + 120), ...extra };
}

function jobsOf(number, start, { linuxTests = null, windowsTests = null, windowsConclusion = "success" } = {}) {
    const id = `gh-${number}-1`;
    return [
        { run_id: id, name: "Windows, third-party libraries", os: "windows", status: "completed", conclusion: "success", created_at: at(start + 2), started_at: at(start + 2), completed_at: at(start + 7), steps: [] },
        {
            run_id: id, name: "Windows, build and test", os: "windows", status: "completed", conclusion: windowsConclusion, created_at: at(start + 7), started_at: at(start + 7), completed_at: at(start + 100),
            steps: [step("Set up job", start + 7, start + 10), step("Build", start + 10, start + 70), step("Tests", start + 70, start + 95), step("Save", start + 95, start + 100)],
            tests: windowsTests, tests_checked: windowsTests ? 1 : 0,
        },
        { run_id: id, name: "Linux, build and test", os: "linux", status: "completed", conclusion: "success", created_at: at(start + 4), started_at: at(start + 4), completed_at: at(start + 40), steps: [step("Build", start + 5, start + 15), step("Tests", start + 15, start + 39)], tests: linuxTests, tests_checked: linuxTests ? 1 : 0 },
    ];
}

const passing = { ctest: { total: 105, failed: 0, failedNames: [] }, web: { passed: 20894, failed: 0, timedOut: 0, crashed: 0, failedNames: [] }, cache: { hitRate: 82.1, hits: 2692, misses: 587 } };
const flaky = { ctest: { total: 50, failed: 0, failedNames: [] }, web: { passed: 20867, failed: 0, timedOut: 1, crashed: 0, failedNames: [{ name: "Text/input/render-blocking/timeout.html", reason: "Timeout" }] }, cache: { hitRate: 30, hits: 300, misses: 700 } };

test("trends: phases per platform, the headline figures, and tests that failed in more than one run", () => {
    // Newest first, as D1 gives them.
    const runs = [runRow(4, 600, "success"), runRow(3, 400, "cancelled"), runRow(2, 200, "success"), runRow(1, 0, "failure")];
    const jobs = [
        ...jobsOf(4, 600, { linuxTests: passing, windowsTests: flaky }),
        ...jobsOf(2, 200, { linuxTests: passing, windowsTests: flaky }),
        ...jobsOf(1, 0, { windowsConclusion: "failure" }),
    ];
    const ships = [
        { id: "s1", status: "completed", conclusion: "success", created_at: at(500), completed_at: at(503) },
        { id: "s2", status: "completed", conclusion: "failure", created_at: at(-20000), completed_at: at(-19990) },
    ];
    const trends = trendsFrom(runs, jobs, ships, BASE + 700 * MINUTE);

    assert.deepEqual(trends.runs.map((row) => row.run_number), [1, 2, 3, 4], "oldest first, for the charts");
    const four = trends.runs[3];
    assert.deepEqual(four.platforms.windows.phases, { libraries: 300, build: 3600, tests: 1500, other: 480 });
    assert.deepEqual(four.platforms.linux.phases, { libraries: null, build: 600, tests: 1440, other: 120 });
    assert.equal(four.platforms.windows.testsFailed, true);
    assert.equal(four.passed, false, "a run whose tests failed did not pass, though its jobs did");
    assert.equal(four.platforms.linux.cache.hitRate, 82.1);
    assert.equal(four.wait, 2 * 60);

    assert.deepEqual(trends.kpis.passed, {
        passed: 0, judged: 3, cancelled: 1,
        strip: [{ id: "gh-1-1", run_number: 1, passed: false }, { id: "gh-2-1", run_number: 2, passed: false }, { id: "gh-4-1", run_number: 4, passed: false }],
    });
    assert.equal(trends.kpis.ships.count, 1);
    assert.equal(trends.kpis.ships.seconds, 180);
    assert.deepEqual(trends.recurring, [{ os: "windows", kind: "page", name: "Text/input/render-blocking/timeout.html", runs: [4, 2], of: 2 }]);
});

test("trends: macOS is a system like the others", () => {
    const failing = { ctest: { total: 104, failed: 1, failedNames: [{ name: "TestLibWebView", reason: "Failed" }] }, cache: { hitRate: 12, hits: 120, misses: 880 } };
    const macos = (number, start) => [
        { run_id: `gh-${number}-1`, name: "macOS, third-party libraries", os: "macos", status: "completed", conclusion: "success", created_at: at(start + 2), started_at: at(start + 2), completed_at: at(start + 52), steps: [] },
        { run_id: `gh-${number}-1`, name: "macOS, build and test", os: "macos", status: "completed", conclusion: "success", created_at: at(start + 52), started_at: at(start + 52), completed_at: at(start + 112), steps: [step("Build", start + 53, start + 93), step("Tests", start + 93, start + 110)], tests: failing, tests_checked: 1 },
    ];
    const trends = trendsFrom([runRow(2, 200, "success"), runRow(1, 0, "success")], [...macos(2, 200), ...macos(1, 0), ...jobsOf(1, 0, { linuxTests: passing })], [], BASE + 700 * MINUTE);
    assert.deepEqual(trends.testedRuns, { windows: 0, macos: 2, linux: 1 });
    assert.deepEqual(Object.keys(trends.runs[0].platforms), ["windows", "macos", "linux"]);
    assert.deepEqual(Object.keys(trends.runs[1].platforms), ["macos"]);
    assert.deepEqual(trends.runs[1].platforms.macos.phases, { libraries: 3000, build: 2400, tests: 1020, other: 180 });
    assert.deepEqual(trends.runs[1].platforms.macos.tests, { groupsFailed: 1, groupsTotal: 104, pagesFailed: null, pagesPassed: null });
    assert.deepEqual(trends.recurring, [{ os: "macos", kind: "group", name: "TestLibWebView", runs: [2, 1], of: 2 }]);
});

async function environment() {
    return { DB: makeDb(), DEV_ALLOW_LOCAL: "1", GITHUB_REPOSITORY: "4kmal/rust-browser" };
}

async function get(env, path) {
    const response = await worker.fetch(new Request(`http://127.0.0.1:8787${path}`), env, { waitUntil() {} });
    return { status: response.status, body: await response.json() };
}

test("/api/trends and /api/events answer from D1", async () => {
    const env = await environment();
    await upsertRun(env.DB, { id: "gh-7-1", source: "github", run_number: 7, workflow: "Fork CI", branch: "windows-perf", status: "completed", conclusion: "success", created_at: at(0), completed_at: at(110), graph_json: null });
    await upsertJob(env.DB, { id: "gh-70", run_id: "gh-7-1", name: "Linux, build and test", os: "linux", status: "completed", conclusion: "success", created_at: at(1), started_at: at(1), completed_at: at(30), steps_json: JSON.stringify([step("Build", 2, 10), step("Tests", 10, 29)]) });
    await upsertRun(env.DB, { id: "gh-8-1", source: "github", workflow: "Ladybird's own", status: "completed", conclusion: "success", created_at: at(5) });
    await logEvent(env.DB, { source: "github", kind: "push", summary: "1 commit to windows-perf" }, BASE);
    await logEvent(env.DB, { source: "pc", kind: "checkin", summary: "this-pc · idle" }, BASE + MINUTE);

    const trends = await get(env, "/api/trends?limit=5");
    assert.equal(trends.status, 200);
    assert.deepEqual(trends.body.runs.map((row) => row.run_number), [7], "only Fork CI's runs");
    assert.deepEqual(trends.body.runs[0].platforms.linux.phases, { libraries: null, build: 480, tests: 1140, other: 120 });
    assert.equal(trends.body.githubToken, false);

    const events = await get(env, "/api/events?limit=10");
    assert.deepEqual(events.body.events.map((event) => event.summary), ["this-pc · idle", "1 commit to windows-perf"], "newest first");
    const older = await get(env, `/api/events?before=${events.body.events[0].id}`);
    assert.deepEqual(older.body.events.map((event) => event.summary), ["1 commit to windows-perf"]);
});

test("the Activity feed keeps seven days and at most 1,000 lines", async () => {
    const db = makeDb();
    const now = BASE + 30 * 24 * 60 * MINUTE;
    await logEvent(db, { source: "github", kind: "push", summary: "old" }, now - 8 * 24 * 60 * MINUTE);
    for (let index = 0; index < 1005; index++) await logEvent(db, { source: "github", kind: "push", summary: `line ${index}` }, now - 1000 + index);
    await trimEvents(db, now);
    const rows = await db.prepare("SELECT summary FROM event_log ORDER BY id").all();
    assert.equal(rows.results.length, 1000);
    assert.equal(rows.results[0].summary, "line 5");
    assert.ok(!rows.results.some((row) => row.summary === "old"));
});

test("the overview has the pipeline: the run going, its graph and jobs, what it waited for and what waits for it", async () => {
    const env = await environment();
    const graph = JSON.stringify([{ key: "deps", name: "Linux, third-party libraries", needs: [] }, { key: "build", name: "Linux, build and test", needs: ["deps"] }]);
    await upsertRun(env.DB, { id: "gh-8-1", source: "github", run_number: 8, workflow: "Fork CI", branch: "windows-perf", status: "completed", conclusion: "success", created_at: at(0), completed_at: at(40) });
    await upsertRun(env.DB, { id: "gh-9-1", source: "github", run_number: 9, workflow: "Fork CI", branch: "windows-perf", status: "in_progress", created_at: at(10) });
    await env.DB.prepare("UPDATE run SET graph_json = ?1 WHERE id = 'gh-9-1'").bind(graph).run();
    await upsertJob(env.DB, { id: "gh-90", run_id: "gh-9-1", name: "Linux, third-party libraries", os: "linux", status: "in_progress", created_at: at(41), started_at: at(41) });
    await upsertRun(env.DB, { id: "gh-10-1", source: "github", run_number: 10, workflow: "Fork CI", branch: "windows-perf", status: "queued", created_at: at(50) });

    const { body } = await get(env, "/api/overview");
    assert.equal(body.pipeline.run.id, "gh-9-1", "the run going, not the newest, which waits");
    assert.equal(body.pipeline.run.graph.length, 2);
    assert.deepEqual(body.pipeline.run.jobs.map((job) => job.id), ["gh-90"]);
    assert.deepEqual(body.pipeline.waited, { seconds: 31 * 60, forRun: { id: "gh-8-1", run_number: 8, title: null } });
    assert.deepEqual(body.pipeline.waiting.map((run) => run.run_number), [10]);
    assert.equal(body.dev.current.id, "gh-10-1");
});
