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

test("a run where everything passed has no names", () => {
    const summary = parseTestSummary(
        "2026-12-05T10:00:00Z 100% tests passed, 0 tests failed out of 97\n2026-12-05T10:00:00Z \n2026-12-05T10:00:00Z Total Test time (real) = 900.00 sec\n",
    );
    assert.deepEqual(summary.ctest, { total: 97, failed: 0, passed: 97, failedNames: [] });
    assert.equal(summary.web, null);
});

test("a line that only looks like a summary is passed over for the real one before it", () => {
    const summary = parseTestSummary("Pass: 10, Fail: 0, Skipped: 1, Timeout: 0, Crashed: 0\nlater: Pass: not a summary\n");
    assert.equal(summary.web.passed, 10);
});

test("a log without results has no summary", () => {
    assert.equal(parseTestSummary("2026-12-05T10:00:00Z ninja: build stopped: subcommand failed.\n"), null);
    assert.equal(parseTestSummary(""), null);
    assert.equal(parseTestSummary(undefined), null);
});
