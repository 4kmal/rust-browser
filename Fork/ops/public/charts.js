// The Trends section's charts, drawn as SVG with no library: stacked columns, a line chart, stat tiles with a
// sparkline or a strip of results, a legend, a table view of every chart, and one tooltip for everything with a
// data-tip. Colours follow the dataviz skill: the phases and platforms take categorical slots that pass its validator
// on this page's background; green, red and amber stay for status, always with an icon or a label.

import { esc, span } from "./format.js";

export const PHASES = [
    { key: "libraries", label: "Libraries", cls: "ph-libraries" },
    { key: "build", label: "Build", cls: "ph-build" },
    { key: "tests", label: "Tests", cls: "ph-tests" },
    { key: "other", label: "Setup and caches", cls: "ph-other" },
];

// NB: A system keeps its colour whichever of them a chart shows.
export const PLATFORM_SERIES = [
    { key: "windows", label: "Windows", cls: "se-windows" },
    { key: "macos", label: "macOS", cls: "se-macos" },
    { key: "linux", label: "Linux", cls: "se-linux" },
];

// ---- tooltip ----

let tipElement = null;

function placeTip(x, y) {
    const box = tipElement.getBoundingClientRect();
    const left = Math.min(window.innerWidth - box.width - 8, Math.max(8, x + 14));
    const top = y + 16 + box.height > window.innerHeight ? y - box.height - 12 : y + 16;
    // NB: The page's policy allows no inline style attributes; setting CSSOM properties from script is not one.
    tipElement.style.left = `${left}px`;
    tipElement.style.top = `${Math.max(8, top)}px`;
}

function showTip(target, x, y) {
    const lines = (target.getAttribute("data-tip") || "").split("\n").filter(Boolean);
    if (!lines.length) return;
    // An open modal dialog sits above the rest of the page, so the tooltip goes inside it when the target is there.
    const host = target.closest("dialog") || document.body;
    if (tipElement.parentElement !== host) host.append(tipElement);
    tipElement.innerHTML = `<strong>${esc(lines[0])}</strong>${lines.slice(1).map((line) => `<div>${esc(line)}</div>`).join("")}`;
    tipElement.hidden = false;
    placeTip(x, y);
}

export function initTooltips() {
    if (tipElement) return;
    tipElement = document.createElement("div");
    tipElement.className = "tip";
    tipElement.setAttribute("role", "tooltip");
    tipElement.hidden = true;
    document.body.append(tipElement);
    document.addEventListener("pointermove", (event) => {
        const target = event.target instanceof Element ? event.target.closest("[data-tip]") : null;
        if (target) showTip(target, event.clientX, event.clientY);
        else tipElement.hidden = true;
    });
    document.addEventListener("focusin", (event) => {
        const target = event.target instanceof Element ? event.target.closest("[data-tip]") : null;
        if (!target) return;
        const box = target.getBoundingClientRect();
        showTip(target, box.left + box.width / 2, box.bottom);
    });
    document.addEventListener("focusout", () => (tipElement.hidden = true));
    document.addEventListener("scroll", () => (tipElement.hidden = true), { passive: true });
}

// ---- pieces ----

export function legend(items, extra = "") {
    return `<div class="legend">${items.map((item) => `<span class="legend-item"><span class="swatch ${item.cls}"></span>${esc(item.label)}</span>`).join("")}${extra}</div>`;
}

export function tableView(headers, rows, caption) {
    return `<details class="as-table"><summary>Show as table</summary><div class="table-scroll"><table class="data"><caption class="sr-only">${esc(caption)}</caption>
        <thead><tr>${headers.map((header) => `<th>${esc(header)}</th>`).join("")}</tr></thead>
        <tbody>${rows.map((row) => `<tr>${row.map((cell) => `<td>${esc(cell)}</td>`).join("")}</tr>`).join("")}</tbody></table></div></details>`;
}

// A round number of seconds to end an axis on, and the step of its gridlines.
export function niceScale(max) {
    const steps = [300, 600, 900, 1800, 3600, 5400, 7200, 10800, 14400, 21600];
    const target = Math.max(60, max) / 4;
    const step = steps.find((candidate) => candidate >= target) || 21600;
    return { max: Math.ceil(Math.max(60, max) / step) * step, step };
}

function axisLabel(value) {
    if (value === 0) return "0";
    if (value < 3600) return `${Math.round(value / 60)}m`;
    return value % 3600 ? `${Math.floor(value / 3600)}h${String(Math.round((value % 3600) / 60)).padStart(2, "0")}` : `${value / 3600}h`;
}

// A bar's top with its 4px rounded end, anchored to the baseline.
function columnTop(x, y, width, height) {
    const r = Math.min(4, width / 2, height);
    return `<path d="M${x} ${y + height} V${y + r} Q${x} ${y} ${x + r} ${y} H${x + width - r} Q${x + width} ${y} ${x + width} ${y + r} V${y + height} Z"`;
}

// One platform's run times: a column per run, stacked by phase, on a scale shared with the other platform's chart.
export function stackedColumns(rows, os, scale, { height = 190 } = {}) {
    const width = 560;
    const left = 40;
    const right = 8;
    const top = 10;
    const bottom = 34;
    const plotHeight = height - top - bottom;
    const band = (width - left - right) / Math.max(rows.length, 1);
    const columnWidth = Math.max(4, Math.min(22, band * 0.62));
    const y = (value) => top + plotHeight - (value / scale.max) * plotHeight;
    const labelEvery = band >= 26 ? 1 : band >= 13 ? 2 : 5;

    let grid = "";
    for (let value = 0; value <= scale.max; value += scale.step) {
        grid += `<line class="ch-grid${value === 0 ? " base" : ""}" x1="${left}" x2="${width - right}" y1="${y(value)}" y2="${y(value)}"></line><text class="ch-axis" x="${left - 6}" y="${y(value) + 4}" text-anchor="end">${axisLabel(value)}</text>`;
    }

    let marks = "";
    rows.forEach((row, index) => {
        const center = left + band * index + band / 2;
        const x = center - columnWidth / 2;
        const entry = row.platforms[os];
        if (index % labelEvery === 0 || index === rows.length - 1) {
            marks += `<text class="ch-axis" x="${center}" y="${height - bottom + 16}" text-anchor="middle">${row.run_number ? `#${row.run_number}` : ""}</text>`;
        }
        if (!entry) return;
        const segments = PHASES.map((phase) => ({ ...phase, value: entry.phases[phase.key] || 0 })).filter((segment) => segment.value > 0);
        const total = segments.reduce((sum, segment) => sum + segment.value, 0);
        let base = 0;
        segments.forEach((segment, segmentIndex) => {
            const y0 = y(base);
            const y1 = y(base + segment.value);
            // A 2px gap of the surface between segments.
            const segmentHeight = Math.max(0, y0 - y1 - (segmentIndex ? 2 : 0));
            if (segmentHeight > 0) {
                marks += segmentIndex === segments.length - 1
                    ? `${columnTop(x, y1, columnWidth, segmentHeight)} class="${segment.cls}"></path>`
                    : `<rect class="${segment.cls}" x="${x}" y="${y1}" width="${columnWidth}" height="${segmentHeight}"></rect>`;
            }
            base += segment.value;
        });
        const failed = ["failure", "timed_out"].includes(entry.conclusion) || entry.testsFailed;
        if (failed) {
            const markY = height - bottom + 24;
            marks += `<g class="fail-mark" transform="translate(${center} ${markY})"><path d="M-3.5 -3.5 L3.5 3.5 M3.5 -3.5 L-3.5 3.5"></path></g>`;
        }
        const tipLines = [
            `${row.run_number ? `#${row.run_number} · ` : ""}${row.title || ""}`,
            total ? `${span(total)} in all` : "Not finished",
            ...PHASES.filter((phase) => entry.phases[phase.key]).map((phase) => `${phase.label}: ${span(entry.phases[phase.key])}`),
            failed ? (entry.testsFailed ? "Tests failed" : `Job ${entry.conclusion}`) : "",
        ].filter(Boolean);
        marks += `<rect class="ch-hit" x="${center - band / 2}" y="${top}" width="${band}" height="${plotHeight + 30}" data-run="${esc(row.id)}" data-tip="${esc(tipLines.join("\n"))}"></rect>`;
    });

    return `<svg class="chart" viewBox="0 0 ${width} ${height}" role="img" aria-label="${esc(`Time per Fork CI run on ${os}, by phase`)}">${grid}${marks}</svg>`;
}

// Lines of a percentage over runs, one per series, labelled at their last point.
export function lineChart(rows, series, valueOf, { height = 170, label = "" } = {}) {
    const width = 560;
    const left = 40;
    const right = 92;
    const top = 12;
    const bottom = 26;
    const plotHeight = height - top - bottom;
    const band = (width - left - right) / Math.max(rows.length, 1);
    const x = (index) => left + band * index + band / 2;
    const y = (value) => top + plotHeight - (value / 100) * plotHeight;
    const labelEvery = band >= 26 ? 1 : band >= 13 ? 2 : 5;

    let grid = "";
    for (const value of [0, 25, 50, 75, 100]) {
        grid += `<line class="ch-grid${value === 0 ? " base" : ""}" x1="${left}" x2="${width - right}" y1="${y(value)}" y2="${y(value)}"></line><text class="ch-axis" x="${left - 6}" y="${y(value) + 4}" text-anchor="end">${value}%</text>`;
    }
    rows.forEach((row, index) => {
        if (index % labelEvery === 0 || index === rows.length - 1) grid += `<text class="ch-axis" x="${x(index)}" y="${height - 8}" text-anchor="middle">${row.run_number ? `#${row.run_number}` : ""}</text>`;
    });

    let marks = "";
    const labels = [];
    for (const item of series) {
        const points = rows.map((row, index) => ({ row, index, value: valueOf(row, item.key) }));
        // A line is broken where a run has no figure.
        let path = "";
        let pen = false;
        for (const point of points) {
            if (typeof point.value !== "number") {
                pen = false;
                continue;
            }
            path += `${pen ? "L" : "M"}${x(point.index).toFixed(1)} ${y(point.value).toFixed(1)} `;
            pen = true;
        }
        if (path) marks += `<path class="ch-line ${item.cls}" d="${path.trim()}"></path>`;
        for (const point of points) {
            if (typeof point.value !== "number") continue;
            marks += `<circle class="ch-dot ${item.cls}" cx="${x(point.index)}" cy="${y(point.value)}" r="4"></circle>`;
            marks += `<circle class="ch-hit" cx="${x(point.index)}" cy="${y(point.value)}" r="11" data-run="${esc(point.row.id)}" data-tip="${esc(`${item.label} · #${point.row.run_number ?? ""}\n${label}: ${point.value}%`)}"></circle>`;
        }
        const last = points.filter((point) => typeof point.value === "number").pop();
        if (last) labels.push({ y: y(last.value), x: x(last.index), text: `${item.label} ${Math.round(last.value)}%` });
    }
    // Direct labels at the last points, moved apart when they would overlap.
    labels.sort((a, b) => a.y - b.y);
    for (let index = 1; index < labels.length; index++) if (labels[index].y - labels[index - 1].y < 14) labels[index].y = labels[index - 1].y + 14;
    for (const item of labels) marks += `<text class="ch-label" x="${item.x + 10}" y="${item.y + 4}">${esc(item.text)}</text>`;

    return `<svg class="chart" viewBox="0 0 ${width} ${height}" role="img" aria-label="${esc(label)}">${grid}${marks}</svg>`;
}

export function sparkline(values) {
    const known = values.filter((value) => typeof value === "number");
    if (known.length < 2) return "";
    const width = 120;
    const height = 32;
    const max = Math.max(...known);
    const min = Math.min(...known);
    const x = (index) => 3 + (index / (values.length - 1)) * (width - 6);
    const y = (value) => 4 + (1 - (value - min) / Math.max(1, max - min)) * (height - 8);
    let path = "";
    let pen = false;
    values.forEach((value, index) => {
        if (typeof value !== "number") {
            pen = false;
            return;
        }
        path += `${pen ? "L" : "M"}${x(index).toFixed(1)} ${y(value).toFixed(1)} `;
        pen = true;
    });
    const lastIndex = values.map((value, index) => (typeof value === "number" ? index : -1)).filter((index) => index >= 0).pop();
    return `<svg class="spark" viewBox="0 0 ${width} ${height}" aria-hidden="true"><path class="spark-line" d="${path.trim()}"></path><circle class="spark-dot" cx="${x(lastIndex)}" cy="${y(values[lastIndex])}" r="3"></circle></svg>`;
}

export function statTile({ label, value, note = "", extra = "" }) {
    return `<div class="stat"><div class="label">${esc(label)}</div><div class="stat-value">${value}</div><div class="small muted">${note}</div>${extra}</div>`;
}
