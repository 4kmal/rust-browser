// The run graph: a run's jobs as boxes, one column per level of `needs:`, joined by links, the way GitHub draws a run.
// The graph comes from the workflow file (src/workflow.js); a job GitHub has not made yet still gets its box.
//
// layoutGraph() and estimate() are pure, and tested (test/graph.test.mjs); the rest draws.

import { STATUS_TEXT, dot, esc, running, seconds, spanShort, statusOf } from "./format.js";

const MAX_COLUMNS = 6;
const MAX_ROWS = 12;

function escapeRegex(text) {
    return text.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

// A node's name with ${{ … }} in it matches any job name with something in their place.
function namePattern(name) {
    if (!name.includes("${{")) return null;
    return new RegExp(`^${name.split(/\$\{\{.*?\}\}/).map(escapeRegex).join(".+")}$`);
}

// Places the run's jobs on the graph. Answers { nodes: [{ key, name, needs, jobs, col, row }], columns, rows }.
// A job that matches no node gets a node of its own in the first column; without a graph, every job does.
export function layoutGraph(graph, jobs) {
    const nodes = (Array.isArray(graph) ? graph : [])
        .filter((entry) => entry && typeof entry.key === "string")
        .map((entry, order) => ({ key: entry.key, name: entry.name || entry.key, needs: Array.isArray(entry.needs) ? entry.needs : [], order, jobs: [] }));
    const byKey = new Map(nodes.map((node) => [node.key, node]));
    const patterns = nodes.map((node) => ({ node, pattern: namePattern(node.name) }));
    for (const job of jobs || []) {
        const name = job.name || "";
        const node =
            nodes.find((candidate) => candidate.name === name) ||
            byKey.get(name) ||
            patterns.find((candidate) => candidate.pattern?.test(name))?.node ||
            nodes.find((candidate) => name.startsWith(`${candidate.name} (`));
        if (node) node.jobs.push(job);
        else {
            const own = { key: `job:${job.id}`, name, needs: [], order: nodes.length, jobs: [job] };
            nodes.push(own);
            byKey.set(own.key, own);
        }
    }
    for (const node of nodes) node.needs = node.needs.filter((key) => byKey.has(key) && key !== node.key);

    const level = new Map();
    const depth = (node, path) => {
        if (level.has(node.key)) return level.get(node.key);
        if (path.has(node.key)) return 0; // a cycle: the file is wrong, the page is not
        path.add(node.key);
        const parents = node.needs.map((key) => byKey.get(key));
        const value = parents.length ? Math.min(MAX_COLUMNS - 1, 1 + Math.max(...parents.map((parent) => depth(parent, path)))) : 0;
        path.delete(node.key);
        level.set(node.key, value);
        return value;
    };
    for (const node of nodes) depth(node, new Set());

    const columns = nodes.length ? Math.max(...nodes.map((node) => level.get(node.key))) + 1 : 0;
    const hasChildren = (node) => nodes.some((other) => other.needs.includes(node.key));
    const preferredRow = (node) => (node.needs.length ? Math.min(...node.needs.map((key) => byKey.get(key).row ?? 0)) : 0);
    for (let column = 0; column < columns; column++) {
        const taken = new Set();
        const inColumn = nodes.filter((node) => level.get(node.key) === column);
        // Chains first, so that a job sits beside what it waits for; then the file's order.
        if (column === 0) inColumn.sort((a, b) => Number(hasChildren(b)) - Number(hasChildren(a)) || a.order - b.order);
        else inColumn.sort((a, b) => preferredRow(a) - preferredRow(b) || a.order - b.order);
        for (const node of inColumn) {
            let row = column === 0 ? 0 : preferredRow(node);
            while (taken.has(row)) row += 1;
            taken.add(row);
            node.col = column;
            node.row = row;
        }
    }
    const rows = nodes.length ? Math.max(...nodes.map((node) => node.row)) + 1 : 0;
    return { nodes, columns, rows };
}

function usualSeconds(usual, node, job) {
    return usual?.[job?.name]?.seconds ?? usual?.[node.name]?.seconds ?? null;
}

// When the run should end, from how long each job usually takes, along the graph. Answers { known, finishAt,
// remaining } with times in milliseconds and seconds; `known` is false when a job has no usual time yet.
export function estimate(layout, usual, now = Date.now()) {
    const finish = new Map();
    let known = true;
    const ordered = layout.nodes.slice().sort((a, b) => a.col - b.col || a.row - b.row);
    for (const node of ordered) {
        const job = node.jobs[0];
        const typical = usualSeconds(usual, node, job);
        if (job?.status === "completed" || job?.status === "lost") {
            finish.set(node.key, Date.parse(job.completed_at) || now);
            continue;
        }
        if (job?.status === "in_progress" && job.started_at) {
            if (typical === null) known = false;
            finish.set(node.key, Math.max(now, Date.parse(job.started_at) + (typical ?? 0) * 1000));
            continue;
        }
        const ready = Math.max(now, ...node.needs.map((key) => finish.get(key) ?? now));
        if (typical === null) known = false;
        finish.set(node.key, ready + (typical ?? 0) * 1000);
    }
    const finishAt = Math.max(now, ...finish.values());
    return { known, finishAt, remaining: Math.round((finishAt - now) / 1000) };
}

// ---- drawing ----

function worst(jobs) {
    const order = ["failure", "timed_out", "lost", "tests_failed", "in_progress", "queued", "cancelled", "skipped", "success"];
    return jobs.map((job) => statusOf(job)).sort((a, b) => order.indexOf(a) - order.indexOf(b))[0];
}

function stepNow(job) {
    return (job.steps || []).find((step) => step.status === "in_progress") || null;
}

function failedTests(tests) {
    if (!tests) return "";
    const parts = [];
    if (tests.ctest?.failed) parts.push(`${tests.ctest.failed} test group${tests.ctest.failed === 1 ? "" : "s"} failed`);
    const pages = tests.web ? tests.web.failed + tests.web.timedOut + tests.web.crashed : 0;
    if (pages) parts.push(`${pages} page test${pages === 1 ? "" : "s"} failed`);
    return parts.join(" · ");
}

function progressBar(job, typical, now) {
    if (!job.started_at || !typical) return "";
    const elapsed = seconds(job.started_at, null, now) ?? 0;
    const width = Math.min(100, (elapsed / typical) * 100).toFixed(1);
    return `<svg class="gbar" viewBox="0 0 100 4" preserveAspectRatio="none" aria-hidden="true"><rect class="gbar-track" width="100" height="4" rx="2"></rect><rect class="gbar-fill${elapsed > typical ? " over" : ""}" width="${width}" height="4" rx="2" data-bar-since="${esc(job.started_at)}" data-bar-typical="${typical}"></rect></svg>`;
}

function nodeHtml(node, layout, { run, usual, now, ...options }) {
    const placement = `gc-${node.col + 1} gr-${Math.min(node.row, MAX_ROWS - 1) + 1}`;
    const needs = esc(node.needs.join(" "));
    const job = node.jobs[0];
    if (!job) {
        const parents = node.needs.map((key) => layout.nodes.find((other) => other.key === key)).filter(Boolean);
        const finished = run.status === "completed" || run.status === "lost";
        const blocking = parents.filter((parent) => !parent.jobs.length || parent.jobs.some((parentJob) => parentJob.status !== "completed"));
        const sub = finished
            ? "Didn't run"
            : blocking.length
              ? `Waits for ${blocking.map((parent) => parent.name).join(", ")}`
              : parents.length
                ? "Starting"
                : "Not started yet";
        const status = finished ? "skipped" : "waiting";
        return `<div class="gnode ${placement} is-${status}" data-key="${esc(node.key)}" data-needs="${needs}" data-status="${status}">
            <span class="gnode-head">${dot(null, finished ? "skipped" : "queued")}<span class="gname">${esc(node.name)}</span></span>
            <span class="gnode-sub">${esc(sub)}</span></div>`;
    }

    const status = node.jobs.length > 1 ? worst(node.jobs) : statusOf(job);
    const typical = usualSeconds(usual, node, job);
    const tip = [node.name];
    let sub;
    let bar = "";
    if (job.status === "in_progress") {
        const step = stepNow(job);
        const elapsed = seconds(job.started_at, null, now) ?? 0;
        const stepTypical = step ? usual?.[job.name]?.steps?.[step.name] ?? null : null;
        if (step) {
            const stepElapsed = seconds(step.started_at, null, now) ?? 0;
            const stepUsual = stepTypical ? (stepElapsed > stepTypical ? ` · longer than its usual ${spanShort(stepTypical)}` : ` · usually ${spanShort(stepTypical)}`) : "";
            sub = `${esc(step.name)} · ${running(step.started_at, null)}<span class="faint">${esc(stepUsual)}</span>`;
        } else {
            sub = "Running";
        }
        bar = progressBar(job, typical, now);
        tip.push(`Running ${spanShort(elapsed)}${typical ? ` of a usual ${spanShort(typical)}${elapsed > typical ? ": longer than usual" : `, about ${spanShort(typical - elapsed) || "a minute"} left`}` : ""}`);
        if (step) tip.push(`Now: ${step.name}${stepTypical ? ` (usually ${spanShort(stepTypical)})` : ""}`);
        const steps = job.steps || [];
        if (steps.length) tip.push(`${steps.filter((entry) => entry.status === "completed").length} of ${steps.length} steps done`);
    } else if (job.status === "queued") {
        sub = options.ship ? "Next" : `Waiting for a runner · ${running(job.created_at || job.started_at || run.created_at, null)}`;
        if (!options.ship) tip.push("GitHub has made the job; it waits for a free runner");
    } else {
        const failed = failedTests(job.tests);
        sub = esc(failed || STATUS_TEXT[status] || status);
        const took = seconds(job.started_at, job.completed_at);
        if (typical && took !== null && status === "success" && took > typical * 1.25 && took - typical > 120) sub += `<span class="faint"> · usually ${esc(spanShort(typical))}</span>`;
        if (took !== null) tip.push(`${STATUS_TEXT[status] || status} in ${spanShort(took)}${typical ? ` (usually ${spanShort(typical)})` : ""}`);
        if (failed) tip.push(failed);
    }
    if (job.created_at && job.started_at) {
        const waited = seconds(job.created_at, job.started_at);
        if (waited >= 30) tip.push(`Waited ${spanShort(waited)} for a runner`);
    }
    tip.push(options.ship ? "Click for the ship's steps" : "Click for its steps and timeline");
    const count = node.jobs.length > 1 ? `<span class="badge">${node.jobs.length} jobs</span>` : "";
    return `<button type="button" class="gnode ${placement} is-${esc(status)}" data-run="${esc(run.id)}" data-job="${esc(job.id)}" data-key="${esc(node.key)}" data-needs="${needs}" data-status="${esc(status)}" data-tip="${esc(tip.join("\n"))}">
        <span class="gnode-head">${dot(null, status)}<span class="gname">${esc(node.name)}</span>${count}${running(job.started_at, job.status === "completed" || job.status === "lost" ? job.completed_at || job.started_at : null)}</span>
        <span class="gnode-sub">${sub}</span>${bar}</button>`;
}

// The graph of `run` (with its `jobs` and `graph`), as HTML; mountGraphs() draws its links once it is in the page.
export function graphHtml(run, { usual = {}, compact = false, now = Date.now(), graph = run.graph, jobs = run.jobs, ship = false } = {}) {
    const layout = layoutGraph(graph, jobs || []);
    if (!layout.nodes.length) return { html: `<div class="empty">${ship ? "No step reported yet" : "No jobs yet"}</div>`, layout };
    const columns = Math.min(layout.columns, MAX_COLUMNS);
    const nodes = layout.nodes.map((node) => nodeHtml(node, layout, { run, usual, now, ship })).join("");
    const html = `<div class="graph-scroll"><div class="graph cols-${columns}${compact ? " compact" : ""}" data-graph>${nodes}<svg class="graph-links" width="0" height="0" aria-hidden="true"></svg></div></div>`;
    return { html, layout };
}

// A ship's steps as a chain of boxes.
export function shipGraphHtml(run, job, options = {}) {
    const steps = (job?.steps || []).map((step, index) => ({ ...step, id: `${job.id}-s${index}`, key: `s${index}` }));
    const graph = steps.map((step, index) => ({ key: step.key, name: step.name, needs: index ? [steps[index - 1].key] : [] }));
    // A step's usual time is kept under the ship's job, by the step's name.
    const usual = Object.fromEntries(Object.entries(options.usual?.[job?.name]?.steps || {}).map(([name, value]) => [name, { seconds: value }]));
    return graphHtml(run, { ...options, usual, graph, jobs: steps, compact: true, ship: true });
}

function linkState(parent, child) {
    if (child === "in_progress" || child === "queued" || (child === "waiting" && parent === "in_progress")) return "active";
    if (["failure", "timed_out", "lost", "tests_failed"].includes(parent)) return "bad";
    if (parent === "success") return "done";
    return "";
}

function drawLinks(graph) {
    const svg = graph.querySelector(".graph-links");
    if (!svg) return;
    const boxes = new Map([...graph.querySelectorAll(".gnode")].map((box) => [box.dataset.key, box]));
    // NB: The graph's own box, not its scroll size, which would count the link layer itself.
    const width = graph.offsetWidth;
    const height = graph.offsetHeight;
    svg.setAttribute("width", String(width));
    svg.setAttribute("height", String(height));
    svg.setAttribute("viewBox", `0 0 ${width} ${height}`);
    let paths = "";
    for (const box of boxes.values()) {
        for (const need of (box.dataset.needs || "").split(" ").filter(Boolean)) {
            const from = boxes.get(need);
            if (!from) continue;
            const x1 = from.offsetLeft + from.offsetWidth;
            const y1 = from.offsetTop + from.offsetHeight / 2;
            const x2 = box.offsetLeft;
            const y2 = box.offsetTop + box.offsetHeight / 2;
            const bend = Math.max(16, (x2 - x1) / 2);
            const state = linkState(from.dataset.status, box.dataset.status);
            paths += `<path class="link ${state}" d="M${x1} ${y1} C${x1 + bend} ${y1}, ${x2 - bend} ${y2}, ${x2} ${y2}"></path>`;
            paths += `<circle class="link-end ${state}" cx="${x1}" cy="${y1}" r="3.5"></circle><circle class="link-end ${state}" cx="${x2}" cy="${y2}" r="3.5"></circle>`;
        }
    }
    svg.innerHTML = paths;
}

let observer = null;

// Draws the links of every graph in the page, and again whenever one changes size.
export function mountGraphs() {
    const graphs = [...document.querySelectorAll("[data-graph]")];
    if (!observer && "ResizeObserver" in window) observer = new ResizeObserver((entries) => entries.forEach((entry) => drawLinks(entry.target)));
    observer?.disconnect();
    for (const graph of graphs) {
        drawLinks(graph);
        observer?.observe(graph);
    }
}

// Moves the progress bars of running jobs on; called every second.
export function tickBars(now = Date.now()) {
    for (const bar of document.querySelectorAll("[data-bar-since]")) {
        const typical = Number(bar.dataset.barTypical);
        const elapsed = seconds(bar.dataset.barSince, null, now) ?? 0;
        if (!typical) continue;
        bar.setAttribute("width", Math.min(100, (elapsed / typical) * 100).toFixed(1));
        bar.classList.toggle("over", elapsed > typical);
    }
}
