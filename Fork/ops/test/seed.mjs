// Sample data for looking at the page with wrangler dev (Fork/ops/README.md, "Working on the page"), with times
// relative to now, so that the newest run is going while you look: ten Fork CI runs after the shape of 2026-12-05's,
// the newest waiting behind the one that runs, which has a job GitHub has not made yet; macOS in the last four of
// them; pictures of the browser on the macOS and Linux runners, and none of Windows; ships, one of them going; a PC;
// and the Activity feed.
//
//   node Fork/ops/test/seed.mjs > seed.sql

import { png } from "./pictures.mjs";

const now = Date.now();
const at = (minutesAgo) => new Date(now - minutesAgo * 60000).toISOString().replace(/\.\d{3}Z$/, "Z");
const sql = (value) => (value === null || value === undefined ? "NULL" : typeof value === "number" ? String(value) : `'${String(value).replace(/'/g, "''")}'`);
const row = (values) => `(${values.map(sql).join(", ")})`;

const GRAPH = JSON.stringify([
    { key: "stable-app", name: "Oxide's launcher and cloud feed", needs: [] },
    { key: "windows-deps", name: "Windows, third-party libraries", needs: [] },
    { key: "windows-build", name: "Windows, build and test", needs: ["windows-deps"] },
    { key: "linux-deps", name: "Linux, third-party libraries", needs: [] },
    { key: "linux-build", name: "Linux, build and test", needs: ["linux-deps"] },
    { key: "macos-deps", name: "macOS, third-party libraries", needs: [] },
    { key: "macos-build", name: "macOS, build and test", needs: ["macos-deps"] },
]);

// Steps of `durations` minutes each, from `start` minutes ago; `runningAt` is the index of a step still going.
function steps(start, durations, { runningAt = -1, failAt = -1 } = {}) {
    let clock = start;
    return durations.map(([name, minutes], index) => {
        const begin = clock;
        clock -= minutes;
        if (runningAt >= 0 && index > runningAt) return { number: index + 1, name, status: "queued", conclusion: null, started_at: null, completed_at: null };
        if (index === runningAt) return { number: index + 1, name, status: "in_progress", conclusion: null, started_at: at(begin), completed_at: null };
        return { number: index + 1, name, status: "completed", conclusion: index === failAt ? "failure" : "success", started_at: at(begin), completed_at: at(clock) };
    });
}

const LIBRARIES = (minutes) => [["Set up job", 0.1], ["Run actions/checkout@v7.0.1", 0.3], ["Run ./Fork/ci/setup", 1.2], ["Restore the caches", 0.4], ["Configure", minutes], ["Save the caches", 0.8]];
const BUILD = (build, tests) => [
    ["Set up job", 0.1], ["Run actions/checkout@v7.0.1", 0.3], ["Run ./Fork/ci/setup", 1.4], ["Run ./.github/actions/cache-restore", 0.3],
    ["Configure", 0.6], ["Build", build], ["Keep only the compiler cache this build used", 0.1], ["Save the compiler caches", 0.4],
    ["A picture of Oxide running here", 0.4], ["Keep the picture", 0.1], ["Tests", tests], ["Keep the test results", 0.2],
];
const total = (list) => list.reduce((sum, [, minutes]) => sum + minutes, 0);

const tests = (groupsFailed, pagesFailed, names = [], pageNames = [], hitRate = 80) => JSON.stringify({
    ctest: { total: 105, failed: groupsFailed, passed: 105 - groupsFailed, failedNames: names.map((name) => ({ name, reason: "Failed" })) },
    web: { passed: 20894 - pagesFailed, failed: pagesFailed, skipped: 117, timedOut: 0, crashed: 0, failedNames: pageNames.map((name) => ({ name, reason: "Fail" })) },
    cache: { cacheable: 3279, hits: Math.round(3279 * hitRate / 100), misses: 3279 - Math.round(3279 * hitRate / 100), hitRate, sizeGiB: 0.2 },
});

const runs = [];
const jobs = [];
const events = [];
const proofs = [];
let jobId = 100;

// A stand-in for a job's picture: the two colours the real one starts with, and a few blocks below them.
function picture(os) {
    const accent = os === "macos" ? [25, 158, 112] : [217, 89, 38];
    return png(640, 400, (x, y) => {
        if (y < 8) return x < 320 ? [255, 138, 61] : [31, 184, 166];
        if (y > 60 && y < 96 && x > 56 && x < 92) return accent;
        if (y > 66 && y < 80 && x > 108 && x < 300) return [230, 232, 235];
        if (y > 130 && y < 320 && x > 56 && x < 584) return ((x - 56) % 136 < 124 ? [26, 30, 36] : [11, 13, 16]);
        return [11, 13, 16];
    });
}

function proofOf(job, os, run, mode, minutesAgo) {
    const image = picture(os);
    proofs.push({ job, run, os, mode, image, at: at(minutesAgo), meta: { runner: os === "macos" ? "macos-26" : "ubuntu-24.04, Ladybird's CI image", arch: os === "macos" ? "arm64" : "x86_64", title: `Oxide on ${os === "macos" ? "macOS" : "Linux"}`, system: os === "macos" ? "macOS-26.7.2-arm64-arm-64bit" : "Linux-7.0.0-1018-aws-x86_64-with-glibc2.43" } });
}

// A finished run: `waited` minutes behind the run before it, then its jobs.
function finishedRun(number, minutesAgo, title, { waited = 0, conclusion = "success", windowsBuild = 62, windowsTests = 20, linuxBuild = 9, linuxTests = 24, windowsLibs = 5, linuxLibs = 2.5, linuxResult = tests(0, 0), windowsResult = tests(0, 1, [], ["Text/input/render-blocking/timeout.html"], 35), windowsFails = false, macos = null, pictures = false } = {}) {
    const id = `gh-${47400000000 + number}-1`;
    const startJobs = minutesAgo - waited;
    const libsW = steps(startJobs, LIBRARIES(windowsLibs));
    const libsL = steps(startJobs, LIBRARIES(linuxLibs));
    const buildW = steps(startJobs - total(LIBRARIES(windowsLibs)) - 0.1, BUILD(windowsBuild, windowsTests), { failAt: windowsFails ? 5 : -1 });
    const buildL = steps(startJobs - total(LIBRARIES(linuxLibs)) - 0.1, BUILD(linuxBuild, linuxTests));
    const endW = buildW.filter((step) => step.completed_at).pop().completed_at;
    const endL = buildL[buildL.length - 1].completed_at;
    const end = endW > endL ? endW : endL;
    runs.push([id, "github", 47400000000 + number, 1, number, "Fork CI", ".github/workflows/fork-ci.yml", title, "push", "windows-perf", `${String(number).padStart(2, "0")}${"ab".repeat(19)}`, "completed", conclusion, at(minutesAgo), at(startJobs), end, `https://github.com/4kmal/rust-browser/actions/runs/${47400000000 + number}`, GRAPH]);
    const job = (name, os, list, conclusionOf, testsJson = null) => {
        jobId += 1;
        const first = list[0];
        const last = list.filter((step) => step.completed_at).pop();
        jobs.push([`gh-${jobId}`, id, jobId, name, os, "completed", conclusionOf, first.started_at, first.started_at, last.completed_at, `https://github.com/4kmal/rust-browser/actions/runs/${47400000000 + number}/job/${jobId}`, JSON.stringify(list), testsJson, testsJson ? 1 : 0]);
    };
    job("Oxide's launcher and cloud feed", null, steps(startJobs, [["Set up job", 0.1], ["Rust toolchain", 0.5], ["Launcher, release tool and library tests", 1.2], ["Oxide Operations tests", 0.2]]), "success");
    job("Windows, third-party libraries", "windows", libsW, "success");
    job("Linux, third-party libraries", "linux", libsL, "success");
    job("Linux, build and test", "linux", buildL, "success", linuxResult);
    job("Windows, build and test", "windows", windowsFails ? buildW.slice(0, 6) : buildW, windowsFails ? "failure" : "success", windowsFails ? null : windowsResult);
    if (pictures) proofOf(`gh-${jobId - 1}`, "linux", { id, number }, "window", startJobs - total(LIBRARIES(linuxLibs)) - 14);
    if (macos) {
        const libsM = steps(startJobs, LIBRARIES(macos.libs));
        const buildM = steps(startJobs - total(LIBRARIES(macos.libs)) - 0.1, BUILD(macos.build, macos.tests));
        job("macOS, third-party libraries", "macos", libsM, "success");
        job("macOS, build and test", "macos", buildM, "success", macos.result);
        if (pictures) proofOf(`gh-${jobId}`, "macos", { id, number }, "headless", startJobs - total(LIBRARIES(macos.libs)) - macos.build - 4);
    }
}

finishedRun(1, 2900, "Fork: Build with LLVM 22 on the Windows runners", { windowsBuild: 15, windowsFails: true, conclusion: "failure" });
finishedRun(2, 2700, "Fork: Keep Ladybird's vcpkg on the Windows runners", { windowsBuild: 118, windowsLibs: 36, windowsResult: tests(1, 1, ["TestLibWebView"], ["Text/input/render-blocking/timeout.html"], 2) });
finishedRun(3, 2400, "Fork: Build in the workspace on the Windows runners, without drive B:", { linuxResult: tests(2, 1, ["LibWeb", "TestLibWebView"], ["Text/input/WebGL/multi-draw.html"]), conclusion: "success" });
runs.push(["gh-47400000004-1", "github", 47400000004, 1, 4, "Fork CI", ".github/workflows/fork-ci.yml", "Fork: Pin actions/setup-node", "push", "windows-perf", `04${"ab".repeat(19)}`, "completed", "startup_failure", at(2100), null, at(2100), "https://github.com/4kmal/rust-browser/actions/runs/47400000004", GRAPH]);
finishedRun(5, 1500, "Compositor: Leave WebGL extensions disabled until asked for on Linux", { waited: 20, windowsBuild: 64, windowsResult: tests(1, 1, ["test-js-jit"], ["Text/input/render-blocking/timeout.html"], 31) });
finishedRun(6, 900, "Fork: Make Oxide Operations' setup work from Windows PowerShell", { waited: 26, windowsBuild: 38, windowsResult: tests(0, 0, [], [], 71), linuxResult: tests(1, 0, ["TestRequestServer"], [], 92), macos: { libs: 96, build: 58, tests: 31, result: tests(2, 0, ["TestLibWebView", "TestRequestServer"], [], 3) } });
finishedRun(7, 600, "LibFileSystem: Remove a link to a directory as the link itself", { windowsBuild: 21, windowsResult: tests(0, 0, [], [], 88), linuxResult: tests(0, 0, [], [], 95), macos: { libs: 4, build: 24, tests: 29, result: tests(1, 0, ["TestLibWebView"], [], 74) }, pictures: true });
finishedRun(8, 300, "Fork: Write down Fork CI's first full results", { waited: 12, windowsBuild: 19, windowsResult: tests(0, 0, [], [], 91), linuxResult: tests(0, 0, [], [], 96), macos: { libs: 3.5, build: 17, tests: 28, result: tests(0, 0, [], [], 90) }, pictures: true });

// #9 runs: Windows' libraries are still building, so GitHub has not made its build-and-test job yet.
{
    const id = "gh-47400000009-1";
    runs.push([id, "github", 47400000009, 1, 9, "Fork CI", ".github/workflows/fork-ci.yml", "Fork: Draw each run as a graph on the dashboard", "push", "windows-perf", `09${"ab".repeat(19)}`, "in_progress", null, at(75), at(49), null, "https://github.com/4kmal/rust-browser/actions/runs/47400000009", GRAPH]);
    const add = (name, os, list, status, conclusion) => {
        jobId += 1;
        const last = list.filter((step) => step.completed_at).pop();
        jobs.push([`gh-${jobId}`, id, jobId, name, os, status, conclusion, list[0].started_at, list[0].started_at, status === "completed" ? last.completed_at : null, `https://github.com/4kmal/rust-browser/actions/runs/47400000009/job/${jobId}`, JSON.stringify(list), null, 0]);
    };
    add("Oxide's launcher and cloud feed", null, steps(49, [["Set up job", 0.1], ["Rust toolchain", 0.5], ["Launcher, release tool and library tests", 1.2], ["Oxide Operations tests", 0.2]]), "completed", "success");
    add("Windows, third-party libraries", "windows", steps(49, LIBRARIES(60), { runningAt: 4 }), "in_progress", null);
    add("Linux, third-party libraries", "linux", steps(49, LIBRARIES(2.5)), "completed", "success");
    add("Linux, build and test", "linux", steps(49 - total(LIBRARIES(2.5)) - 0.1, BUILD(9, 24), { runningAt: 10 }), "in_progress", null);
    add("macOS, third-party libraries", "macos", steps(49, LIBRARIES(3.5)), "completed", "success");
    add("macOS, build and test", "macos", steps(49 - total(LIBRARIES(3.5)) - 0.1, BUILD(40, 28), { runningAt: 5 }), "in_progress", null);
}
// #10 waits for #9.
runs.push(["gh-47400000010-1", "github", 47400000010, 1, 10, "Fork CI", ".github/workflows/fork-ci.yml", "Fork: Count the compiler cache's hits in each build", "push", "windows-perf", `10${"ab".repeat(19)}`, "queued", null, at(5), null, null, "https://github.com/4kmal/rust-browser/actions/runs/47400000010", GRAPH]);

// Ships: one done, one going.
const shipDone = steps(240, [["Building the browser", 0.6], ["Testing WebGL pages", 0.7], ["Packing", 0.4], ["Starting the packed copy on its own", 0.3], ["Signing and publishing to the local feed", 0.1], ["Uploading to the cloud feed", 0.4]]);
const shipGoing = steps(2, [["Building the browser", 0.7], ["Testing WebGL pages", 0.8], ["Packing", 0.4], ["Starting the packed copy on its own", 0.3]], { runningAt: 2 });

const lines = [];
lines.push("DELETE FROM run; DELETE FROM job; DELETE FROM release; DELETE FROM pc; DELETE FROM push_commit; DELETE FROM event_log; DELETE FROM proof;");
lines.push(`INSERT OR REPLACE INTO state (key, value) VALUES ('change_seq', '100'), ('feed_live_id', '20261205-082529-e617419'), ('feed_stats', '{"bytes":358387000,"objects":12,"releases":4}'), ('feed_synced_at', ${sql(at(1))}), ('github_reconciled_at', ${sql(at(1))}), ('github_rate', '{"remaining":4872,"reset":0}');`);
lines.push(`INSERT INTO release (id, commit_sha, branch, product_version, dirty, published_at, notes_json, size, package_name, package_sha256, in_feed, change_seq) VALUES
${row(["20261205-082529-e617419", "e6174195dc248f5be717ffc245c4a93dd1a99247", "windows-perf", "0.1.0", 0, at(236), '["Fork: Tell a redirected root by where it really is"]', 89598382, "oxide.zip", "5f1c9a7e03b2d4468c0a91e7f3d25b6c8e4a17d9023fb65c7a8e1d40b39c2f76", 1, 1])},
${row(["20261205-081833-18007a5", "18007a543dcfdc5e25dff145d6dadfc05efb29cc", "windows-perf", "0.1.0", 0, at(1400), '["Fork: Keep Ladybird\'s vcpkg on the Windows runners"]', 89598000, "oxide.zip", "c2a4e86b0d137f95a1e3c57b9d024f68ab31c5e79f0d2b4a6c8e013f57a9b2d4", 1, 2])};`);
lines.push(`INSERT INTO run (id, source, github_run_id, attempt, run_number, workflow, workflow_path, title, event, branch, commit_sha, status, conclusion, created_at, started_at, completed_at, html_url, graph_json, change_seq) VALUES
${runs.map((values) => row([...values, 10])).join(",\n")};`);
lines.push(`INSERT INTO run (id, source, workflow, title, event, branch, commit_sha, status, conclusion, created_at, started_at, completed_at, heartbeat_at, release_id, summary_json, change_seq) VALUES
${row(["ship-done", "ship", "Ship to stable", "Fork: Tell a redirected root by where it really is", "ship", "windows-perf", "e6174195dc248f5be717ffc245c4a93dd1a99247", "completed", "success", at(240), at(240), shipDone[5].completed_at, shipDone[5].completed_at, "20261205-082529-e617419", '{"notes":["Fork: Tell a redirected root by where it really is"],"where":"the local feed and the cloud feed"}', 11])},
${row(["ship-going", "ship", "Ship to stable", "Fork: Draw each run as a graph on the dashboard", "ship", "windows-perf", `09${"ab".repeat(19)}`, "in_progress", null, at(2), at(2), null, at(0.2), null, '{"notes":["Fork: Draw each run as a graph on the dashboard"]}', 12])};`);
// A job that has finished has been asked for its picture; one that is going has not.
lines.push(`INSERT INTO job (id, run_id, github_job_id, name, os, status, conclusion, created_at, started_at, completed_at, html_url, steps_json, tests_json, tests_checked, proof_checked, change_seq) VALUES
${jobs.map((values) => row([...values, values[5] === "completed" ? 1 : 0, 20])).join(",\n")},
${row(["ship-done-job", "ship-done", null, "Ship to stable", "windows", "completed", "success", at(240), at(240), shipDone[5].completed_at, null, JSON.stringify(shipDone), null, 0, 1, 21])},
${row(["ship-going-job", "ship-going", null, "Ship to stable", "windows", "in_progress", null, at(2), at(2), null, null, JSON.stringify(shipGoing), null, 0, 1, 22])};`);
lines.push(`INSERT INTO proof (job_id, run_id, os, run_number, commit_sha, job_started_at, taken_at, mode, content_type, width, height, bytes, sha256, meta_json, image, stored_at, change_seq) VALUES
${proofs
    .map((proof) => {
        const hex = Buffer.from(proof.image).toString("hex");
        const sha = `${String(proof.run.number).padStart(2, "0")}${"cd".repeat(31)}`;
        return `(${[proof.job, proof.run.id, proof.os, proof.run.number, `${String(proof.run.number).padStart(2, "0")}${"ab".repeat(19)}`, proof.at, proof.at, proof.mode, "image/png", 640, 400, proof.image.length, sha, JSON.stringify(proof.meta)].map(sql).join(", ")}, X'${hex}', ${sql(proof.at)}, 23)`;
    })
    .join(",\n")};`);
lines.push(`INSERT INTO pc (label, current_id, previous_id, ready_id, state, error, launcher_version, cloud_feed, checked_at, reported_at, history_json, change_seq) VALUES
${row(["this-pc", "20261205-082529-e617419", "20261205-081833-18007a5", null, "idle", null, "0.1.0", 1, at(1), at(1), "[]", 30])};`);
lines.push(`INSERT INTO push_commit (sha, branch, message, author, committed_at, url, position) VALUES
${row(["e6174195dc248f5be717ffc245c4a93dd1a99247", "windows-perf", "Fork: Tell a redirected root by where it really is", "4kmal", at(250), "https://github.com/4kmal/rust-browser/commit/e6174195dc248f5be717ffc245c4a93dd1a99247", 1])},
${row([`09${"ab".repeat(19)}`, "windows-perf", "Fork: Draw each run as a graph on the dashboard", "4kmal", at(76), "https://github.com/4kmal/rust-browser/commit/09", 2])},
${row([`10${"ab".repeat(19)}`, "windows-perf", "Fork: Count the compiler cache's hits in each build", "4kmal", at(6), "https://github.com/4kmal/rust-browser/commit/10", 3])};`);
events.push(
    [at(75), "github", "workflow_run.requested", "Fork CI #9 requested · Fork: Draw each run as a graph on the dashboard", "gh-47400000009-1"],
    [at(49), "github", "workflow_job.in_progress", "Windows, third-party libraries → in_progress · Set up job", "gh-47400000009-1"],
    [at(46), "github", "workflow_job.completed", "Linux, third-party libraries → completed · success", "gh-47400000009-1"],
    [at(46), "github", "workflow_job.in_progress", "Linux, build and test → in_progress · Set up job", "gh-47400000009-1"],
    [at(6), "github", "push", "1 commit to windows-perf · Fork: Count the compiler cache's hits in each build", null],
    [at(5), "github", "workflow_run.requested", "Fork CI #10 requested · Fork: Count the compiler cache's hits in each build", "gh-47400000010-1"],
    [at(2), "ship", "ship.start", "Ship started · Fork: Draw each run as a graph on the dashboard", "ship-going"],
    [at(1.3), "ship", "ship.step", "Building the browser success", "ship-going"],
    [at(1), "pc", "checkin", "this-pc · idle · runs 20261205-082529-e617419", null],
    [at(250), "github", "picture", "Oxide on macOS in run #8: the page drawn without a window, 4 KB", "gh-47400000008-1"],
    [at(270), "github", "picture", "Oxide on Linux in run #8: its window on the runner's screen, 4 KB", "gh-47400000008-1"],
);
lines.push(`INSERT INTO event_log (at, source, kind, summary, run_id) VALUES
${events.map((values) => row(values)).join(",\n")};`);

process.stdout.write(`-- Generated by Fork/ops/test/seed.mjs at ${at(0)}.\n${lines.join("\n")}\n`);
