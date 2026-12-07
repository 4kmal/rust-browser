import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { bytesOf } from "../src/api.js";
import { PROOF_STEP, proofIsUploaded, readProof, reconcile } from "../src/github.js";
import { currentSeq, setJobProof, upsertJob, upsertRun } from "../src/store.js";
import worker from "../src/worker.js";
import { imageInfo, unzip } from "../src/zip.js";
import { makeDb } from "./d1.mjs";
import { jpegOutline, png, zip } from "./pictures.mjs";

const REPOSITORY = "4kmal/rust-browser";
const TOKEN = "a-read-only-token-for-tests-only";
const CAPS = { "proof.png": 1_500_000, "proof.jpg": 1_500_000, "proof.json": 8192 };
const text = (bytes) => new TextDecoder().decode(bytes);
const ago = (minutes) => new Date(Date.now() - minutes * 60000).toISOString().replace(/\.\d{3}Z$/, "Z");

// ---- the zip reader ----

test("the zip reader reads stored and deflated files, also ones written as a stream", async () => {
    const picture = png(64, 40);
    const archive = zip([
        { name: "proof.png", data: picture, method: 0, stream: true },
        { name: "proof.json", data: '{"mode":"window"}', stream: true },
    ]);
    const files = await unzip(archive, CAPS);
    assert.deepEqual([...files.keys()], ["proof.png", "proof.json"]);
    assert.deepEqual(files.get("proof.png"), picture);
    assert.equal(text(files.get("proof.json")), '{"mode":"window"}');
    // A comment after the end record does not hide it.
    assert.equal((await unzip(zip([{ name: "proof.json", data: "{}" }], { comment: "kept for seven days" }), CAPS)).size, 1);
});

test("the zip reader reads only the names it is asked for", async () => {
    // The other entry is packed in a way the reader does not know, and is never looked at.
    const files = await unzip(zip([{ name: "notes.txt", data: "x", method: 12 }, { name: "proof.json", data: "{}" }]), CAPS);
    assert.deepEqual([...files.keys()], ["proof.json"]);
    assert.equal((await unzip(zip([{ name: "../proof.json", data: "{}" }]), CAPS)).size, 0);
});

test("the zip reader refuses what is not a plain small zip", async () => {
    const good = zip([{ name: "proof.json", data: '{"a":1}' }]);
    assert.equal(await unzip(new Uint8Array(10), CAPS), null, "no end record");
    assert.equal(await unzip(good.subarray(8), CAPS), null, "cut at the front, so nothing is where the directory says");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "{}", flags: 1 }]), CAPS), null, "encrypted");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "{}", method: 12 }]), CAPS), null, "packed another way");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "x".repeat(9000) }]), CAPS), null, "over its cap");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "{}", statedSize: 0xffffffff }]), CAPS), null, "a size that needs zip64");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "x".repeat(500), statedSize: 100 }]), CAPS), null, "unpacks to more than it says");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "x".repeat(500), statedSize: 900 }]), CAPS), null, "unpacks to less than it says");
    assert.equal(await unzip(zip([{ name: "proof.json", data: "{}", statedPacked: 5000 }]), CAPS), null, "runs past the end");
    const many = Array.from({ length: 17 }, (_, index) => ({ name: `file-${index}`, data: "x" }));
    assert.equal(await unzip(zip(many), CAPS), null, "more than 16 entries");
});

test("a picture is told by its bytes", () => {
    assert.deepEqual(imageInfo(png(1280, 800)), { type: "image/png", width: 1280, height: 800 });
    assert.deepEqual(imageInfo(jpegOutline(1440, 900)), { type: "image/jpeg", width: 1440, height: 900 });
    const whole = png(32, 32);
    assert.equal(imageInfo(whole.subarray(0, whole.length - 5)), null, "cut short");
    assert.equal(imageInfo(png(4097, 1)), null, "too wide");
    assert.equal(imageInfo(jpegOutline(0, 10)), null, "no width");
    assert.equal(imageInfo(new TextEncoder().encode("<svg xmlns='http://www.w3.org/2000/svg'><script>1</script></svg>".padEnd(80))), null, "not a PNG or JPEG");
    assert.equal(imageInfo(new Uint8Array(0)), null);
});

test("what D1 hands back for a picture becomes bytes", () => {
    assert.deepEqual(bytesOf([137, 80, 78]), new Uint8Array([137, 80, 78]));
    assert.deepEqual(bytesOf(new Uint8Array([1, 2]).buffer), new Uint8Array([1, 2]));
    assert.equal(bytesOf("text"), null);
    assert.equal(bytesOf(null), null);
});

// ---- fetching a job's picture ----

const RUN = { id: "gh-47833640866-1", source: "github", github_run_id: 47833640866, attempt: 1, run_number: 45, workflow: "Fork CI", branch: "windows-perf", commit_sha: "9".repeat(40), status: "in_progress" };

async function environment({ os = "linux", jobId = "gh-700", started = 30, status = "completed", conclusion = "success", steps = [] } = {}) {
    const env = { DB: makeDb(), GITHUB_TOKEN: TOKEN, GITHUB_REPOSITORY: REPOSITORY, DEV_ALLOW_LOCAL: "1" };
    await upsertRun(env.DB, { ...RUN, created_at: ago(started + 5) });
    await env.DB.prepare("UPDATE run SET graph_json = '[]' WHERE id = ?1").bind(RUN.id).run();
    await addJob(env, { os, jobId, started, status, conclusion, steps });
    return env;
}

async function addJob(env, { os = "linux", jobId, started, status = "completed", conclusion = "success", steps = [] }) {
    const names = { linux: "Linux", macos: "macOS", windows: "Windows" };
    await upsertJob(env.DB, { id: jobId, run_id: RUN.id, github_job_id: Number(jobId.slice(3)), name: `${names[os]}, build and test`, os, status, conclusion: status === "completed" ? conclusion : null, started_at: ago(started), completed_at: status === "completed" ? ago(started - 20) : null, steps_json: JSON.stringify(steps) });
    await env.DB.prepare("UPDATE job SET tests_checked = 1 WHERE id = ?1").bind(jobId).run();
}

const jobRow = (env, jobId) =>
    env.DB.prepare("SELECT job.id, job.os, job.run_id, job.status, job.started_at, job.steps_json, run.github_run_id, run.run_number, run.commit_sha FROM job JOIN run ON run.id = job.run_id WHERE job.id = ?1").bind(jobId).first();
// NB: Rows from Node's SQLite have no prototype, which a strict comparison with a plain object minds.
const plain = (row) => (row ? { ...row } : row);
const jobState = async (env, jobId) => plain(await env.DB.prepare("SELECT proof_checked, proof_tries FROM job WHERE id = ?1").bind(jobId).first());
const lastEvent = async (env) => plain(await env.DB.prepare("SELECT kind, summary, run_id FROM event_log ORDER BY id DESC LIMIT 1").first()) || {};
const proofIds = async (env, order = "job_started_at DESC") => (await env.DB.prepare(`SELECT job_id FROM proof ORDER BY ${order}`).all()).results.map((row) => row.job_id);

// Answers requests the way GitHub does; `routes` are tried in order, each (url, init) => Response or undefined.
async function withGitHub(routes, work) {
    const real = globalThis.fetch;
    const calls = [];
    globalThis.fetch = async (input, init = {}) => {
        const url = String(input);
        const headers = new Headers(init.headers || {});
        calls.push({ url, authorization: headers.get("Authorization"), redirect: init.redirect });
        for (const route of routes) {
            const response = await route(url, init);
            if (response) return response;
        }
        return new Response("{}", { status: 404 });
    };
    try {
        await work(calls);
    } finally {
        globalThis.fetch = real;
    }
    return calls;
}

const STORAGE = "https://artifacts.storage.example/a/b/proof-linux.zip?sig=abc";
const github = ({ os = "linux", artifacts, archive, location = STORAGE, listStatus = 200 } = {}) => [
    (url) => (url.includes("/actions/runs?per_page=") ? new Response(null, { status: 304 }) : undefined),
    (url) =>
        url.includes(`/actions/runs/47833640866/artifacts?name=proof-${os}`)
            ? new Response(JSON.stringify({ artifacts: artifacts ?? [{ id: 9001, name: `proof-${os}`, size_in_bytes: archive?.length ?? 0, expired: false, created_at: ago(10) }] }), { status: listStatus })
            : undefined,
    (url) => (url.endsWith("/actions/artifacts/9001/zip") ? new Response(null, { status: 302, headers: { Location: location } }) : undefined),
    (url) => (url === STORAGE && archive ? new Response(archive) : undefined),
];

const PICTURE = png(320, 200, (x) => (x < 160 ? [255, 138, 61] : [31, 184, 166]));
const ARCHIVE = zip([
    { name: "proof.png", data: PICTURE, method: 0, stream: true },
    { name: "proof.json", data: JSON.stringify({ os: "windows", runner: "ubuntu-24.04, Ladybird's CI image", arch: "x86_64", commit: "f".repeat(40), runNumber: 999, takenAt: "2026-12-07T13:50:11Z", mode: "window", file: "proof.png", title: "Oxide", system: "Linux 6.8" }), stream: true },
]);

async function get(env, path, headers = {}) {
    const pending = [];
    const response = await worker.fetch(new Request(`http://127.0.0.1:8787${path}`, { headers }), env, { waitUntil: (promise) => pending.push(promise) });
    await Promise.all(pending);
    return response;
}

test("a job's picture is fetched, checked and stored, and the token goes to GitHub's API only", async () => {
    const env = await environment();
    const before = await currentSeq(env.DB);
    const calls = await withGitHub(github({ archive: ARCHIVE }), async () => readProof(env, await jobRow(env, "gh-700")));

    assert.deepEqual(calls.map((call) => new URL(call.url).hostname), ["api.github.com", "api.github.com", "artifacts.storage.example"]);
    assert.deepEqual(calls.map((call) => call.authorization), [`Bearer ${TOKEN}`, `Bearer ${TOKEN}`, null]);
    assert.equal(calls[1].redirect, "manual");

    const stored = await env.DB.prepare("SELECT * FROM proof WHERE job_id = 'gh-700'").first();
    assert.deepEqual(bytesOf(stored.image), PICTURE);
    assert.deepEqual(
        [stored.os, stored.run_id, stored.run_number, stored.commit_sha, stored.mode, stored.content_type, stored.width, stored.height, stored.bytes, stored.taken_at],
        // The system, run and commit are the job's own, whatever the job's file says of them.
        ["linux", RUN.id, 45, "9".repeat(40), "window", "image/png", 320, 200, PICTURE.length, "2026-12-07T13:50:11Z"],
    );
    assert.deepEqual(JSON.parse(stored.meta_json), { runner: "ubuntu-24.04, Ladybird's CI image", arch: "x86_64", title: "Oxide", system: "Linux 6.8" });
    assert.deepEqual(await jobState(env, "gh-700"), { proof_checked: 1, proof_tries: 1 });
    assert.ok((await currentSeq(env.DB)) > before, "the page is told that something changed");
    assert.deepEqual(await lastEvent(env), { kind: "picture", summary: `Oxide on Linux in run #45: its window on the runner's screen, ${Math.round(PICTURE.length / 1024)} KB`, run_id: RUN.id });

    // The page gets its facts in the overview, and the picture from its own address.
    const overview = await (await get(env, "/api/overview")).json();
    assert.deepEqual(Object.keys(overview.platforms), ["windows", "macos", "linux"]);
    const proof = overview.platforms.linux.proof;
    assert.deepEqual([proof.job_id, proof.run_number, proof.mode, proof.width, proof.url, proof.meta.arch], ["gh-700", 45, "window", 320, "/api/proof/gh-700", "x86_64"]);
    assert.equal(proof.image, undefined);
    assert.equal(overview.platforms.macos.proof, null);
    assert.equal(overview.platforms.linux.latest.proof_checked, 1);

    const image = await get(env, "/api/proof/gh-700");
    assert.equal(image.status, 200);
    assert.equal(image.headers.get("Content-Type"), "image/png");
    assert.equal(image.headers.get("Cache-Control"), "private, max-age=31536000, immutable");
    assert.equal(image.headers.get("Cross-Origin-Resource-Policy"), "same-origin");
    assert.equal(image.headers.get("X-Content-Type-Options"), "nosniff");
    assert.deepEqual(new Uint8Array(await image.arrayBuffer()), PICTURE);
    const again = await get(env, "/api/proof/gh-700", { "If-None-Match": image.headers.get("ETag") });
    assert.equal(again.status, 304);
    for (const path of ["/api/proof/gh-701", "/api/proof/ship-done", "/api/proof/gh-700%2F..", "/api/proof/%E0%A4%A", "/api/proof/"]) {
        assert.equal((await get(env, path)).status, 404, path);
    }
});

test("a job without a picture is settled, and says why", async () => {
    const cases = [
        [github({ artifacts: [] }), "its job uploaded none"],
        [github({ listStatus: 404 }), "GitHub has no artifacts of its run"],
        // A run that was started again keeps the artifacts of its earlier tries.
        [github({ artifacts: [{ id: 9001, name: "proof-linux", size_in_bytes: 500, expired: false, created_at: ago(300) }], archive: ARCHIVE }), "its job uploaded none"],
        [github({ artifacts: [{ id: 9001, name: "proof-linux", size_in_bytes: 500, expired: true, created_at: ago(10) }], archive: ARCHIVE }), "its job uploaded none"],
        [github({ artifacts: [{ id: 9001, name: "proof-linux", size_in_bytes: 4_000_000, expired: false, created_at: ago(10) }], archive: ARCHIVE }), "its artifact is larger than 3 MB"],
        [github({ archive: zip([{ name: "proof.png", data: "<html>not a picture</html>".padEnd(120) }]) }), "its artifact holds no picture that can be read"],
        [github({ archive: new TextEncoder().encode("not a zip at all, whatever its name says") }), "its artifact holds no picture that can be read"],
    ];
    for (const [routes, why] of cases) {
        const env = await environment();
        await withGitHub(routes, async () => readProof(env, await jobRow(env, "gh-700")));
        assert.deepEqual(await jobState(env, "gh-700"), { proof_checked: 1, proof_tries: 1 }, why);
        assert.equal((await lastEvent(env)).summary, `No picture of Linux from run #45: ${why}`);
        assert.equal((await env.DB.prepare("SELECT COUNT(*) AS count FROM proof").first()).count, 0);
    }
});

test("an answer that may be different next time settles nothing, and the address of the archive must be a safe one", async () => {
    const cases = [
        github({ listStatus: 502 }),
        github({ archive: null }),
        github({ archive: ARCHIVE, location: "https://api.github.com/somewhere/else" }),
        github({ archive: ARCHIVE, location: "http://artifacts.storage.example/a/b/proof-linux.zip" }),
        github({ archive: ARCHIVE, location: "" }),
    ];
    for (const routes of cases) {
        const env = await environment();
        const calls = await withGitHub(routes, async () => readProof(env, await jobRow(env, "gh-700")));
        assert.deepEqual(await jobState(env, "gh-700"), { proof_checked: 0, proof_tries: 1 });
        assert.ok(calls.every((call) => new URL(call.url).hostname === "api.github.com" || call.authorization === null), "the token never leaves GitHub's API");
        assert.equal((await env.DB.prepare("SELECT COUNT(*) AS count FROM proof").first()).count, 0);
    }
});

test("a JPEG and a picture drawn without a window are stored as such", async () => {
    const env = await environment({ os: "macos", jobId: "gh-800" });
    const picture = jpegOutline(1440, 900);
    const archive = zip([{ name: "proof.jpg", data: picture }, { name: "proof.json", data: '{"mode":"headless","takenAt":"not a time","runner":7}' }]);
    await withGitHub(github({ os: "macos", archive }), async () => readProof(env, await jobRow(env, "gh-800")));
    const stored = plain(await env.DB.prepare("SELECT os, mode, content_type, width, taken_at, meta_json FROM proof").first());
    assert.deepEqual(stored, { os: "macos", mode: "headless", content_type: "image/jpeg", width: 1440, taken_at: null, meta_json: '{"runner":null,"arch":null,"title":null,"system":null}' });
    assert.equal((await lastEvent(env)).summary, "Oxide on macOS in run #45: the page drawn without a window, 0 KB");
    assert.equal((await get(env, "/api/proof/gh-800")).headers.get("Content-Type"), "image/jpeg");
});

// ---- which job is asked, and when ----

test("a job that is still going has its picture once the step that uploads it is done", () => {
    const steps = (status) => JSON.stringify([{ name: "Build", status: "completed" }, { name: PROOF_STEP, status }, { name: "Tests", status: "queued" }]);
    assert.equal(proofIsUploaded({ status: "in_progress", steps_json: steps("in_progress") }), false);
    assert.equal(proofIsUploaded({ status: "in_progress", steps_json: steps("completed") }), true);
    assert.equal(proofIsUploaded({ status: "in_progress", steps_json: "not json" }), false);
    assert.equal(proofIsUploaded({ status: "completed", steps_json: null }), true);
});

test("the workflow uploads each system's picture in a step of that name", () => {
    const workflow = readFileSync(new URL("../../../.github/workflows/fork-ci.yml", import.meta.url), "utf8");
    assert.equal(workflow.split(`- name: ${PROOF_STEP}\n`).length - 1, 3);
    for (const os of ["windows", "macos", "linux"]) assert.match(workflow, new RegExp(`name: proof-${os}\\n`));
});

test("the reconcile reads one picture at a time: the newest job's, and never an older one than it has", async () => {
    const steps = (status) => [{ name: PROOF_STEP, status }];
    const env = await environment({ jobId: "gh-700", started: 300 });
    await addJob(env, { jobId: "gh-710", started: 200 });
    await addJob(env, { jobId: "gh-720", started: 20, status: "in_progress", steps: steps("in_progress") });
    await addJob(env, { os: "macos", jobId: "gh-730", started: 100, conclusion: "cancelled" });
    await addJob(env, { os: "windows", jobId: "gh-740", started: 60 * 24 * 9 });

    await withGitHub(github({ archive: ARCHIVE }), async () => {
        // The job that is going has not uploaded its picture yet, so the newest finished one is read.
        assert.equal((await reconcile(env, { minimumSeconds: 0 })).pictures, 1);
        assert.deepEqual(await proofIds(env), ["gh-710"]);
        // The older job has nothing newer to give, and stays unread; a cancelled job and one from before the
        // artifacts' seven days are never asked for.
        assert.equal((await reconcile(env, { minimumSeconds: 0 })).pictures, 0);
        // Once the job that is going has uploaded, it is read, while its tests still run.
        await env.DB.prepare("UPDATE job SET steps_json = ?1 WHERE id = 'gh-720'").bind(JSON.stringify(steps("completed"))).run();
        assert.equal((await reconcile(env, { minimumSeconds: 0 })).pictures, 1);
    });
    assert.deepEqual(await proofIds(env), ["gh-720", "gh-710"]);
    assert.deepEqual(await jobState(env, "gh-700"), { proof_checked: 0, proof_tries: 0 });
    assert.deepEqual(await jobState(env, "gh-730"), { proof_checked: 0, proof_tries: 0 });
    assert.deepEqual(await jobState(env, "gh-740"), { proof_checked: 0, proof_tries: 0 });
});

test("a job whose picture cannot be had is tried five times, and then left alone", async () => {
    const env = await environment();
    const calls = await withGitHub(github({ listStatus: 500 }), async () => {
        for (let pass = 0; pass < 8; pass++) await reconcile(env, { minimumSeconds: 0 });
    });
    assert.equal(calls.filter((call) => call.url.includes("/artifacts?")).length, 5);
    assert.deepEqual(await jobState(env, "gh-700"), { proof_checked: 0, proof_tries: 5 });
});

test("of each system the newest three pictures are kept", async () => {
    const env = await environment();
    const store = (os, jobId, started) =>
        setJobProof(env.DB, { id: jobId, run_id: RUN.id, os, run_number: 45, commit_sha: "9".repeat(40), started_at: ago(started) }, { image: PICTURE, type: "image/png", width: 320, height: 200, sha256: "0".repeat(64), mode: "window", meta: {} });
    await store("linux", "gh-1", 500);
    await store("linux", "gh-3", 300);
    await store("macos", "gh-9", 900);
    await store("linux", "gh-2", 400);
    await store("linux", "gh-4", 200);
    // One that arrives late, older than the three that are kept, is not kept either.
    await store("linux", "gh-0", 600);
    assert.deepEqual(await proofIds(env, "os, job_started_at DESC"), ["gh-4", "gh-3", "gh-2", "gh-9"]);
    const overview = await (await get(env, "/api/overview")).json();
    assert.equal(overview.platforms.linux.proof.job_id, "gh-4");
    assert.equal(overview.platforms.macos.proof.job_id, "gh-9");
});
