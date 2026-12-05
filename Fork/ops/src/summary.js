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

function parseCtest(text) {
    const found = lastMatch(text, "% tests passed, ", /(\d+)% tests passed, (\d+) tests? failed out of (\d+)/, 2 + MAX_NAMES + 4);
    if (!found) return null;
    const { match } = found;
    const rest = found.lines.slice(1);
    const failed = Number(match[2]);
    const total = Number(match[3]);
    const failedNames = [];
    const header = rest.findIndex((line) => line.includes("The following tests FAILED:"));
    if (header >= 0) {
        for (const line of rest.slice(header + 1)) {
            const name = /^\s*\d+ - (.+?) \(([^)]+)\)\s*$/.exec(line);
            if (!name) break;
            if (failedNames.length < MAX_NAMES) failedNames.push({ name: name[1], reason: name[2] });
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

export function parseTestSummary(text) {
    if (typeof text !== "string" || !text) return null;
    const ctest = parseCtest(text);
    const web = parseWeb(text);
    if (!ctest && !web) return null;
    return { ctest, web };
}
