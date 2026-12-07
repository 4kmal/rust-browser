import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { upsertRun } from "../src/store.js";
import { ensureGraph, parseWorkflowJobs, scalar } from "../src/workflow.js";
import { makeDb } from "./d1.mjs";

const forkCi = readFileSync(new URL("../../../.github/workflows/fork-ci.yml", import.meta.url), "utf8");

test("Fork CI's own workflow: seven jobs, and each build waits for its libraries", () => {
    assert.deepEqual(parseWorkflowJobs(forkCi), [
        { key: "stable-app", name: "Oxide's launcher and cloud feed", needs: [] },
        { key: "windows-deps", name: "Windows, third-party libraries", needs: [] },
        { key: "windows-build", name: "Windows, build and test", needs: ["windows-deps"] },
        { key: "linux-deps", name: "Linux, third-party libraries", needs: [] },
        { key: "linux-build", name: "Linux, build and test", needs: ["linux-deps"] },
        { key: "macos-deps", name: "macOS, third-party libraries", needs: [] },
        { key: "macos-build", name: "macOS, build and test", needs: ["macos-deps"] },
    ]);
});

test("needs in every form, quotes, comments, and keys deeper in a job are passed over", () => {
    const yaml = [
        "name: Sample",
        "on: push",
        "jobs:  # the jobs",
        "",
        "  a:",
        "    name: 'It''s A'   # a comment",
        "    runs-on: ubuntu-latest",
        "    steps:",
        "      - name: not a job",
        "        run: |",
        "          b:",
        "          needs: [x]",
        "  b:",
        '    name: "B \\"quoted\\""',
        "    needs: a",
        "  c:",
        "    needs: [a, 'b']",
        "  d:",
        "    name: ${{ matrix.os }} build",
        "    needs:",
        "    - b",
        "    - c   # and c",
        "  e:",
        "    needs:",
        "      - d",
        "      - nowhere",
        "      - e",
        "    strategy:",
        "      matrix:",
        "        needs: [a]",
        "other:",
        "  f:",
        "    needs: a",
    ].join("\r\n");
    assert.deepEqual(parseWorkflowJobs(yaml), [
        { key: "a", name: "It's A", needs: [] },
        { key: "b", name: 'B "quoted"', needs: ["a"] },
        { key: "c", name: "c", needs: ["a", "b"] },
        { key: "d", name: "${{ matrix.os }} build", needs: ["b", "c"] },
        // A need that names no job, or the job itself, is dropped.
        { key: "e", name: "e", needs: ["d"] },
    ]);
});

test("a file without jobs, or not text, has no graph", () => {
    assert.deepEqual(parseWorkflowJobs("name: x\non: push\n"), []);
    assert.deepEqual(parseWorkflowJobs(null), []);
    assert.deepEqual(parseWorkflowJobs("jobs:\n"), []);
});

test("scalars", () => {
    assert.equal(scalar(" plain text # comment"), "plain text");
    assert.equal(scalar("a#b"), "a#b");
    assert.equal(scalar("'it''s'"), "it's");
    assert.equal(scalar('"tab\\tand \\"quote\\""'), 'tab\tand "quote"');
});

const SHA = "22ff2ba405741d31a2558771e3a8bbb6c5b90e5a";

async function environment(extra = {}) {
    const db = makeDb();
    await upsertRun(db, { id: "gh-1-1", source: "github", github_run_id: 1, attempt: 1, workflow: "Fork CI", workflow_path: ".github/workflows/fork-ci.yml", commit_sha: SHA, status: "in_progress", created_at: "2026-12-05T08:35:07Z" });
    return { DB: db, GITHUB_REPOSITORY: "4kmal/rust-browser", ...extra };
}

function stubFetch(answer) {
    const calls = [];
    const original = globalThis.fetch;
    globalThis.fetch = async (url, init = {}) => {
        calls.push({ url: String(url), headers: init.headers || {} });
        return answer(String(url));
    };
    return { calls, restore: () => (globalThis.fetch = original) };
}

test("a run's graph is read once from its workflow file at its commit, without a token from the public repository", async () => {
    const env = await environment();
    const stub = stubFetch(() => new Response(forkCi));
    try {
        const graph = await ensureGraph(env, "gh-1-1");
        assert.equal(graph.length, 7);
        assert.deepEqual(stub.calls.map((call) => call.url), [`https://raw.githubusercontent.com/4kmal/rust-browser/${SHA}/.github/workflows/fork-ci.yml`]);
        const stored = await env.DB.prepare("SELECT graph_json FROM run WHERE id = 'gh-1-1'").first();
        assert.equal(JSON.parse(stored.graph_json)[2].key, "windows-build");
        await ensureGraph(env, "gh-1-1");
        assert.equal(stub.calls.length, 1, "not read again");
    } finally {
        stub.restore();
    }
});

test("with the token, the graph comes through the contents API", async () => {
    const env = await environment({ GITHUB_TOKEN: "github-token-for-tests-only-0123456789" });
    const stub = stubFetch(() => new Response(forkCi));
    try {
        await ensureGraph(env, "gh-1-1");
        assert.equal(stub.calls[0].url, `https://api.github.com/repos/4kmal/rust-browser/contents/.github/workflows/fork-ci.yml?ref=${SHA}`);
        assert.equal(stub.calls[0].headers.Accept, "application/vnd.github.raw+json");
    } finally {
        stub.restore();
    }
});

test("a missing file stores an empty graph; a failed request is tried again only after ten minutes", async () => {
    const missing = await environment();
    let stub = stubFetch(() => new Response("not found", { status: 404 }));
    try {
        assert.deepEqual(await ensureGraph(missing, "gh-1-1"), []);
        assert.equal((await missing.DB.prepare("SELECT graph_json FROM run WHERE id = 'gh-1-1'").first()).graph_json, "[]");
    } finally {
        stub.restore();
    }

    const failing = await environment();
    stub = stubFetch(() => {
        throw new Error("network down");
    });
    try {
        assert.equal(await ensureGraph(failing, "gh-1-1"), null);
        assert.equal(await ensureGraph(failing, "gh-1-1"), null);
        assert.equal(stub.calls.length, 1, "the second try waits");
        assert.equal((await failing.DB.prepare("SELECT graph_json FROM run WHERE id = 'gh-1-1'").first()).graph_json, null);
    } finally {
        stub.restore();
    }
});

test("only a workflow path and a full commit are ever fetched", async () => {
    const env = await environment();
    await upsertRun(env.DB, { id: "gh-2-1", source: "github", workflow: "Something else", workflow_path: "../../etc/passwd", commit_sha: SHA, status: "queued", created_at: "2026-12-05T08:35:07Z" });
    await upsertRun(env.DB, { id: "gh-3-1", source: "github", workflow: "Fork CI", commit_sha: "22ff2ba", status: "queued", created_at: "2026-12-05T08:35:07Z" });
    const stub = stubFetch(() => new Response(forkCi));
    try {
        assert.equal(await ensureGraph(env, "gh-2-1"), null);
        assert.equal(await ensureGraph(env, "gh-3-1"), null);
        assert.equal(stub.calls.length, 0);
    } finally {
        stub.restore();
    }
});
