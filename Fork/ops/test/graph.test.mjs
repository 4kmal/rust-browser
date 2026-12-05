import assert from "node:assert/strict";
import { test } from "node:test";
import { estimate, layoutGraph } from "../public/graph.js";
import { lanesOf } from "../public/timeline.js";

const GRAPH = [
    { key: "stable-app", name: "Oxide's launcher and cloud feed", needs: [] },
    { key: "windows-deps", name: "Windows, third-party libraries", needs: [] },
    { key: "windows-build", name: "Windows, build and test", needs: ["windows-deps"] },
    { key: "linux-deps", name: "Linux, third-party libraries", needs: [] },
    { key: "linux-build", name: "Linux, build and test", needs: ["linux-deps"] },
];
const MINUTE = 60000;
const NOW = Date.parse("2026-12-05T11:00:00Z");
const at = (minutesAgo) => new Date(NOW - minutesAgo * MINUTE).toISOString();

const job = (id, name, status, startedMinutesAgo, completedMinutesAgo = null) => ({
    id,
    name,
    status,
    conclusion: status === "completed" ? "success" : null,
    created_at: startedMinutesAgo === null ? null : at(startedMinutesAgo),
    started_at: startedMinutesAgo === null ? null : at(startedMinutesAgo),
    completed_at: completedMinutesAgo === null ? null : at(completedMinutesAgo),
});

// Run 9 at 11:00: Linux's libraries done and its build going; Windows' libraries going, its build not made yet.
const JOBS = [
    job("j1", "Oxide's launcher and cloud feed", "completed", 40, 38),
    job("j2", "Windows, third-party libraries", "in_progress", 40),
    job("j3", "Linux, third-party libraries", "completed", 40, 37),
    job("j4", "Linux, build and test", "in_progress", 37),
];

test("each job sits beside the job it waits for; jobs without dependents come last", () => {
    const layout = layoutGraph(GRAPH, JOBS);
    assert.equal(layout.columns, 2);
    assert.equal(layout.rows, 3);
    const place = Object.fromEntries(layout.nodes.map((node) => [node.key, [node.col, node.row, node.jobs.map((entry) => entry.id)]]));
    assert.deepEqual(place, {
        "windows-deps": [0, 0, ["j2"]],
        "windows-build": [1, 0, []],
        "linux-deps": [0, 1, ["j3"]],
        "linux-build": [1, 1, ["j4"]],
        "stable-app": [0, 2, ["j1"]],
    });
});

test("without a graph, or for jobs it does not name, every job stands on its own", () => {
    const bare = layoutGraph(null, JOBS);
    assert.equal(bare.columns, 1);
    assert.deepEqual(bare.nodes.map((node) => [node.col, node.row]), [[0, 0], [0, 1], [0, 2], [0, 3]]);

    const extra = layoutGraph(GRAPH, [...JOBS, job("j9", "Something new", "queued", null)]);
    const node = extra.nodes.find((entry) => entry.name === "Something new");
    assert.equal(node.col, 0);
    assert.deepEqual(node.needs, []);
});

test("matrix jobs and names with expressions find their node; a cycle in a broken file still lays out", () => {
    const graph = [
        { key: "build", name: "${{ matrix.os }} build", needs: [] },
        { key: "test", name: "Test", needs: ["build"] },
        { key: "loop-a", name: "A", needs: ["loop-b"] },
        { key: "loop-b", name: "B", needs: ["loop-a"] },
    ];
    const layout = layoutGraph(graph, [job("1", "windows build", "completed", 9, 8), job("2", "Test (linux, 22)", "queued", null), job("3", "Test (windows, 22)", "queued", null)]);
    assert.deepEqual(layout.nodes.find((node) => node.key === "build").jobs.map((entry) => entry.id), ["1"]);
    assert.deepEqual(layout.nodes.find((node) => node.key === "test").jobs.map((entry) => entry.id), ["2", "3"]);
    assert.ok(layout.nodes.every((node) => Number.isInteger(node.col) && Number.isInteger(node.row)));
});

test("the estimate follows the graph with each job's usual time", () => {
    const usual = {
        "Windows, third-party libraries": { seconds: 50 * 60 },
        "Windows, build and test": { seconds: 30 * 60 },
        "Linux, build and test": { seconds: 33 * 60 },
    };
    const layout = layoutGraph(GRAPH, JOBS);
    const guess = estimate(layout, usual, NOW);
    // Windows' libraries end in 10 minutes (40 of 50), then its build takes 30: 40 minutes from now.
    assert.equal(guess.known, true);
    assert.equal(guess.remaining, 40 * 60);
    assert.equal(guess.finishAt, NOW + 40 * MINUTE);

    const unknown = estimate(layout, { "Linux, build and test": { seconds: 60 } }, NOW);
    assert.equal(unknown.known, false);

    // A job past its usual time is expected to end now, not in the past.
    const late = estimate(layoutGraph(GRAPH, [job("j4", "Linux, build and test", "in_progress", 90)]), { "Linux, build and test": { seconds: 60 } }, NOW);
    assert.ok(late.finishAt >= NOW);
});

test("the timeline's lanes follow the graph, and a waiting job's line starts when what it waits for ended", () => {
    const layout = layoutGraph(GRAPH, JOBS);
    const lanes = lanesOf(layout);
    assert.deepEqual(lanes.map((lane) => [lane.name, lane.job?.id ?? null]), [
        ["Windows, third-party libraries", "j2"],
        ["Windows, build and test", null],
        ["Linux, third-party libraries", "j3"],
        ["Linux, build and test", "j4"],
        ["Oxide's launcher and cloud feed", "j1"],
    ]);
    assert.equal(lanes[3].readyAt, at(37));
});
