// Finds the test results in a Fork CI job's log: ctest's summary and the page tests' (test-web) totals, with the
// names of what failed. A job log from GitHub starts every line with a timestamp, which is dropped.
//
//   98% tests passed, 2 tests failed out of 105
//   The following tests FAILED:
//            54 - LibWeb (Failed)
//   Pass: 20893, Fail: 1, Skipped: 117, Timeout: 0, Crashed: 0
//   Fail: Text/input/WebGL/multi-draw.html

const TIMESTAMP = /^﻿?\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?Z ?/;
const MAX_NAMES = 50;

function linesFrom(text, index, count) {
    const start = text.lastIndexOf("\n", index) + 1;
    return text
        .slice(start, start + count * 400)
        .split("\n")
        .slice(0, count)
        .map((line) => line.replace(TIMESTAMP, "").replace(/\r$/, ""));
}

// The last place where `marker` starts a line that `pattern` matches, with the lines from there.
function lastMatch(text, marker, pattern, count) {
    let index = text.lastIndexOf(marker);
    for (let tries = 0; index >= 0 && tries < 50; tries++) {
        const lines = linesFrom(text, index, count);
        const match = pattern.exec(lines[0]);
        if (match) return { match, lines };
        index = index > 0 ? text.lastIndexOf(marker, index - 1) : -1;
    }
    return null;
}

// NB: When every test passed, ctest leaves out the failures: "100% tests passed out of 105".
function parseCtest(text) {
    const found = lastMatch(text, "% tests passed", /(\d+)% tests passed(?:, (\d+) tests? failed)? out of (\d+)/, 2 + MAX_NAMES + 4);
    if (!found) return null;
    const { match } = found;
    const rest = found.lines.slice(1);
    const failed = Number(match[2] || 0);
    const total = Number(match[3]);
    const failedNames = [];
    const header = rest.findIndex((line) => line.includes("The following tests FAILED:"));
    if (header >= 0) {
        for (const line of rest.slice(header + 1)) {
            const name = /^\s*\d+ - (.+?) \(([^)]+)\)\s*$/.exec(line);
            if (!name) {
                // ctest says this on stderr, which GitHub can put between the names of what failed (run 35).
                if (line.trim() === "" || line.trim() === "Errors while running CTest") continue;
                break;
            }
            if (failedNames.length < MAX_NAMES) failedNames.push({ name: name[1], reason: name[2] });
            if (failedNames.length >= failed) break;
        }
    }
    return { total, failed, passed: total - failed, failedNames };
}

function parseWeb(text) {
    const found = lastMatch(text, "Pass: ", /Pass: (\d+), Fail: (\d+), Skipped: (\d+), Timeout: (\d+), Crashed: (\d+)/, 3 + MAX_NAMES);
    if (!found) return null;
    const { match, lines } = found;
    const failedNames = [];
    for (const line of lines.slice(1)) {
        if (/^=+$/.test(line.trim())) continue;
        const name = /^(Fail|Timeout|Crashed): (\S.*)$/.exec(line.trim());
        if (!name) break;
        if (failedNames.length < MAX_NAMES) failedNames.push({ name: name[2], reason: name[1] });
    }
    return {
        passed: Number(match[1]),
        failed: Number(match[2]),
        skipped: Number(match[3]),
        timedOut: Number(match[4]),
        crashed: Number(match[5]),
        failedNames,
    };
}

// The compiler cache's statistics from Fork CI's `ccache -s` after the build. The cache's restore prints the restored
// cache's statistics before zeroing them, so the last ones in the log are the build's own:
//
//   Cacheable calls:    3279 / 3279 (100.0%)
//     Hits:             2692 / 3279 (82.10%)
//     Misses:            587 / 3279 (17.90%)
//   Local storage:
//     Cache size (GiB):  0.2
//
// With nothing cacheable (Fork CI's Windows builds, 2026-12-05), the hits and misses come without a total:
//
//   Cacheable calls:       0 / 3140 ( 0.00%)
//     Hits:                0
//     Misses:              0
//   Uncacheable calls:  3140 / 3140 (100.0%)
//
// The hit rate is the share of all the build's compiler calls that the cache answered.
function parseCache(text) {
    const found = lastMatch(text, "Cacheable calls:", /^\s*Cacheable calls:\s+(\d+) \/ (\d+)/, 30);
    if (!found) return null;
    let hits = null;
    let misses = null;
    let sizeGiB = null;
    for (const line of found.lines.slice(1)) {
        if (/^\s*Cacheable calls:/.test(line)) break;
        const hit = /^\s*Hits:\s+(\d+)/.exec(line);
        if (hit && hits === null) hits = Number(hit[1]);
        const miss = /^\s*Misses:\s+(\d+)/.exec(line);
        if (miss && misses === null) misses = Number(miss[1]);
        const size = /^\s*Cache size \((GiB|GB)\):\s+([\d.]+)/.exec(line);
        if (size && sizeGiB === null) sizeGiB = Number(size[2]);
    }
    if (hits === null || misses === null) return null;
    const cacheable = Number(found.match[1]);
    const calls = Number(found.match[2]);
    return {
        cacheable,
        calls,
        uncacheable: calls - cacheable,
        hits,
        misses,
        hitRate: calls ? Math.round((hits / calls) * 1000) / 10 : null,
        sizeGiB,
    };
}

// The page tests run as ctest's LibWeb group, and `ctest --output-on-failure` prints their totals only when one fails.
// When the group passed, all of them did, but how many is not in the log:
//
//    54/105 Test  #54: LibWeb .................................................   Passed  531.73 sec
function webFromCtest(text) {
    const found = lastMatch(text, ": LibWeb ", /Test\s+#\d+: LibWeb \.+\s+Passed\b/, 1);
    return found ? { passed: null, failed: 0, skipped: null, timedOut: 0, crashed: 0, failedNames: [], counted: false } : null;
}

export function parseTestSummary(text) {
    if (typeof text !== "string" || !text) return null;
    const ctest = parseCtest(text);
    const web = parseWeb(text) || webFromCtest(text);
    const cache = parseCache(text);
    if (!ctest && !web && !cache) return null;
    return { ctest, web, cache };
}
