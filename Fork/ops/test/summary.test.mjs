import assert from "node:assert/strict";
import { test } from "node:test";
import { parseTestSummary } from "../src/summary.js";

// Lines as Fork CI's first full Linux run wrote them on 2026-12-05 (job logs from GitHub start with a timestamp).
const linuxLog = [
    "2026-12-05T08:05:04.1000000Z ##[group]Run ctest --test-dir Build --output-on-failure",
    "2026-12-05T08:20:01.2000000Z ] 20984/21011: Finish Screenshot/input/css-filter.html: 48ms",
    "2026-12-05T08:20:01.3000000Z ==========================================================",
    "2026-12-05T08:20:01.3000000Z Pass: 20893, Fail: 1, Skipped: 117, Timeout: 0, Crashed: 0",
    "2026-12-05T08:20:01.3000000Z ==========================================================",
    "2026-12-05T08:20:01.3000000Z Fail: Text/input/WebGL/multi-draw.html",
    "2026-12-05T08:20:01.3000000Z Results: file:///__w/rust-browser/rust-browser/Build/Tests/LibWeb/test-web/test-dumps/results/index.html",
    "2026-12-05T08:20:01.4000000Z ",
    "2026-12-05T08:20:01.4000000Z         Start  55: LibWebUIProcessSessionHistory",
    "2026-12-05T08:20:30.0000000Z PASS: a tab whose WebContent process cannot be replaced is closed, and the browser keeps running",
    "2026-12-05T08:28:59.0000000Z 98% tests passed, 2 tests failed out of 105",
    "2026-12-05T08:28:59.0000000Z ",
    "2026-12-05T08:28:59.0000000Z Total Test time (real) = 1435.93 sec",
    "2026-12-05T08:28:59.0000000Z ",
    "2026-12-05T08:28:59.0000000Z The following tests FAILED:",
    "2026-12-05T08:28:59.0000000Z \t 54 - LibWeb (Failed)",
    "2026-12-05T08:28:59.0000000Z \t 98 - TestLibWebView (Failed)",
    "2026-12-05T08:28:59.0000000Z Errors while running CTest",
    "2026-12-05T08:28:59.0000000Z ##[error]Process completed with exit code 8.",
].join("\n");

test("finds ctest's summary and the page tests' totals, with what failed", () => {
    const summary = parseTestSummary(linuxLog);
    assert.deepEqual(summary.ctest, {
        total: 105,
        failed: 2,
        passed: 103,
        failedNames: [
            { name: "LibWeb", reason: "Failed" },
            { name: "TestLibWebView", reason: "Failed" },
        ],
    });
    assert.deepEqual(summary.web, {
        passed: 20893,
        failed: 1,
        skipped: 117,
        timedOut: 0,
        crashed: 0,
        failedNames: [{ name: "Text/input/WebGL/multi-draw.html", reason: "Fail" }],
    });
});

// As run 35's Linux job printed them: ctest's "Errors while running CTest", from stderr, between the two names.
test("names that ctest's error line splits up are all found", () => {
    const summary = parseTestSummary(
        [
            "2026-12-06T18:55:27.0000000Z 98% tests passed, 2 tests failed out of 105",
            "2026-12-06T18:55:27.0000000Z ",
            "2026-12-06T18:55:27.0000000Z Total Test time (real) = 1633.99 sec",
            "2026-12-06T18:55:27.0000000Z ",
            "2026-12-06T18:55:27.0000000Z The following tests FAILED:",
            "2026-12-06T18:55:27.0000000Z \t  1 - RustWorkspace (Failed)",
            "2026-12-06T18:55:27.0000000Z Errors while running CTest",
            "2026-12-06T18:55:27.0000000Z \t 98 - TestLibWebView (Failed)",
            "2026-12-06T18:55:27.0000000Z ##[error]Process completed with exit code 8.",
        ].join("\n"),
    );
    assert.deepEqual(summary.ctest, {
        total: 105,
        failed: 2,
        passed: 103,
        failedNames: [
            { name: "RustWorkspace", reason: "Failed" },
            { name: "TestLibWebView", reason: "Failed" },
        ],
    });
});

test("a run where everything passed has no names", () => {
    const summary = parseTestSummary(
        "2026-12-05T10:00:00Z 100% tests passed, 0 tests failed out of 97\n2026-12-05T10:00:00Z \n2026-12-05T10:00:00Z Total Test time (real) = 900.00 sec\n",
    );
    assert.deepEqual(summary.ctest, { total: 97, failed: 0, passed: 97, failedNames: [] });
    assert.equal(summary.web, null);
});

// As run 9's Linux job printed them: ctest's shorter line when all passed, and the page tests' group without totals,
// which `--output-on-failure` prints only when one fails.
test("all passed: ctest's shorter line, and the page tests passed without their counts", () => {
    const summary = parseTestSummary(
        [
            "2026-12-05T11:03:45.0242689Z         Start  54: LibWeb",
            "2026-12-05T11:12:36.7521599Z  54/105 Test  #54: LibWeb .................................................   Passed  531.73 sec",
            "2026-12-05T11:12:36.7600000Z  55/105 Test  #55: LibWebUIProcessSessionHistory ..........................   Passed    9.10 sec",
            "2026-12-05T11:15:20.0850763Z 100% tests passed out of 105",
            "2026-12-05T11:15:20.0850800Z ",
            "2026-12-05T11:15:20.0850900Z Total Test time (real) = 1360.21 sec",
        ].join("\n"),
    );
    assert.deepEqual(summary.ctest, { total: 105, failed: 0, passed: 105, failedNames: [] });
    assert.deepEqual(summary.web, { passed: null, failed: 0, skipped: null, timedOut: 0, crashed: 0, failedNames: [], counted: false });
    // A failed LibWeb group is not taken for a pass.
    assert.equal(parseTestSummary("2026-12-05T11:12:36Z  54/105 Test  #54: LibWeb ....   ***Failed  531.73 sec\n"), null);
});

test("a line that only looks like a summary is passed over for the real one before it", () => {
    const summary = parseTestSummary("Pass: 10, Fail: 0, Skipped: 1, Timeout: 0, Crashed: 0\nlater: Pass: not a summary\n");
    assert.equal(summary.web.passed, 10);
});

// As run 6's Linux job printed them: the restored cache's statistics before zeroing, then the build's own.
const cacheLog = [
    "2026-12-05T08:39:12.8874921Z Cacheable calls:    3279 / 3279 (100.0%)",
    "2026-12-05T08:39:12.8875460Z   Hits:             2692 / 3279 (82.10%)",
    "2026-12-05T08:39:12.8875938Z     Preprocessed:      6 / 2692 ( 0.22%)",
    "2026-12-05T08:39:12.8876148Z   Misses:            587 / 3279 (17.90%)",
    "2026-12-05T08:39:12.9097670Z Statistics zeroed",
    "2026-12-05T08:48:40.0000000Z ##[group]Run ccache --evict-older-than=1d; ccache -s; sccache --stop-server || true",
    "2026-12-05T08:48:40.1000000Z Cacheable calls:    3301 / 3301 (100.0%)",
    "2026-12-05T08:48:40.1000000Z   Hits:             3003 / 3301 (90.97%)",
    "2026-12-05T08:48:40.1000000Z     Direct:         2990 / 3003 (99.57%)",
    "2026-12-05T08:48:40.1000000Z   Misses:            298 / 3301 ( 9.03%)",
    "2026-12-05T08:48:40.1000000Z Local storage:",
    "2026-12-05T08:48:40.1000000Z   Cache size (GiB):  0.3",
    "2026-12-05T08:48:40.1000000Z   Hits:             3003 / 3301 (90.97%)",
    "2026-12-05T08:48:40.1000000Z   Misses:            298 / 3301 ( 9.03%)",
].join("\n");

test("the compiler cache's statistics are the build's own, the last in the log", () => {
    const summary = parseTestSummary(cacheLog);
    assert.deepEqual(summary.cache, { cacheable: 3301, calls: 3301, uncacheable: 0, hits: 3003, misses: 298, hitRate: 91, sizeGiB: 0.3 });
    assert.equal(summary.ctest, null);
    assert.equal(parseTestSummary(linuxLog).cache, null);
});

// As run 6's Windows job printed them: no compile could be cached.
test("a build where nothing could be cached has a hit rate of 0", () => {
    const summary = parseTestSummary(
        [
            "2026-12-05T10:20:43.5706593Z Cacheable calls:       0 / 3140 ( 0.00%)",
            "2026-12-05T10:20:43.5706600Z   Hits:                0",
            "2026-12-05T10:20:43.5706700Z     Direct:            0",
            "2026-12-05T10:20:43.5706800Z     Preprocessed:      0",
            "2026-12-05T10:20:43.5706900Z   Misses:              0",
            "2026-12-05T10:20:43.5707000Z Uncacheable calls:  3140 / 3140 (100.0%)",
            "2026-12-05T10:20:43.5711558Z Local storage:",
            "2026-12-05T10:20:43.5712023Z   Cache size (GiB):  0.0",
        ].join("\n"),
    );
    assert.deepEqual(summary.cache, { cacheable: 0, calls: 3140, uncacheable: 3140, hits: 0, misses: 0, hitRate: 0, sizeGiB: 0 });
});

// `ccache -sv` adds the lookups and the reasons calls were uncacheable, which push the cache's size further down.
test("verbose statistics read the same, with the size further down", () => {
    const summary = parseTestSummary(
        [
            "Cacheable calls:      1600 / 3140 (50.96%)",
            "  Hits:               1500 / 1600 (93.75%)",
            "    Direct:           1490 / 1500 (99.33%)",
            "    Preprocessed:       10 / 1500 ( 0.67%)",
            "  Misses:              100 / 1600 ( 6.25%)",
            "Successful lookups:",
            "  Direct:             1490 / 1600 (93.13%)",
            "  Preprocessed:         10 /  110 ( 9.09%)",
            "Uncacheable calls:    1540 / 3140 (49.04%)",
            "  Autoconf compile/link: 20 / 1540 ( 1.30%)",
            "  Called for linking:   500 / 1540 (32.47%)",
            "  Called for preprocessing: 20 / 1540 ( 1.30%)",
            "  Compilation failed:     0 / 1540 ( 0.00%)",
            "  Unsupported compiler option: 1000 / 1540 (64.94%)",
            "Local storage:",
            "  Cache size (GiB):    1.2 / 5.0 (24.00%)",
            "  Files:              3200",
            "  Hits:               1500 / 1600 (93.75%)",
            "  Misses:              100 / 1600 ( 6.25%)",
        ].join("\n"),
    );
    assert.deepEqual(summary.cache, { cacheable: 1600, calls: 3140, uncacheable: 1540, hits: 1500, misses: 100, hitRate: 47.8, sizeGiB: 1.2 });
});

test("a log without results has no summary", () => {
    assert.equal(parseTestSummary("2026-12-05T10:00:00Z ninja: build stopped: subcommand failed.\n"), null);
    assert.equal(parseTestSummary(""), null);
    assert.equal(parseTestSummary(undefined), null);
});
