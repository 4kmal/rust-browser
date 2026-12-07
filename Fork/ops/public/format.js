// Formatting helpers the page's modules share. Everything that goes into HTML goes through esc().

export const $ = (id) => document.getElementById(id);

// The systems Fork CI builds Oxide for, in the order the page shows them.
export const SYSTEMS = [
    { key: "windows", name: "Windows", runner: "windows-2025", detail: "x64 · windows-2025" },
    { key: "macos", name: "macOS", runner: "macos-26", detail: "Apple Silicon · macos-26" },
    { key: "linux", name: "Linux", runner: "ubuntu-24.04", detail: "x64 · ubuntu-24.04" },
];

export function osName(os) {
    return SYSTEMS.find((system) => system.key === os)?.name || os || "";
}

export function esc(value) {
    return String(value ?? "").replace(/[&<>"']/g, (character) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[character]);
}

export function safeUrl(value) {
    return typeof value === "string" && value.startsWith("https://") ? value : null;
}

export function link(url, label) {
    const safe = safeUrl(url);
    return safe ? `<a href="${esc(safe)}" target="_blank" rel="noopener noreferrer">${label}</a>` : label;
}

export function short(sha) {
    return typeof sha === "string" ? sha.slice(0, 7) : "";
}

export function commitOfRelease(id) {
    return typeof id === "string" ? id.slice(-7) : "";
}

export function seconds(start, end, now = Date.now()) {
    const from = Date.parse(start);
    const to = end ? Date.parse(end) : now;
    if (Number.isNaN(from) || Number.isNaN(to) || to < from) return null;
    return Math.round((to - from) / 1000);
}

// 45s, 12m 05s, 1h 05m.
export function span(total) {
    if (typeof total !== "number" || !Number.isFinite(total) || total < 0) return "";
    let rest = Math.round(total);
    if (rest < 60) return `${rest}s`;
    const hours = Math.floor(rest / 3600);
    rest -= hours * 3600;
    const minutes = Math.floor(rest / 60);
    rest -= minutes * 60;
    return hours ? `${hours}h ${String(minutes).padStart(2, "0")}m` : `${minutes}m ${String(rest).padStart(2, "0")}s`;
}

// 12m, 1h 05m: for figures read at a glance.
export function spanShort(total) {
    if (typeof total !== "number" || !Number.isFinite(total) || total < 0) return "";
    if (total < 60) return `${Math.round(total)}s`;
    const minutes = Math.round(total / 60);
    if (minutes < 60) return `${minutes}m`;
    return `${Math.floor(minutes / 60)}h ${String(minutes % 60).padStart(2, "0")}m`;
}

export function duration(start, end) {
    return span(seconds(start, end));
}

export function ago(time) {
    const at = Date.parse(time);
    if (Number.isNaN(at)) return "";
    const elapsed = Math.max(0, Math.round((Date.now() - at) / 1000));
    if (elapsed < 45) return "just now";
    if (elapsed < 3600) return `${Math.round(elapsed / 60)}m ago`;
    if (elapsed < 86400) return `${Math.round(elapsed / 3600)}h ago`;
    if (elapsed < 7 * 86400) return `${Math.round(elapsed / 86400)}d ago`;
    return new Date(at).toLocaleDateString(undefined, { day: "numeric", month: "short" });
}

export function clock(time) {
    const at = typeof time === "number" ? time : Date.parse(time);
    if (Number.isNaN(at)) return "";
    return new Date(at).toLocaleTimeString(undefined, { hour: "2-digit", minute: "2-digit" });
}

// A time that keeps itself current.
// NB: It is written without its text, which dom.js fills in (fillTimes) when the HTML goes into the page and as time
//     passes. So the HTML of a section stays the same while its data does, and setHtml() can tell that nothing changed.
export function when(time, prefix = "") {
    if (!time) return "";
    return `<time datetime="${esc(time)}" data-prefix="${esc(prefix)}" title="${esc(new Date(time).toLocaleString())}"></time>`;
}

// A running time that counts up every second; filled in like when().
export function running(start, end) {
    if (!start) return "";
    if (end) return `<span class="took">${esc(duration(start, end))}</span>`;
    return `<span class="took" data-since="${esc(start)}"></span>`;
}

export function number(value) {
    return Number(value || 0).toLocaleString();
}

export function percent(value) {
    return typeof value === "number" && Number.isFinite(value) ? `${Math.round(value)}%` : "—";
}

// NB: Fork CI's test step may fail without failing its job (continue-on-error), so a job whose log has failed tests
//     counts as failed here.
export function testsFailed(tests) {
    if (!tests) return false;
    const web = tests.web ? tests.web.failed + tests.web.timedOut + tests.web.crashed : 0;
    return (tests.ctest?.failed || 0) + web > 0;
}

export function statusOf(item) {
    if (!item) return "queued";
    if (item.status === "lost") return "lost";
    if (item.status === "completed") {
        const conclusion = item.conclusion || "success";
        return conclusion === "success" && testsFailed(item.tests) ? "tests_failed" : conclusion;
    }
    return item.status === "in_progress" ? "in_progress" : "queued";
}

export const STATUS_TEXT = {
    success: "Passed", failure: "Failed", timed_out: "Timed out", cancelled: "Cancelled", skipped: "Skipped",
    in_progress: "Running", queued: "Queued", lost: "Lost", tests_failed: "Tests failed", waiting: "Waiting",
};

// A status icon that also says its status, so that colour never carries it alone.
const ICONS = {
    success: '<path d="M4.5 8.2l2.3 2.3 4.7-4.9"/>',
    failure: '<path d="M5.5 5.5l5 5M10.5 5.5l-5 5"/>',
    timed_out: '<path d="M5.5 5.5l5 5M10.5 5.5l-5 5"/>',
    tests_failed: '<path d="M8 4.5v4.2M8 11v.2"/>',
    lost: '<path d="M8 4.5v4.2M8 11v.2"/>',
    cancelled: '<path d="M5 8h6"/>',
    skipped: '<path d="M5 8h6"/>',
};

export function dot(item, override) {
    const status = override || statusOf(item);
    const label = STATUS_TEXT[status] || status;
    return `<span class="st ${esc(status)}" role="img" aria-label="${esc(label)}" title="${esc(label)}"><svg viewBox="0 0 16 16" aria-hidden="true">${ICONS[status] || ""}</svg></span>`;
}

export function badgeFor(item) {
    const status = statusOf(item);
    const kind = status === "success" ? "live" : status === "in_progress" || status === "queued" ? "warn" : ["failure", "timed_out", "lost", "tests_failed"].includes(status) ? "bad" : "";
    return `<span class="badge ${kind}">${esc(STATUS_TEXT[status] || status)}</span>`;
}

export function empty(message) {
    return `<div class="empty">${message}</div>`;
}

export function bytes(value) {
    if (!value) return "0 B";
    const units = ["B", "KB", "MB", "GB"];
    let size = value;
    let unit = 0;
    while (size >= 1024 && unit < units.length - 1) {
        size /= 1024;
        unit += 1;
    }
    return `${size.toFixed(size >= 100 || unit === 0 ? 0 : 1)} ${units[unit]}`;
}

export function runLabel(run) {
    return run?.run_number ? `#${run.run_number}` : "";
}
