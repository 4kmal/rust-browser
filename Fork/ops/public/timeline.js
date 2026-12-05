// Where a run's time went: its jobs on one time axis (a Gantt chart), each job's steps as segments of its bar, the
// wait before each job as a dotted line, and the run's longest steps.

import { esc, seconds, span, spanShort } from "./format.js";

const WIDTH = 920;
const GUTTER = 200;
const RIGHT = 12;
const LANE = 30;
const TOP = 26;
const BAR = 14;
const TICKS = [60, 120, 300, 600, 900, 1800, 3600, 7200, 10800];

function shortened(text, characters) {
    return text.length > characters ? `${text.slice(0, Math.max(1, characters - 1))}…` : text;
}

function tickLabel(value) {
    if (value === 0) return "0";
    if (value < 3600) return `${Math.round(value / 60)}m`;
    const hours = Math.floor(value / 3600);
    const minutes = Math.round((value % 3600) / 60);
    return minutes ? `${hours}h ${String(minutes).padStart(2, "0")}m` : `${hours}h`;
}

function tip(lines) {
    return esc(lines.filter(Boolean).join("\n"));
}

// `lanes`: [{ name, job, readyAt }] in the graph's order; `usual` and `waited` from the API.
export function timelineHtml(run, lanes, usual = {}, now = Date.now(), waited = null) {
    const started = lanes.filter((lane) => lane.job?.started_at);
    if (!started.length) return `<div class="empty">The timeline starts with the first job.</div>`;
    const t0 = Math.min(Date.parse(run.created_at) || Infinity, ...lanes.map((lane) => Date.parse(lane.job?.created_at || lane.job?.started_at) || Infinity));
    const finished = run.status === "completed" || run.status === "lost";
    const ends = lanes.map((lane) => Date.parse(lane.job?.completed_at) || 0);
    const t1 = finished ? Math.max(Date.parse(run.completed_at) || 0, ...ends) : now;
    const total = Math.max(60, (t1 - t0) / 1000);
    const x = (time) => GUTTER + Math.max(0, Math.min(1, (time - t0) / 1000 / total)) * (WIDTH - GUTTER - RIGHT);
    const height = TOP + lanes.length * LANE + 8;

    const step = TICKS.find((candidate) => total / candidate <= 8) || 21600;
    let grid = "";
    for (let value = 0; value <= total + 1; value += step) {
        const position = x(t0 + value * 1000);
        grid += `<line class="tl-grid" x1="${position}" x2="${position}" y1="${TOP - 6}" y2="${height - 4}"></line><text class="tl-tick" x="${position}" y="${TOP - 10}" text-anchor="middle">${tickLabel(value)}</text>`;
    }

    let marks = "";
    lanes.forEach((lane, index) => {
        const y = TOP + index * LANE;
        const middle = y + LANE / 2;
        marks += `<text class="tl-name" x="0" y="${middle + 4}"><title>${esc(lane.name)}</title>${esc(shortened(lane.name, 30))}</text>`;
        const job = lane.job;
        if (!job) {
            marks += `<text class="tl-note" x="${GUTTER}" y="${middle + 4}">${esc(finished ? "Didn't run" : "Not started yet")}</text>`;
            return;
        }
        const jobUsual = usual[job.name] || {};
        const queuedFrom = Date.parse(lane.readyAt || job.created_at || run.created_at);
        const startAt = Date.parse(job.started_at);
        const waitEnd = Number.isNaN(startAt) ? now : startAt;
        if (!Number.isNaN(queuedFrom) && waitEnd - queuedFrom > 5000) {
            const waited = Math.round((waitEnd - queuedFrom) / 1000);
            marks += `<line class="tl-wait" x1="${x(queuedFrom)}" x2="${x(waitEnd)}" y1="${middle}" y2="${middle}" data-tip="${tip([`${lane.name}: waiting for a runner`, span(waited)])}"></line>`;
        }
        if (Number.isNaN(startAt)) return;
        const steps = (job.steps || []).filter((candidate) => candidate.started_at && candidate.status !== "queued");
        const segments = steps.length ? steps : [{ name: job.name, status: job.status, conclusion: job.conclusion, started_at: job.started_at, completed_at: job.completed_at }];
        segments.forEach((segment, segmentIndex) => {
            const from = Date.parse(segment.started_at);
            const to = segment.completed_at ? Date.parse(segment.completed_at) : segment.status === "in_progress" || job.status === "in_progress" ? now : from;
            if (Number.isNaN(from) || Number.isNaN(to)) return;
            const left = x(from);
            const width = Math.max(1.5, x(to) - left - 1);
            const took = Math.max(0, Math.round((to - from) / 1000));
            const kind = segment.status === "in_progress" ? "running" : ["failure", "timed_out", "cancelled"].includes(segment.conclusion) ? (segment.conclusion === "cancelled" ? "cancelled" : "failed") : segment.conclusion === "skipped" ? "skipped" : `done-${segmentIndex % 2}`;
            const typical = jobUsual.steps?.[segment.name];
            marks += `<rect class="tl-seg ${kind}" x="${left.toFixed(1)}" y="${middle - BAR / 2}" width="${width.toFixed(1)}" height="${BAR}" rx="2" data-tip="${tip([segment.name, `${span(took)}${segment.status === "in_progress" ? " so far" : ""}`, typical ? `usually ${span(typical)}` : "", lane.name])}"></rect>`;
            const label = `${segment.name} ${spanShort(took)}`;
            const fits = Math.floor((width - 8) / 6.4);
            if (fits >= 6) marks += `<text class="tl-label${kind === "running" ? " dark" : ""}" x="${(left + 4).toFixed(1)}" y="${middle + 4}">${esc(shortened(label, fits))}</text>`;
        });
    });

    // The run's own wait before its first job, behind the run before it (Fork CI runs one at a time).
    let wait = "";
    if (waited?.seconds) {
        const from = x(t0);
        const to = x(t0 + waited.seconds * 1000);
        const label = `Waited ${spanShort(waited.seconds)}${waited.forRun?.run_number ? ` for #${waited.forRun.run_number}` : ""}`;
        wait = `<rect class="tl-runwait" x="${from}" y="${TOP - 4}" width="${Math.max(2, to - from)}" height="${height - TOP}" data-tip="${tip([label, "Fork CI runs one at a time; a newer push waits for the run that is going"])}"></rect>`;
        if (to - from > 90) wait += `<text class="tl-note" x="${from + 6}" y="${height - 10}">${esc(label)}</text>`;
    }

    const nowLine = finished ? "" : `<line class="tl-now" x1="${x(now)}" x2="${x(now)}" y1="${TOP - 6}" y2="${height - 4}"></line>`;
    return `<div class="timeline-wrap"><svg class="timeline" viewBox="0 0 ${WIDTH} ${height}" role="img" aria-label="Timeline of the run's jobs and steps">${grid}${wait}${marks}${nowLine}</svg></div>`;
}

// The five longest steps of the run, with their share of the run's time; a list with a bar per row.
export function longestStepsHtml(run, jobs, now = Date.now()) {
    const finished = run.status === "completed" || run.status === "lost";
    const wall = seconds(run.created_at, finished ? run.completed_at : null, now);
    const steps = jobs
        .flatMap((job) =>
            (job.steps || []).map((step) => ({
                job: job.name,
                name: step.name,
                running: step.status === "in_progress",
                seconds: seconds(step.started_at, step.completed_at || (step.status === "in_progress" ? null : step.started_at), now),
            })),
        )
        .filter((step) => step.seconds)
        .sort((a, b) => b.seconds - a.seconds)
        .slice(0, 5);
    if (!steps.length) return `<div class="empty">No steps reported yet.</div>`;
    const longest = steps[0].seconds;
    return `<div class="meters">${steps
        .map((step) => {
            const width = ((step.seconds / longest) * 100).toFixed(1);
            const share = wall ? ` · ${Math.round((step.seconds / wall) * 100)}% of the run` : "";
            return `<div class="meter"><div class="meter-name"><span>${esc(step.name)}</span><span class="faint"> · ${esc(step.job)}</span></div>
                <svg class="meter-bar" viewBox="0 0 100 6" preserveAspectRatio="none" aria-hidden="true"><rect class="meter-track" width="100" height="6" rx="3"></rect><rect class="meter-fill${step.running ? " running" : ""}" width="${width}" height="6" rx="3"></rect></svg>
                <div class="meter-figure">${esc(span(step.seconds))}${step.running ? " so far" : ""}<span class="faint">${esc(share)}</span></div></div>`;
        })
        .join("")}</div>`;
}

// The lanes of a run's timeline, in its graph's order, with when each job could have started: when the last job it
// waits for ended, so that its dotted line is its wait for a runner.
export function lanesOf(layout) {
    const ordered = layout.nodes.slice().sort((a, b) => a.row - b.row || a.col - b.col);
    const byKey = new Map(layout.nodes.map((node) => [node.key, node]));
    const lanes = [];
    for (const node of ordered) {
        const parentEnds = node.needs.map((key) => byKey.get(key)?.jobs[0]?.completed_at).filter(Boolean).sort();
        const readyAt = node.needs.length && parentEnds.length === node.needs.length ? parentEnds[parentEnds.length - 1] : null;
        if (!node.jobs.length) lanes.push({ name: node.name, job: null, readyAt });
        for (const job of node.jobs) lanes.push({ name: node.jobs.length > 1 ? job.name : node.name, job, readyAt: readyAt || job.created_at || null });
    }
    return lanes;
}
