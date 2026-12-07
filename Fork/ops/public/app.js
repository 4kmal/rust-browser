// Oxide Operations, the page. It reads /api/overview, /api/runs, /api/trends and /api/events, and polls
// /api/changes: every 5 seconds while a run is going, every 30 otherwise, never while the tab is hidden, and less
// often after failures. Running times count up every second between polls.
//
// Every section starts as a skeleton (index.html) and is written through setHtml (dom.js), which writes only what
// changed: a refresh that brings nothing new touches nothing.

import { PHASES, PLATFORM_SERIES, initTooltips, legend, lineChart, niceScale, sparkline, stackedColumns, statTile, tableView } from "./charts.js";
import { bones, closeDialog, fillRunning, fillTimes, forget, openDialog, play, setHtml, skeletonRows, wireDialog } from "./dom.js";
import {
    $, STATUS_TEXT, SYSTEMS, ago, badgeFor, bytes, clock, commitOfRelease, dot, duration, empty, esc, link, number, osName, percent, runLabel,
    running, short, span, spanShort, statusOf, when,
} from "./format.js";
import { estimate, graphHtml, layoutGraph, mountGraphs, shipGraphHtml } from "./graph.js";
import { proofView, renderDesktop } from "./platforms.js";
import { lanesOf, longestStepsHtml, timelineHtml } from "./timeline.js";

const state = {
    seq: null, inFlight: 0, overview: null, runs: [], runsKey: null, more: false, failures: 0, timer: null, checkedAt: null,
    trends: null, events: [], detail: null,
};

// ---- cards ----

function stepper(steps, owner) {
    if (!steps?.length) {
        if (owner && owner.status !== "queued" && owner.status !== "in_progress") return "";
        return `<div class="steps">${empty("Waiting for its first step")}</div>`;
    }
    return `<div class="steps">${steps
        .map((step) => `<div class="step">${dot(step)}<span class="name">${esc(step.name)}</span>${running(step.started_at, step.status === "in_progress" ? null : step.completed_at || step.started_at)}</div>`)
        .join("")}</div>`;
}

function renderStable(stable, config) {
    const live = stable.live;
    const liveHtml = live
        ? `<div class="headline"><span class="mono">${esc(commitOfRelease(live.id))}</span><span class="title">${esc(live.notes?.[0] || live.id)}</span></div>
           <div class="meta"><span class="mono">${esc(live.id)}</span>${when(live.published_at, "since ")}${live.ship ? `<button type="button" class="linkish" data-run="${esc(live.ship.id)}">Ship ${esc(duration(live.ship.started_at, live.ship.completed_at))}</button>` : ""}</div>`
        : empty(config.feed ? "No release in the feed yet" : "The feed bucket is not bound to this Worker");

    let shipping = empty("Nothing shipping");
    if (stable.shipping) {
        shipping = `<div class="headline">${dot(stable.shipping)}<span class="title">${esc(stable.shipping.title || "Ship to stable")}</span></div>
            <div class="meta">${when(stable.shipping.started_at, "started ")}${running(stable.shipping.started_at, null)}<a href="#pipeline-title">See its steps</a></div>`;
    }

    const pending = stable.notShipped;
    let notShipped;
    if (!live) notShipped = empty("—");
    else if (pending.unknown) notShipped = empty("Known once GitHub has told this dashboard about a push, or with a GitHub token");
    else if (!pending.commits?.length) notShipped = empty("Everything on windows-perf is live");
    else {
        const more = pending.aheadBy - Math.min(pending.commits.length, 4);
        notShipped = `<div class="small muted mb-8">${number(pending.aheadBy)} commit${pending.aheadBy === 1 ? "" : "s"} on windows-perf ${pending.aheadBy === 1 ? "isn't" : "aren't"} live${more > 0 ? ` · ${number(more)} more not listed` : ""}</div>
            <div class="commits">${pending.commits
                .slice(0, 4)
                .map((commit) => `<div class="commit"><span class="mono faint">${link(commit.url, esc(short(commit.sha)))}</span><span class="title">${esc(commit.message)}</span></div>`)
                .join("")}</div>`;
    }

    const history = stable.history?.length
        ? `<div class="rows">${stable.history
              .slice(0, 5)
              .map(
                  (release) => `<button type="button" class="row" data-key="${esc(release.id)}" ${release.ship ? `data-run="${esc(release.ship.id)}"` : "disabled"}>
                <span class="mono">${esc(commitOfRelease(release.id))}</span>
                <span class="title pilled"><span class="text">${esc(release.notes?.[0] || release.id)}</span>${release.live ? '<span class="badge live">Live</span>' : ""}${release.in_feed ? "" : '<span class="badge">Pruned</span>'}</span>
                <span class="when">${when(release.published_at)}</span>
                <span class="took">${release.ship ? esc(duration(release.ship.started_at, release.ship.completed_at)) : ""}</span></button>`,
              )
              .join("")}</div>`
        : empty("No releases yet");

    setHtml(
        $("stable"),
        `<div class="card-head"><h3>Stable</h3><div class="sub small muted">Cloud feed · applies on Restart to update</div></div>
        <div class="part"><div class="label">Live now</div>${liveHtml}</div>
        <div class="part"><div class="label">Shipping</div>${shipping}</div>
        <div class="part"><div class="label">Not shipped yet</div>${notShipped}</div>
        <div class="part"><div class="label">History</div>${history}</div>`,
        { keyed: true },
    );
}

function renderDev(dev, config) {
    const current = dev.current;
    const head = dev.head;
    let headHtml;
    if (current) {
        headHtml = `<div class="headline">${dot(current)}<span class="mono">${esc(short(current.commit_sha))}</span><span class="title">${esc(current.title || "")}</span></div>
            <div class="meta">${badgeFor(current)}<span class="faint">${esc(runLabel(current))}</span>${when(current.created_at)}${running(current.started_at || current.created_at, current.status === "completed" || current.status === "lost" ? current.completed_at : null)}${link(current.html_url, "On GitHub")}</div>`;
    } else if (head) {
        headHtml = `<div class="headline"><span class="mono">${esc(short(head.sha))}</span><span class="title">${esc(head.message)}</span></div>`;
    } else {
        headHtml = empty(config.webhook || config.githubToken ? "No Fork CI run seen yet" : "Needs the GitHub webhook or token");
    }

    let jobs = empty("Nothing running");
    const pipelineRun = state.overview?.pipeline?.run;
    if (pipelineRun && (pipelineRun.status === "in_progress" || pipelineRun.status === "queued")) {
        jobs = `<div class="steps">${(pipelineRun.jobs || [])
            .map((job) => {
                const step = (job.steps || []).find((candidate) => candidate.status === "in_progress");
                const now = job.status === "in_progress" && step ? step.name : job.status === "queued" ? "Waiting for a runner" : "";
                return `<div class="step">${dot(job)}<span class="name">${esc(job.name)} ${now ? `<span class="now">· ${esc(now)}</span>` : ""}</span>${running(job.started_at, job.status === "in_progress" ? null : job.completed_at || job.started_at)}</div>`;
            })
            .join("")}</div><div class="small mt-10"><a href="#pipeline-title">See the pipeline</a></div>`;
    }

    const history = dev.history?.length
        ? `<div class="rows">${dev.history
              .slice(0, 5)
              .map(
                  (run) => `<button type="button" class="row" data-key="${esc(run.id)}" data-run="${esc(run.id)}">${dot(run)}<span class="title"><span class="faint">${esc(runLabel(run))}</span> ${esc(run.title || run.workflow || run.id)}</span>
                <span class="when">${when(run.created_at)}</span><span class="took">${esc(run.status === "completed" ? duration(run.started_at || run.created_at, run.completed_at) : "")}</span></button>`,
              )
              .join("")}</div>`
        : empty("No runs yet");

    setHtml(
        $("dev"),
        `<div class="card-head"><h3>Dev</h3><div class="sub small muted">${esc(dev.branch)} · Fork CI on every push</div></div>
        <div class="part"><div class="label">Head</div>${headHtml}</div>
        <div class="part"><div class="label">Running</div>${jobs}</div>
        <div class="part"><div class="label">History <a href="https://github.com/${esc(config.repository)}/actions/workflows/fork-ci.yml" target="_blank" rel="noopener noreferrer">All Fork CI runs</a></div>${history}</div>`,
        { keyed: true },
    );
}

const PC_STATE_TEXT = { idle: "Up to date", staging: "Installing an update", ready: "Update waiting", error: "Error" };

function renderPcs(pcs, live, config) {
    let body;
    if (!pcs.length) {
        body = empty(config.checkin ? "No PC has checked in yet. Oxide checks in while it runs, after each update check." : "Check-ins are off: FEED_TOKENS is not set on this Worker");
    } else {
        body = pcs
            .map((pc) => {
                const stale = Date.now() - Date.parse(pc.reported_at) > 60 * 60 * 1000;
                const behind = live && pc.current_id && pc.current_id !== live.id;
                const stateText = pc.state === "error" ? `Error: ${pc.error || "unknown"}` : PC_STATE_TEXT[pc.state] || "Unknown";
                return `<div class="pc">
                    <div class="pc-head"><span class="pc-name">${esc(pc.label)}</span>${when(pc.reported_at, "checked in ")}</div>
                    <div class="headline"><span class="mono">${esc(commitOfRelease(pc.current_id) || "—")}</span><span class="title muted">${esc(pc.current_id || "no release")}</span></div>
                    <div class="meta">
                        <span class="badge ${pc.state === "error" ? "bad" : pc.ready_id ? "warn" : "live"}">${esc(stateText)}</span>
                        ${pc.ready_id ? `<span>waiting: <span class="mono">${esc(commitOfRelease(pc.ready_id))}</span></span>` : ""}
                        ${behind && !pc.ready_id ? '<span class="badge warn">Behind the feed</span>' : ""}
                        ${stale ? '<span class="badge">Not heard from in an hour</span>' : ""}
                        ${pc.launcher_version ? `<span>launcher ${esc(pc.launcher_version)}</span>` : ""}
                        ${pc.cloud_feed === 0 ? '<span class="badge warn">No cloud feed</span>' : ""}
                    </div></div>`;
            })
            .join("");
    }
    setHtml(
        $("pcs"),
        `<div class="card-head"><h3>PCs</h3><div class="sub small muted">Installed copies of Oxide, named by their feed tokens</div></div>
        <div class="part">${body}</div>`,
    );
}

function testsHtml(tests, checked) {
    if (!tests || (!tests.ctest && !tests.web)) {
        const token = state.overview?.config.githubToken;
        return empty(checked ? "No test results in this job's log" : token ? "Read from the job's log once it finishes" : "Test results need the read-only GitHub token");
    }
    const parts = [];
    if (tests.ctest) {
        const c = tests.ctest;
        parts.push(`<div><div class="figure"><strong>${number(c.passed)}</strong><span class="muted">of ${number(c.total)} test groups passed</span></div>
            ${c.failedNames?.length ? `<ul class="fails">${c.failedNames.slice(0, 6).map((f) => `<li title="${esc(f.name)}">${esc(f.name)} (${esc(f.reason)})</li>`).join("")}</ul>` : ""}</div>`);
    }
    if (tests.web && tests.web.passed === null) {
        // ctest prints the page tests' totals only when one fails.
        parts.push(`<div><div class="figure"><strong>All</strong><span class="muted">page tests passed · their counts print only when one fails</span></div></div>`);
    } else if (tests.web) {
        const w = tests.web;
        const bad = w.failed + w.timedOut + w.crashed;
        parts.push(`<div><div class="figure"><strong>${number(w.passed)}</strong><span class="muted">page tests passed${bad ? ` · <span class="bad-text">${number(bad)} failed</span>` : ""} · ${number(w.skipped)} skipped</span></div>
            ${w.failedNames?.length ? `<ul class="fails">${w.failedNames.slice(0, 6).map((f) => `<li title="${esc(f.name)}">${esc(f.name)}</li>`).join("")}</ul>` : ""}</div>`);
    }
    if (tests.cache?.hitRate != null) {
        const c = tests.cache;
        const calls = c.calls ?? c.hits + c.misses;
        const uncacheable = c.uncacheable ? ` · <span class="bad-text">${number(c.uncacheable)} could not be cached</span>` : "";
        parts.push(`<div class="small muted">Compiler cache: ${esc(percent(c.hitRate))} of ${number(calls)} compiles answered${uncacheable}</div>`);
    }
    return `<div class="tests">${parts.join("")}</div>`;
}

function renderSources(overview) {
    const { config, github, feed } = overview;
    const rate = github.rate;
    setHtml(
        $("sources"),
        `<div class="source"><div class="label">Feed bucket</div><div class="value">${feed.stats ? `${number(feed.stats.releases)} releases · ${esc(bytes(feed.stats.bytes))}` : "—"}</div><div class="small muted">${feed.syncedAt ? when(feed.syncedAt, "read ") : "not read yet"}</div></div>
        <div class="source"><div class="label">GitHub webhook</div><div class="value">${config.webhook ? "Receiving" : "Not set up"}</div><div class="small muted">workflow runs, jobs and pushes</div></div>
        <div class="source"><div class="label">GitHub API</div><div class="value">${config.githubToken ? "Read-only token" : "No token"}</div><div class="small muted">${github.reconciledAt ? when(github.reconciledAt, "checked ") : "not checked yet"}${rate ? ` · ${number(rate.remaining)} requests left this hour` : ""}</div></div>
        <div class="source"><div class="label">Reporters</div><div class="value">${[config.ship ? "Ships" : null, config.checkin ? "Check-ins" : null].filter(Boolean).join(" · ") || "None"}</div><div class="small muted">ship.ps1 and Oxide's launcher</div></div>`,
    );

    const notices = [];
    if (!config.githubToken) notices.push("No GitHub token: steps while a job runs, test results, compiler-cache rates, backfill and \"not shipped yet\" from GitHub are off. See Fork/ops/README.md.");
    if (!config.webhook) notices.push("The GitHub webhook is not set up, so runs appear only when the reconcile reads them.");
    setHtml($("notices"), notices.map((message) => `<div class="notice">${esc(message)}</div>`).join(""));
}

// ---- pipeline ----

function timingText(run, layout, usual) {
    const finished = run.status === "completed" || run.status === "lost";
    if (finished) return `<span>${esc(STATUS_TEXT[statusOf(run)] || run.conclusion || "")} in ${esc(duration(run.created_at, run.completed_at))}</span>`;
    if (run.status === "queued" && !(run.jobs || []).length) return `<span>Queued ${running(run.created_at, null)}</span>`;
    const guess = estimate(layout, usual);
    const left = guess.known
        ? `<span>About ${esc(spanShort(guess.remaining) || "a minute")} left · usually done by ${esc(clock(guess.finishAt))}</span>`
        : `<span class="faint">No estimate yet: some of its jobs have not passed before</span>`;
    return `<span>Running ${running(run.started_at || run.created_at, null)}</span>${left}`;
}

function waitNotes(waited, waiting) {
    const notes = [];
    if (waited?.seconds) {
        notes.push(`Waited ${esc(spanShort(waited.seconds))} before starting${waited.forRun ? ` for <button type="button" class="linkish" data-run="${esc(waited.forRun.id)}">${esc(runLabel(waited.forRun) || "the run before")}</button>` : ""}: Fork CI runs one at a time.`);
    }
    for (const other of waiting || []) {
        notes.push(`<button type="button" class="linkish" data-run="${esc(other.id)}">${esc(runLabel(other) || "A newer run")}</button> ${esc(other.title ? `(${other.title})` : "")} waits for this run.`);
    }
    return notes.length ? `<div class="pipe-notes">${notes.map((note) => `<div class="pipe-note">${note}</div>`).join("")}</div>` : "";
}

function renderPipeline(overview) {
    const pipeline = overview.pipeline;
    const usual = overview.usual || {};
    let html;
    if (!pipeline) {
        html = `<div class="part">${empty("No Fork CI run seen yet. Runs show up here as soon as GitHub reports them.")}</div>`;
    } else {
        const run = pipeline.run;
        const { html: graph, layout } = graphHtml(run, { usual });
        html = `<div class="pipe-head">
                <div class="pipe-title">${dot(run)}<h3>${esc(run.title || run.workflow || "Fork CI")}</h3><span class="faint">${esc(runLabel(run))}</span></div>
                <div class="meta">${badgeFor(run)}${run.commit_sha ? `<span class="mono">${esc(short(run.commit_sha))}</span>` : ""}${run.branch ? `<span>${esc(run.branch)}</span>` : ""}${run.event ? `<span>${esc(run.event)}</span>` : ""}${when(run.created_at)}${timingText(run, layout, usual)}${link(run.html_url, "On GitHub")}</div>
            </div>
            ${waitNotes(pipeline.waited, pipeline.waiting)}
            ${run.graph ? "" : `<div class="pipe-note faint">${esc(run.graph === null ? "Its graph comes from the workflow file, once it has been read." : "Its workflow file could not be read as a graph; the jobs stand on their own.")}</div>`}
            <div class="pipe-graph">${graph}</div>
            ${overview.config.githubToken ? "" : `<div class="pipe-foot small faint">Without the GitHub token, a running job's steps show when it starts and ends, not as they go.</div>`}`;
    }
    setHtml($("pipeline"), html);

    const shipping = overview.stable.shipping;
    const shipCard = $("ship-pipeline");
    if (shipping) {
        const job = shipping.jobs?.[0];
        const { html: graph } = shipGraphHtml(shipping, job, { usual });
        shipCard.hidden = false;
        setHtml(
            shipCard,
            `<div class="pipe-head"><div class="pipe-title">${dot(shipping)}<h3>${esc(shipping.title || "Ship to stable")}</h3><span class="badge">Ship</span></div>
            <div class="meta">${when(shipping.started_at, "started ")}<span>Running ${running(shipping.started_at, null)}</span></div></div>
            <div class="pipe-graph">${graph}</div>`,
        );
    } else if (!shipCard.hidden) {
        shipCard.hidden = true;
        shipCard.innerHTML = "";
        // The next ship appears the way a section does the first time.
        forget(shipCard);
    }
}

// ---- trends ----

function testCell(row, os, kind, token) {
    const entry = row.platforms[os];
    const label = `${runLabel(row)} · ${osName(os)}`;
    if (!entry) return `<td class="na" data-tip="${esc(`${label}\nDidn't run`)}">·</td>`;
    const tests = entry.tests;
    if (!tests) {
        const why = entry.testsChecked ? "No test results in the log" : token ? "Not read yet" : "Needs the read-only GitHub token";
        return `<td class="na" data-tip="${esc(`${label}\n${why}`)}">–</td>`;
    }
    const failed = kind === "group" ? tests.groupsFailed : tests.pagesFailed;
    if (failed === null || failed === undefined) return `<td class="na" data-tip="${esc(`${label}\nNot in the log`)}">–</td>`;
    const detail = kind === "group"
        ? `${number(tests.groupsTotal - tests.groupsFailed)} of ${number(tests.groupsTotal)} test groups passed`
        : tests.pagesPassed === null ? "All page tests passed (their counts print only when one fails)" : `${number(tests.pagesPassed)} page tests passed, ${number(failed)} failed`;
    if (!failed) return `<td class="ok" data-tip="${esc(`${label}\n${detail}`)}"><span aria-hidden="true">✓</span><span class="sr-only">passed</span></td>`;
    return `<td class="bad" data-run="${esc(row.id)}" data-tip="${esc(`${label}\n${detail}`)}"><span aria-hidden="true">✕</span> ${number(failed)}<span class="sr-only"> failed</span></td>`;
}

function renderTrends(trends) {
    if (!trends) return;
    const token = trends.githubToken;
    const rows = trends.runs.slice(-20);
    const k = trends.kpis;

    const passedShare = k.passed.judged ? Math.round((k.passed.passed / k.passed.judged) * 100) : null;
    const strip = k.passed.strip.length
        ? `<div class="strip-dots">${k.passed.strip.map((entry) => `<button type="button" class="dot-button row" data-run="${esc(entry.id)}" title="${esc(`${runLabel(entry)} ${entry.passed ? "passed" : "failed"}`)}">${dot(null, entry.passed ? "success" : "failure")}</button>`).join("")}</div>`
        : "";
    const tiles = [
        statTile({
            label: "Passed",
            value: passedShare === null ? "—" : `${passedShare}%`,
            note: k.passed.judged ? `${number(k.passed.passed)} of ${number(k.passed.judged)} finished runs${k.passed.cancelled ? ` · ${number(k.passed.cancelled)} cancelled` : ""}` : "No finished run yet",
            extra: strip,
        }),
        statTile({
            label: "Typical run",
            value: k.typical.seconds ? esc(spanShort(k.typical.seconds)) : "—",
            note: k.typical.seconds ? "median of passed runs, push to done" : "Known after the first passed run",
            extra: sparkline(k.typical.spark.map((entry) => entry.seconds)),
        }),
        statTile({
            label: "Waiting",
            value: k.waiting.seconds !== null ? esc(spanShort(k.waiting.seconds) || "0s") : "—",
            note: `median wait before a run's first job${k.waiting.longest > 60 ? ` · longest ${esc(spanShort(k.waiting.longest))}` : ""} · runs go one at a time`,
        }),
        statTile({
            label: "Ships this week",
            value: number(k.ships.count),
            note: k.ships.seconds ? `median ${esc(spanShort(k.ships.seconds))} each` : "none passed this week",
        }),
    ];
    setHtml($("stats"), tiles.join(""));

    const totals = rows.flatMap((row) => Object.values(row.platforms).map((entry) => PHASES.reduce((sum, phase) => sum + (entry.phases[phase.key] || 0), 0)));
    const scale = niceScale(Math.max(0, ...totals));
    const failedLegend = `<span class="legend-item"><svg class="legend-mark" viewBox="-5 -5 10 10" aria-hidden="true"><path class="fail-mark-path" d="M-3.5 -3.5 L3.5 3.5 M3.5 -3.5 L-3.5 3.5"></path></svg>Failed</span>`;
    const timeCard = (os, title, machine) => {
        const has = rows.some((row) => row.platforms[os]);
        const table = tableView(
            ["Run", ...PHASES.map((phase) => phase.label), "In all", "Result"],
            rows.filter((row) => row.platforms[os]).map((row) => {
                const entry = row.platforms[os];
                const total = PHASES.reduce((sum, phase) => sum + (entry.phases[phase.key] || 0), 0);
                return [runLabel(row) || row.id, ...PHASES.map((phase) => span(entry.phases[phase.key]) || "—"), span(total) || "—", entry.testsFailed ? "tests failed" : entry.conclusion || "running"];
            }),
            `${title} run times`,
        );
        const scope = rows.length ? `the last ${rows.length} Fork CI run${rows.length === 1 ? "" : "s"}, oldest on the left` : "no Fork CI run yet";
        return `<article class="card"><div class="card-head"><h3>Time per run · ${esc(title)}</h3><div class="sub small muted">${esc(machine)} · ${esc(scope)}</div></div>
            <div class="part">${has ? `${legend(PHASES, failedLegend)}${stackedColumns(rows, os, scale)}${table}` : empty("No run on this platform yet")}</div></article>`;
    };
    setHtml($("time-charts"), SYSTEMS.map((system) => timeCard(system.key, system.name, system.runner)).join(""));

    const kinds = SYSTEMS.flatMap((system) => [
        [system.key, "group", `${system.name} · test groups`],
        [system.key, "page", `${system.name} · page tests`],
    ]);
    const grid = rows.length
        ? `<div class="table-scroll"><table class="history"><thead><tr><th scope="col"><span class="sr-only">Tests</span></th>${rows.map((row) => `<th scope="col">${esc(runLabel(row) || "·")}</th>`).join("")}</tr></thead>
            <tbody>${kinds.map(([os, kind, label]) => `<tr><th scope="row">${esc(label)}</th>${rows.map((row) => testCell(row, os, kind, token)).join("")}</tr>`).join("")}</tbody></table></div>`
        : empty("No run yet");
    const recurring = trends.recurring.length
        ? `<ul class="recurring">${trends.recurring
              .map((entry) => `<li><span class="mono">${esc(entry.name)}</span><span class="faint">${esc(` · ${osName(entry.os)} · ${entry.kind === "group" ? "test group" : "page test"}`)}</span><span class="count">failed in ${number(entry.runs.length)} of ${number(entry.of)} runs</span></li>`)
              .join("")}</ul>`
        : empty(token ? "No test failed in more than one run." : "Test results need the read-only GitHub token.");

    const cacheRows = rows.filter((row) => PLATFORM_SERIES.some((series) => row.platforms[series.key]?.cache));
    const cache = cacheRows.length
        ? `${legend(PLATFORM_SERIES)}${lineChart(rows, PLATFORM_SERIES, (row, os) => row.platforms[os]?.cache?.hitRate ?? null, { label: "Compiler cache hits" })}${tableView(
              ["Run", ...SYSTEMS.map((system) => `${system.name} hits`)],
              cacheRows.map((row) => [runLabel(row) || row.id, ...SYSTEMS.map((system) => percent(row.platforms[system.key]?.cache?.hitRate))]),
              "Compiler cache hits",
          )}`
        : empty(token ? "Read from each build's log once it finishes." : "Compiler-cache rates come from the build logs, which need the read-only GitHub token.");

    setHtml(
        $("test-charts"),
        `<article class="card"><div class="card-head"><h3>Tests</h3><div class="sub small muted">✓ all passed · ✕ how many failed · – no results</div></div>
            <div class="part">${grid}</div><div class="part"><div class="label">Failing more than once</div>${recurring}</div></article>
        <article class="card"><div class="card-head"><h3>Compiler cache</h3><div class="sub small muted">Share of compiles ccache answered; a cold cache is why a build takes an hour</div></div>
            <div class="part">${cache}</div></article>`,
    );
}

// ---- activity ----

const SOURCE_TEXT = { github: "GitHub", ship: "Ship", pc: "PC" };

function renderEvents(events) {
    if (!events.length) {
        setHtml($("activity"), `<div class="part">${empty("Nothing received yet. GitHub's deliveries, ships and PC check-ins appear here as they arrive.")}</div>`);
        return;
    }
    const list = events
        .map((event) => {
            const attributes = event.run_id ? ` data-run="${esc(event.run_id)}" tabindex="0" class="clickable"` : "";
            return `<li data-key="event-${esc(event.id)}"${attributes}>${when(event.at)}
                <span class="badge src-${esc(event.source)}">${esc(SOURCE_TEXT[event.source] || event.source)}</span><span class="activity-text">${esc(event.summary)}</span></li>`;
        })
        .join("");
    setHtml($("activity"), `<ol class="activity">${list}</ol>`, { keyed: true });
}

// ---- runs ----

function filters() {
    const form = new FormData($("filters"));
    const params = new URLSearchParams();
    for (const [key, value] of form) if (value) params.set(key, String(value).trim());
    return params;
}

function renderRuns() {
    let rows;
    if (!state.runs.length) {
        rows = `<tr class="skeleton-row"><td colspan="7" class="empty center">No runs match</td></tr>`;
    } else {
        rows = state.runs
            .map((run) => {
                const jobs = run.jobs || { total: 0, done: 0, failed: 0 };
                const source = run.source === "ship" ? "Ship" : run.workflow || "GitHub";
                return `<tr tabindex="0" data-key="${esc(run.id)}" data-run="${esc(run.id)}">
                    <td><span class="status-cell">${dot(run)}<span class="small">${esc(STATUS_TEXT[statusOf(run)] || "")}</span></span></td>
                    <td class="num">${esc(runLabel(run) || "—")}</td>
                    <td><div class="run-title">${esc(run.title || run.id)}</div><div class="run-sub"><span class="badge">${esc(source)}</span>${run.commit_sha ? `<span class="mono">${esc(short(run.commit_sha))}</span>` : ""}${run.release_id ? `<span class="mono">→ ${esc(run.release_id)}</span>` : ""}</div></td>
                    <td class="num">${esc(run.branch || "—")}</td>
                    <td class="num">${jobs.total ? `${jobs.done}/${jobs.total}${jobs.failed ? ` · <span class="bad-text">${jobs.failed} failed</span>` : ""}${jobs.testsFailed ? ` · <span class="bad-text">tests failed</span>` : ""}` : "—"}</td>
                    <td class="num">${run.status === "completed" || run.status === "lost" ? esc(duration(run.started_at || run.created_at, run.completed_at)) : running(run.started_at || run.created_at, null)}</td>
                    <td class="num">${when(run.created_at)}</td></tr>`;
            })
            .join("");
    }
    setHtml($("runs"), rows, { keyed: true });
    $("more").hidden = !state.more;
}

async function getJson(path) {
    const response = await fetch(path, { headers: { Accept: "application/json" } });
    if (response.status === 403) {
        const body = await response.json().catch(() => ({}));
        throw new Error(`Not signed in through Cloudflare Access${body.reason ? ` (${body.reason})` : ""}`);
    }
    if (!response.ok) throw new Error(`${path}: HTTP ${response.status}`);
    return response.json();
}

const RUNS_PAGE = 40;
let runsRequest = 0;

// Reads the runs table: the first page under the filters, or with `append` the page after the runs already there.
// A refresh keeps the older pages that were loaded.
async function loadRuns({ append = false } = {}) {
    const params = filters();
    const key = params.toString();
    const request = ++runsRequest;
    const newFilter = state.runsKey !== null && key !== state.runsKey;
    if (append && state.runs.length) params.set("before", state.runs[state.runs.length - 1].created_at);

    // An answer that takes a while shows as a skeleton: the whole table for a new filter, three rows below for older runs.
    const table = $("runs");
    const slow = setTimeout(() => {
        if (request !== runsRequest) return;
        if (append) table.insertAdjacentHTML("beforeend", skeletonRows(3, 7));
        else if (newFilter) setHtml(table, skeletonRows(5, 7));
    }, 150);
    let body;
    try {
        body = await getJson(`/api/runs?${params}`);
    } catch (error) {
        if (request === runsRequest) {
            for (const row of table.querySelectorAll(".skeleton-row")) row.remove();
            forget(table);
            renderRuns();
        }
        throw error;
    } finally {
        clearTimeout(slow);
    }
    if (request !== runsRequest) return;

    const known = new Set(body.runs.map((run) => run.id));
    if (append) {
        state.runs = state.runs.filter((run) => !known.has(run.id)).concat(body.runs);
        state.more = body.more;
    } else if (newFilter || state.runsKey === null || state.runs.length <= RUNS_PAGE) {
        state.runs = body.runs;
        state.more = body.more;
    } else {
        const oldest = body.runs[body.runs.length - 1]?.created_at;
        state.runs = body.runs.concat(state.runs.filter((run) => !known.has(run.id) && (!oldest || run.created_at < oldest)));
    }
    state.runsKey = key;
    // The skeleton rows that were put below the table are not in what setHtml remembers of it.
    if (table.querySelector(".skeleton-row")) forget(table);
    renderRuns();
}

// The Runs table with only one system's runs, scrolled to.
function showRunsOf(os) {
    for (const radio of $("filters").querySelectorAll('input[name="os"]')) radio.checked = radio.value === os;
    loadRuns().catch(() => {});
    $("runs-title").scrollIntoView({ block: "start" });
}

// ---- detail ----

const TIMELINE_LEGEND = [
    { label: "Steps", cls: "tl-key-done" },
    { label: "Running", cls: "tl-key-running" },
    { label: "Failed", cls: "tl-key-failed" },
];

const DRAWER_SKELETON = `<div class="drawer-skeleton">${bones("w-60", "w-40")}${bones("w-20", "h-150 w-100")}${bones("w-20", "h-14 w-90", "h-14 w-80", "h-14 w-90")}</div>`;

async function openRun(id, jobId = null, { quiet = false } = {}) {
    const dialog = $("detail");
    const content = $("detail-body");
    state.detail = { id, jobId };
    if (!quiet) {
        $("detail-title").textContent = "Run";
        forget(content);
        setHtml(content, DRAWER_SKELETON, { reveal: false });
    }
    openDialog(dialog);
    try {
        const run = await getJson(`/api/run/${encodeURIComponent(id)}`);
        if (state.detail?.id !== id) return;
        const usual = run.usual || {};
        $("detail-title").textContent = `${runLabel(run) ? `${runLabel(run)} · ` : ""}${run.title || run.id}`;
        const summary = run.summary || {};
        const ship = run.source === "ship";
        const { html: graph, layout } = ship ? shipGraphHtml(run, run.jobs?.[0], { usual }) : graphHtml(run, { usual, compact: true });
        const lanes = lanesOf(ship ? layoutGraph(null, run.jobs || []) : layout);
        const finished = run.status === "completed" || run.status === "lost";
        const guess = !finished && !ship ? estimate(layout, usual) : null;
        const scrollTop = dialog.scrollTop;
        const html = `
            <div class="meta mt-14">${badgeFor(run)}<span class="badge">${esc(ship ? "Ship to stable" : run.workflow || "GitHub")}</span>
                ${run.branch ? `<span>${esc(run.branch)}</span>` : ""}${run.commit_sha ? `<span class="mono">${esc(short(run.commit_sha))}</span>` : ""}
                ${when(run.created_at, "started ")}${running(run.started_at || run.created_at, finished ? run.completed_at : null)}
                ${guess?.known ? `<span>about ${esc(spanShort(guess.remaining) || "a minute")} left</span>` : ""}${link(run.html_url, "On GitHub")}</div>
            ${waitNotes(run.waited, [])}
            ${run.release_id ? `<p class="small">Published <span class="mono">${esc(run.release_id)}</span>${summary.where ? ` to ${esc(summary.where)}` : ""}.</p>` : ""}
            ${summary.error ? `<div class="notice error mt-12">${esc(summary.error)}</div>` : ""}
            ${summary.notes?.length ? `<div class="part notes-part"><div class="label">Notes</div><ul class="small notes-list">${summary.notes.map((note) => `<li>${esc(note)}</li>`).join("")}</ul></div>` : ""}
            <div class="block"><div class="label">${ship ? "Steps" : "Jobs"}</div>${graph}</div>
            <div class="block"><div class="label">Timeline</div>${legend(TIMELINE_LEGEND, '<span class="legend-item"><span class="swatch tl-key-wait"></span>Waiting for a runner</span>')}${timelineHtml(run, lanes, usual, Date.now(), run.waited)}</div>
            <div class="block"><div class="label">Where the time went</div>${longestStepsHtml(run, run.jobs || [])}</div>
            ${(run.jobs || [])
                .map(
                    (job) => `<div class="job${job.id === jobId ? " focus" : ""}" id="job-${esc(job.id)}"><div class="job-head">${dot(job)}<span class="name">${esc(job.name)}</span>${running(job.started_at, job.status === "in_progress" ? null : job.completed_at || job.started_at)}${link(job.html_url, "Log")}</div>
                    ${stepper(job.steps, job)}
                    ${job.tests || /build and test/i.test(job.name) ? testsHtml(job.tests, job.tests_checked) : ""}</div>`,
                )
                .join("") || empty("No jobs yet")}`;
        if (!setHtml(content, html, { reveal: false })) return;
        mountGraphs();
        if (quiet) {
            dialog.scrollTop = scrollTop;
        } else {
            play(content, "reveal");
            if (jobId) document.getElementById(`job-${jobId}`)?.scrollIntoView({ block: "start" });
        }
    } catch (error) {
        if (!quiet) setHtml(content, `<div class="notice error mt-14">Could not load this run: ${esc(error.message)}</div>`, { reveal: false });
    }
}

// ---- the picture viewer ----

// Marks a picture's box once its picture has loaded, or has failed to.
function settlePicture(image) {
    const box = image.closest(".shot, .viewer-picture");
    if (!box || !box.classList.contains("is-loading") || !image.complete || !image.getAttribute("src")) return;
    box.classList.remove("is-loading");
    box.classList.add(image.naturalWidth ? "is-loaded" : "is-failed");
}

function openViewer(os) {
    const view = proofView(state.overview, os);
    if (!view) return;
    const picture = $("viewer-picture");
    const image = $("viewer-image");
    $("viewer-title").textContent = view.title;
    $("viewer-note").textContent = view.note;
    forget($("viewer-facts"));
    setHtml($("viewer-facts"), view.facts, { reveal: false });
    image.alt = view.alt;
    if (image.getAttribute("src") !== view.url) {
        // The size is known before the picture is, so the viewer does not jump when it arrives.
        picture.classList.remove("is-loaded", "is-failed");
        picture.classList.add("is-loading");
        image.setAttribute("width", String(view.width));
        image.setAttribute("height", String(view.height));
        image.setAttribute("src", view.url);
    }
    openDialog($("viewer"));
}

// ---- refresh ----

function setChip(kind, message) {
    $("chip").className = `chip chip-${kind}`;
    $("chip-text").textContent = message;
}

function tick() {
    fillTimes();
    $("checked").textContent = state.checkedAt ? `Checked ${ago(new Date(state.checkedAt).toISOString())}` : "";
}

// Every second: running times, progress bars, and pictures that have arrived.
function tickRunning() {
    if (document.hidden) return;
    fillRunning();
    for (const image of document.querySelectorAll(".is-loading > img")) settlePicture(image);
}

async function loadOverview() {
    const overview = await getJson("/api/overview");
    state.overview = overview;
    state.seq = overview.seq;
    state.inFlight = overview.inFlight;
    renderStable(overview.stable, overview.config);
    renderDev(overview.dev, overview.config);
    renderPcs(overview.pcs, overview.stable.live, overview.config);
    renderPipeline(overview);
    renderDesktop(overview);
    renderSources(overview);
}

async function loadTrends() {
    state.trends = await getJson("/api/trends?limit=20");
    renderTrends(state.trends);
}

async function loadEvents() {
    state.events = (await getJson("/api/events?limit=40")).events;
    renderEvents(state.events);
}

function schedule() {
    clearTimeout(state.timer);
    if (document.hidden) return;
    const base = state.inFlight > 0 ? 5000 : 30000;
    const backoff = state.failures ? Math.min(60000, base * 2 ** state.failures) : base;
    const jitter = backoff * (0.8 + Math.random() * 0.4);
    state.timer = setTimeout(poll, jitter);
}

async function refreshAll() {
    await loadOverview();
    await Promise.all([loadRuns(), loadTrends(), loadEvents()]);
    mountGraphs();
    if (state.detail && $("detail").open) openRun(state.detail.id, state.detail.jobId, { quiet: true });
}

async function poll() {
    try {
        const body = await getJson(`/api/changes?since=${state.seq ?? 0}`);
        state.inFlight = body.inFlight;
        if (body.changed || state.seq === null) await refreshAll();
        state.failures = 0;
        state.checkedAt = Date.now();
        setChip(state.inFlight ? "live" : "ok", state.inFlight ? `Live · ${state.inFlight} in flight` : "Up to date");
    } catch {
        state.failures += 1;
        setChip("off", "Offline, retrying");
    }
    tick();
    schedule();
}

function onClick(event) {
    const element = event.target instanceof Element ? event.target : null;
    if (!element) return;
    const picture = element.closest("[data-proof]");
    if (picture) {
        openViewer(picture.dataset.proof);
        return;
    }
    const runsOf = element.closest("[data-runs-of]");
    if (runsOf) {
        showRunsOf(runsOf.dataset.runsOf);
        return;
    }
    const target = element.closest("[data-run]");
    if (!target || target.disabled) return;
    // A run opened from the picture viewer takes the viewer's place.
    if ($("viewer").open && $("viewer").contains(target)) $("viewer").close();
    openRun(target.dataset.run, target.dataset.job || null);
}

async function start() {
    initTooltips();
    document.body.addEventListener("click", onClick);
    document.body.addEventListener("keydown", (event) => {
        if (event.key === "Enter" && event.target instanceof Element && event.target.matches("tr[data-run], li[data-run]")) onClick(event);
    });
    wireDialog($("detail"), () => (state.detail = null));
    wireDialog($("viewer"));
    $("detail-close").addEventListener("click", () => closeDialog($("detail")));
    $("viewer-close").addEventListener("click", () => closeDialog($("viewer")));
    // NB: An image's load and error events do not bubble, so they are caught on their way down.
    for (const name of ["load", "error"]) {
        document.addEventListener(name, (event) => event.target instanceof HTMLImageElement && settlePicture(event.target), true);
    }
    let typing = null;
    const onFilter = () => {
        clearTimeout(typing);
        typing = setTimeout(() => loadRuns().catch(() => {}), 250);
    };
    $("filters").addEventListener("input", onFilter);
    $("filters").addEventListener("change", onFilter);
    $("filters").addEventListener("submit", (event) => event.preventDefault());
    $("more").addEventListener("click", () => loadRuns({ append: true }).catch(() => {}));
    document.addEventListener("visibilitychange", () => {
        if (!document.hidden) poll();
        else clearTimeout(state.timer);
    });
    setInterval(tick, 15000);
    setInterval(tickRunning, 1000);

    try {
        await refreshAll();
        state.checkedAt = Date.now();
        setChip(state.inFlight ? "live" : "ok", state.inFlight ? `Live · ${state.inFlight} in flight` : "Up to date");
    } catch (error) {
        setChip("off", "Offline");
        setHtml($("notices"), `<div class="notice error">${esc(error.message)}</div>`);
        state.failures = 1;
    }
    tick();
    schedule();
}

start();
