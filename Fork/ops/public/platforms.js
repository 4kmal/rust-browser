// Desktop builds: a card per system that Fork CI builds Oxide for. Each has four rows that keep their height, so the
// three cards line up and a refresh never moves the page: the stable release (Windows has one), the newest build with
// its tests, a picture of the browser running on that system's runner, and the last three builds.

import { setHtml } from "./dom.js";
import {
    $, SYSTEMS, badgeFor, bytes, commitOfRelease, dot, duration, empty, esc, link, number, percent, runLabel, running, short, when,
} from "./format.js";

const MODE_TEXT = { window: "on the runner's screen", headless: "drawn without a window" };
const MODE_LONG = {
    window: "Its window, captured from the runner's screen",
    headless: "The page as the browser drew it without a window (the runner's screen could not be captured)",
};

// One line of a build's test figures. The names of what failed are in the run's drawer and in Trends.
export function testsLine(tests, { checked = false, token = false, going = false } = {}) {
    if (!tests || (!tests.ctest && !tests.web)) {
        const why = going ? "Tests are read from the log once the job finishes" : checked ? "No test results in this job's log" : token ? "Reading the tests from the job's log" : "Test results need the read-only GitHub token";
        return `<span class="faint">${esc(why)}</span>`;
    }
    const parts = [];
    if (tests.ctest) {
        const groups = tests.ctest;
        parts.push(groups.failed ? `<span class="bad-text">${number(groups.failed)} of ${number(groups.total)} test groups failed</span>` : `${number(groups.total)} test groups passed`);
    }
    if (tests.web) {
        const pages = tests.web;
        const bad = pages.failed + pages.timedOut + pages.crashed;
        // ctest prints the page tests' totals only when one fails.
        if (pages.passed === null) parts.push("all page tests passed");
        else parts.push(bad ? `<span class="bad-text">${number(bad)} page test${bad === 1 ? "" : "s"} failed</span>` : `${number(pages.passed)} page tests passed`);
    }
    if (tests.cache?.hitRate != null) parts.push(`compiler cache ${esc(percent(tests.cache.hitRate))}`);
    return parts.join(" · ");
}

function stableRow(system, data, config) {
    if (!data.stable.supported) {
        return `<div class="label">Stable</div>
            <div class="headline"><span class="title muted">No stable release for ${esc(system.name)} yet</span></div>
            <div class="small faint mt-6">The launcher and the update feed are for Windows. Fork CI builds and tests Oxide on ${esc(system.name)} with every push.</div>`;
    }
    const live = data.stable.live;
    if (!live) return `<div class="label">Stable</div>${empty(config.feed ? "No release in the feed yet" : "The feed bucket is not bound to this Worker")}`;
    const hash = live.package_sha256
        ? `<div class="hash" title="${esc(`SHA-256 of ${live.package_name || "the package"}: ${live.package_sha256}`)}"><span class="hash-label">SHA-256</span><span class="mono hash-text">${esc(live.package_sha256)}</span></div>`
        : "";
    return `<div class="label">Stable <span class="badge live">Live</span></div>
        <div class="headline"><span class="mono">${esc(commitOfRelease(live.id))}</span><span class="title">${esc(live.notes?.[0] || live.id)}</span></div>
        <div class="meta"><span class="mono">${esc(live.id)}</span>${when(live.published_at, "since ")}${live.size ? `<span>${esc(bytes(live.size))}</span>` : ""}${
            live.ship ? `<button type="button" class="linkish" data-run="${esc(live.ship.id)}">Ship ${esc(duration(live.ship.started_at, live.ship.completed_at))}</button>` : ""
        }</div>${hash}`;
}

function buildRow(data, config) {
    const latest = data.latest;
    if (!latest) return `<div class="label">Build and test</div>${empty("No build yet")}<div class="small faint mt-6">Fork CI builds it with every push to windows-perf.</div>`;
    const going = latest.status === "in_progress" || latest.status === "queued";
    return `<div class="label">Build and test</div>
        <div class="headline">${dot(latest)}<span class="mono">${esc(short(latest.commit_sha))}</span><span class="title">${esc(latest.title || "")}</span></div>
        <div class="meta">${badgeFor(latest)}<button type="button" class="linkish" data-run="${esc(latest.run_id)}" data-job="${esc(latest.id)}">${esc(runLabel(latest) || "Run")}</button>${when(latest.started_at)}${running(latest.started_at, going ? null : latest.completed_at || latest.started_at)}${link(latest.html_url, "Log")}</div>
        <div class="tests-line small">${testsLine(latest.tests, { checked: Boolean(latest.tests_checked), token: config.githubToken, going })}</div>`;
}

function shotRow(system, data, config) {
    const proof = data.proof;
    if (!proof) {
        const latest = data.latest;
        const going = latest && (latest.status === "in_progress" || latest.status === "queued");
        const why = !config.githubToken
            ? "Pictures need the read-only GitHub token"
            : !latest
              ? "No picture yet"
              : latest.proof_checked
                ? "The newest build left no picture"
                : going
                  ? "Taken as soon as this build is done"
                  : "Fetching the picture from the job";
        return `<div class="label">Running there</div><div class="shot is-empty"><span>${esc(why)}</span></div>
            <div class="shot-caption small faint"><span>Oxide on Fork CI's ${esc(system.name)} runner</span></div>`;
    }
    return `<div class="label">Running there</div>
        <button type="button" class="shot is-loading" data-proof="${esc(system.key)}" aria-label="${esc(`Open the picture of Oxide running on ${system.name}`)}">
            <img src="${esc(proof.url)}" alt="${esc(`Oxide running on Fork CI's ${system.name} runner`)}" width="${Number(proof.width) || 1280}" height="${Number(proof.height) || 800}" decoding="async">
        </button>
        <div class="shot-caption small muted"><span>${esc(runLabel(proof) || "Fork CI")}</span><span class="mono">${esc(short(proof.commit_sha))}</span>${when(proof.taken_at || proof.job_started_at)}<span>${esc(MODE_TEXT[proof.mode] || "")}</span></div>`;
}

function historyRow(system, data) {
    const rows = data.history.map(
        (job) => `<button type="button" class="row" data-key="${esc(job.id)}" data-run="${esc(job.run_id)}" data-job="${esc(job.id)}">${dot(job)}
            <span class="title pilled"><span class="text"><span class="faint">${esc(runLabel(job))}</span> ${esc(job.title || short(job.commit_sha))}</span>${job.live ? '<span class="badge live">Live</span>' : ""}</span>
            <span class="when">${when(job.started_at)}</span>${job.status === "completed" ? `<span class="took">${esc(duration(job.started_at, job.completed_at))}</span>` : running(job.started_at, null) || '<span class="took"></span>'}</button>`,
    );
    // Always three rows, so that the cards keep their height.
    while (rows.length < 3) rows.push(`<div class="row ghost"${rows.length ? ' aria-hidden="true"' : ""}><span class="faint">${rows.length ? "" : "No builds yet"}</span></div>`);
    return `<div class="label">History <button type="button" class="linkish" data-runs-of="${esc(system.key)}">All ${esc(system.name)} runs</button></div><div class="rows">${rows.join("")}</div>`;
}

export function renderDesktop(overview) {
    for (const system of SYSTEMS) {
        const data = overview.platforms?.[system.key];
        if (!data) continue;
        setHtml($(`os-${system.key}-stable`), stableRow(system, data, overview.config));
        setHtml($(`os-${system.key}-build`), buildRow(data, overview.config));
        // NB: Each row is written on its own: a build that moves on does not load its card's picture again.
        setHtml($(`os-${system.key}-shot`), shotRow(system, data, overview.config));
        setHtml($(`os-${system.key}-history`), historyRow(system, data), { keyed: true });
    }
}

// What the picture viewer shows for a system's picture: its title, the picture's address, and its facts.
export function proofView(overview, os) {
    const system = SYSTEMS.find((candidate) => candidate.key === os);
    const proof = overview?.platforms?.[os]?.proof;
    if (!system || !proof) return null;
    const meta = proof.meta || {};
    const fact = (name, value) => (value ? `<div class="fact"><dt>${esc(name)}</dt><dd>${value}</dd></div>` : "");
    const facts = [
        fact("System", esc(meta.system || system.name)),
        fact("Runner", esc(meta.runner || system.runner)),
        fact("Processor", esc(meta.arch || "")),
        fact("Fork CI run", `<button type="button" class="linkish" data-run="${esc(proof.run_id)}" data-job="${esc(proof.job_id)}">${esc(runLabel(proof) || "Open the run")}</button>`),
        fact("Commit", `<span class="mono">${esc(short(proof.commit_sha))}</span>`),
        fact("Taken", when(proof.taken_at || proof.job_started_at)),
        fact("How", esc(MODE_LONG[proof.mode] || "")),
        fact("Window title", esc(meta.title || "")),
        fact("Picture", esc(`${number(proof.width)} × ${number(proof.height)} · ${bytes(proof.bytes)}`)),
    ].join("");
    return {
        title: `Oxide on ${system.name}`,
        url: proof.url,
        alt: `Oxide running on Fork CI's ${system.name} runner`,
        width: Number(proof.width) || 1280,
        height: Number(proof.height) || 800,
        facts,
        note: "Taken by Fork CI on GitHub's runner, right after the build and before the tests.",
    };
}
