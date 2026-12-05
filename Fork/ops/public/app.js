// Oxide Operations, the page. It reads /api/overview and /api/runs, and polls /api/changes: every 5 seconds while a
// run is going, every 30 otherwise, never while the tab is hidden, and less often after failures.

const state = { seq: null, inFlight: 0, overview: null, runs: [], more: false, failures: 0, timer: null, checkedAt: null };
const $ = (id) => document.getElementById(id);

// ---- formatting ----

function esc(value) {
    return String(value ?? "").replace(/[&<>"']/g, (character) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[character]);
}

function safeUrl(value) {
    return typeof value === "string" && value.startsWith("https://") ? value : null;
}

function link(url, label) {
    const safe = safeUrl(url);
    return safe ? `<a href="${esc(safe)}" target="_blank" rel="noopener noreferrer">${label}</a>` : label;
}

function short(sha) {
    return typeof sha === "string" ? sha.slice(0, 7) : "";
}

function commitOfRelease(id) {
    return typeof id === "string" ? id.slice(-7) : "";
}

function duration(start, end) {
    const from = Date.parse(start);
    const to = end ? Date.parse(end) : Date.now();
    if (Number.isNaN(from) || Number.isNaN(to) || to < from) return "";
    let seconds = Math.round((to - from) / 1000);
    if (seconds < 60) return `${seconds}s`;
    const hours = Math.floor(seconds / 3600);
    seconds -= hours * 3600;
    const minutes = Math.floor(seconds / 60);
    seconds -= minutes * 60;
    return hours ? `${hours}h ${String(minutes).padStart(2, "0")}m` : `${minutes}m ${String(seconds).padStart(2, "0")}s`;
}

function ago(time) {
    const at = Date.parse(time);
    if (Number.isNaN(at)) return "";
    const seconds = Math.max(0, Math.round((Date.now() - at) / 1000));
    if (seconds < 45) return "just now";
    if (seconds < 3600) return `${Math.round(seconds / 60)}m ago`;
    if (seconds < 86400) return `${Math.round(seconds / 3600)}h ago`;
    if (seconds < 7 * 86400) return `${Math.round(seconds / 86400)}d ago`;
    return new Date(at).toLocaleDateString(undefined, { day: "numeric", month: "short" });
}

// A time that keeps itself current; see tick().
function when(time, prefix = "") {
    if (!time) return "";
    return `<time datetime="${esc(time)}" data-prefix="${esc(prefix)}" title="${esc(new Date(time).toLocaleString())}">${esc(prefix + ago(time))}</time>`;
}

function number(value) {
    return Number(value || 0).toLocaleString();
}

// NB: Fork CI's test step may fail without failing its job (continue-on-error), so a job whose log has failed tests
//     counts as failed here.
function testsFailed(tests) {
    if (!tests) return false;
    const web = tests.web ? tests.web.failed + tests.web.timedOut + tests.web.crashed : 0;
    return (tests.ctest?.failed || 0) + web > 0;
}

function statusOf(item) {
    if (!item) return "queued";
    if (item.status === "lost") return "lost";
    if (item.status === "completed") {
        const conclusion = item.conclusion || "success";
        return conclusion === "success" && testsFailed(item.tests) ? "tests_failed" : conclusion;
    }
    return item.status === "in_progress" ? "in_progress" : "queued";
}

const STATUS_TEXT = {
    success: "Passed", failure: "Failed", timed_out: "Timed out", cancelled: "Cancelled", skipped: "Skipped",
    in_progress: "Running", queued: "Queued", lost: "Lost", tests_failed: "Tests failed",
};

function dot(item) {
    const status = statusOf(item);
    return `<span class="st ${esc(status)}" role="img" aria-label="${esc(STATUS_TEXT[status] || status)}" title="${esc(STATUS_TEXT[status] || status)}"></span>`;
}

function badgeFor(item) {
    const status = statusOf(item);
    const kind = status === "success" ? "live" : status === "in_progress" || status === "queued" ? "warn" : ["failure", "timed_out", "lost", "tests_failed"].includes(status) ? "bad" : "";
    return `<span class="badge ${kind}">${esc(STATUS_TEXT[status] || status)}</span>`;
}

function empty(message) {
    return `<div class="empty">${message}</div>`;
}

// ---- cards ----

function stepper(steps, owner) {
    if (!steps?.length) {
        if (owner && owner.status !== "queued" && owner.status !== "in_progress") return "";
        return `<div class="steps">${empty("Waiting for its first step")}</div>`;
    }
    return `<div class="steps">${steps
        .map((step) => `<div class="step">${dot(step)}<span class="name">${esc(step.name)}</span><span class="took">${esc(duration(step.started_at, step.completed_at))}</span></div>`)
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
        const steps = stable.shipping.jobs?.[0]?.steps || [];
        shipping = `<div class="headline">${dot(stable.shipping)}<span class="title">${esc(stable.shipping.title || "Ship to stable")}</span></div>
            <div class="meta">${when(stable.shipping.started_at, "started ")}<span>${esc(duration(stable.shipping.started_at))}</span></div>
            <div class="mt-10">${stepper(steps)}</div>`;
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
                  (release) => `<button type="button" class="row" ${release.ship ? `data-run="${esc(release.ship.id)}"` : "disabled"}>
                <span class="mono">${esc(commitOfRelease(release.id))}</span>
                <span class="title">${esc(release.notes?.[0] || release.id)} ${release.live ? '<span class="badge live">Live</span>' : ""}${release.in_feed ? "" : ' <span class="badge">Pruned</span>'}</span>
                <span class="when">${when(release.published_at)}</span>
                <span class="took">${release.ship ? esc(duration(release.ship.started_at, release.ship.completed_at)) : ""}</span></button>`,
              )
              .join("")}</div>`
        : empty("No releases yet");

    $("stable").innerHTML = `
        <div class="card-head"><h3>Stable</h3><div class="sub small muted">Cloud feed · applies on Restart to update</div></div>
        <div class="part"><div class="label">Live now</div>${liveHtml}</div>
        <div class="part"><div class="label">Shipping</div>${shipping}</div>
        <div class="part"><div class="label">Not shipped yet</div>${notShipped}</div>
        <div class="part"><div class="label">History</div>${history}</div>`;
}

function jobProgress(job) {
    const steps = job.steps || [];
    const running = steps.find((step) => step.status === "in_progress");
    const done = steps.filter((step) => step.status === "completed").length;
    return { running, done, total: steps.length };
}

function renderDev(dev, config) {
    const current = dev.current;
    const head = dev.head;
    let headHtml;
    if (current) {
        headHtml = `<div class="headline">${dot(current)}<span class="mono">${esc(short(current.commit_sha))}</span><span class="title">${esc(current.title || "")}</span></div>
            <div class="meta">${badgeFor(current)}${when(current.created_at)}<span>${esc(duration(current.started_at || current.created_at, current.completed_at))}</span>${link(current.html_url, "On GitHub")}</div>`;
    } else if (head) {
        headHtml = `<div class="headline"><span class="mono">${esc(short(head.sha))}</span><span class="title">${esc(head.message)}</span></div>`;
    } else {
        headHtml = empty(config.webhook || config.githubToken ? "No Fork CI run seen yet" : "Needs the GitHub webhook or token");
    }

    let running = empty("Nothing running");
    if (current && (current.status === "in_progress" || current.status === "queued")) {
        running = `<div class="steps">${(current.jobs || [])
            .map((job) => {
                const progress = jobProgress(job);
                const now = job.status === "in_progress" && progress.running ? progress.running.name : job.status === "queued" ? "Waiting" : "";
                return `<div class="step">${dot(job)}<span class="name">${esc(job.name)} ${now ? `<span class="now">· ${esc(now)}</span>` : ""}</span><span class="took">${esc(duration(job.started_at, job.completed_at))}</span></div>`;
            })
            .join("")}</div>`;
    }

    const history = dev.history?.length
        ? `<div class="rows">${dev.history
              .slice(0, 5)
              .map(
                  (run) => `<button type="button" class="row" data-run="${esc(run.id)}">${dot(run)}<span class="title">${esc(run.title || run.workflow || run.id)}</span>
                <span class="when">${when(run.created_at)}</span><span class="took">${esc(run.status === "completed" ? duration(run.started_at || run.created_at, run.completed_at) : "")}</span></button>`,
              )
              .join("")}</div>`
        : empty("No runs yet");

    $("dev").innerHTML = `
        <div class="card-head"><h3>Dev</h3><div class="sub small muted">${esc(dev.branch)} · Fork CI on every push</div></div>
        <div class="part"><div class="label">Head</div>${headHtml}</div>
        <div class="part"><div class="label">Running</div>${running}</div>
        <div class="part"><div class="label">History <a href="https://github.com/${esc(config.repository)}/actions/workflows/fork-ci.yml" target="_blank" rel="noopener noreferrer">All Fork CI runs</a></div>${history}</div>`;
}

const PC_STATE_TEXT = { idle: "Up to date", staging: "Installing an update", ready: "Update waiting", error: "Error" };

function renderPcs(pcs, live, config) {
    let body;
    if (!pcs.length) {
        body = empty(config.checkin ? "No PC has checked in yet. Oxide checks in after each update check, every fifteen minutes while it runs." : "Check-ins are off: FEED_TOKENS is not set on this Worker");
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
    $("pcs").innerHTML = `
        <div class="card-head"><h3>PCs</h3><div class="sub small muted">Installed copies of Oxide, named by their feed tokens</div></div>
        <div class="part">${body}</div>`;
}

function testsHtml(tests, checked) {
    if (!tests) return empty(checked ? "No test results in this job's log" : "Read from the job's log once it finishes");
    const parts = [];
    if (tests.ctest) {
        const c = tests.ctest;
        parts.push(`<div><div class="figure"><strong>${number(c.passed)}</strong><span class="muted">of ${number(c.total)} test groups passed</span></div>
            ${c.failedNames?.length ? `<ul class="fails">${c.failedNames.slice(0, 6).map((f) => `<li title="${esc(f.name)}">${esc(f.name)} (${esc(f.reason)})</li>`).join("")}</ul>` : ""}</div>`);
    }
    if (tests.web) {
        const w = tests.web;
        const bad = w.failed + w.timedOut + w.crashed;
        parts.push(`<div><div class="figure"><strong>${number(w.passed)}</strong><span class="muted">page tests passed${bad ? ` · <span class="bad-text">${number(bad)} failed</span>` : ""} · ${number(w.skipped)} skipped</span></div>
            ${w.failedNames?.length ? `<ul class="fails">${w.failedNames.slice(0, 6).map((f) => `<li title="${esc(f.name)}">${esc(f.name)}</li>`).join("")}</ul>` : ""}</div>`);
    }
    return `<div class="tests">${parts.join("")}</div>`;
}

function renderPlatform(name, data) {
    if (!data) {
        return `<article class="card"><div class="card-head"><h3>${esc(name)}</h3><div class="sub small muted">Not in Fork CI yet</div></div>
            <div class="part">${empty("Fork CI runs on Windows and Linux; macOS comes later.")}</div></article>`;
    }
    const latest = data.latest;
    const latestHtml = latest
        ? `<div class="headline">${dot(latest)}<span class="mono">${esc(short(latest.commit_sha))}</span><span class="title">${esc(latest.title || "")}</span></div>
           <div class="meta">${badgeFor(latest)}${when(latest.started_at)}<span>${esc(duration(latest.started_at, latest.completed_at))}</span>${link(latest.html_url, "Log")}</div>`
        : empty("No build yet");
    const libraries = data.libraries
        ? `<div class="headline">${dot(data.libraries)}<span class="title">Third-party libraries</span></div><div class="meta">${when(data.libraries.started_at)}<span>${esc(duration(data.libraries.started_at, data.libraries.completed_at))}</span>${link(data.libraries.html_url, "Log")}</div>`
        : empty("Not built yet");
    const history = data.history?.length
        ? `<div class="dots">${data.history
              .slice(0, 6)
              .reverse()
              .map((job) => `<button type="button" class="row dot-button" data-run="${esc(job.run_id)}" title="${esc(`${short(job.commit_sha)} ${job.title || ""} · ${STATUS_TEXT[statusOf(job)]}`)}">${dot(job)}</button>`)
              .join("")}</div>`
        : empty("—");
    return `<article class="card"><div class="card-head"><h3>${esc(name)}</h3><div class="sub small muted">${name === "Windows" ? "windows-2025 · clang-cl" : "ubuntu-24.04 · Ladybird's CI image"}</div></div>
        <div class="part"><div class="label">Build and test</div>${latestHtml}</div>
        <div class="part"><div class="label">Tests</div>${latest ? testsHtml(latest.tests, latest.tests_checked) : empty("—")}</div>
        <div class="part"><div class="label">Libraries</div>${libraries}</div>
        <div class="part"><div class="label">History</div>${history}</div></article>`;
}

function bytes(value) {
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

function renderSources(overview) {
    const { config, github, feed } = overview;
    const rate = github.rate;
    $("sources").innerHTML = `
        <div class="source"><div class="label">Feed bucket</div><div class="value">${feed.stats ? `${number(feed.stats.releases)} releases · ${esc(bytes(feed.stats.bytes))}` : "—"}</div><div class="small muted">${feed.syncedAt ? when(feed.syncedAt, "read ") : "not read yet"}</div></div>
        <div class="source"><div class="label">GitHub webhook</div><div class="value">${config.webhook ? "Receiving" : "Not set up"}</div><div class="small muted">workflow runs, jobs and pushes</div></div>
        <div class="source"><div class="label">GitHub API</div><div class="value">${config.githubToken ? "Read-only token" : "No token"}</div><div class="small muted">${github.reconciledAt ? when(github.reconciledAt, "checked ") : "not checked yet"}${rate ? ` · ${number(rate.remaining)} requests left this hour` : ""}</div></div>
        <div class="source"><div class="label">Reporters</div><div class="value">${[config.ship ? "Ships" : null, config.checkin ? "Check-ins" : null].filter(Boolean).join(" · ") || "None"}</div><div class="small muted">ship.ps1 and Oxide's launcher</div></div>`;

    const notices = [];
    if (!config.githubToken) notices.push("No GitHub token: test results, backfill and \"not shipped yet\" from GitHub are off. See Fork/ops/README.md.");
    if (!config.webhook) notices.push("The GitHub webhook is not set up, so runs appear only when the reconcile reads them.");
    $("notices").innerHTML = notices.map((message) => `<div class="notice">${esc(message)}</div>`).join("");
}

// ---- runs ----

function filters() {
    const form = new FormData($("filters"));
    const params = new URLSearchParams();
    for (const [key, value] of form) if (value) params.set(key, String(value).trim());
    return params;
}

function renderRuns() {
    const body = $("runs");
    if (!state.runs.length) {
        body.innerHTML = `<tr><td colspan="6" class="empty center">No runs match</td></tr>`;
    } else {
        body.innerHTML = state.runs
            .map((run) => {
                const jobs = run.jobs || { total: 0, done: 0, failed: 0 };
                const source = run.source === "ship" ? "Ship" : run.workflow || "GitHub";
                return `<tr tabindex="0" data-run="${esc(run.id)}">
                    <td><span class="status-cell">${dot(run)}<span class="small">${esc(STATUS_TEXT[statusOf(run)] || "")}</span></span></td>
                    <td><div class="run-title">${esc(run.title || run.id)}</div><div class="run-sub"><span class="badge">${esc(source)}</span>${run.commit_sha ? `<span class="mono">${esc(short(run.commit_sha))}</span>` : ""}${run.release_id ? `<span class="mono">→ ${esc(run.release_id)}</span>` : ""}</div></td>
                    <td class="num">${esc(run.branch || "—")}</td>
                    <td class="num">${jobs.total ? `${jobs.done}/${jobs.total}${jobs.failed ? ` · <span class="bad-text">${jobs.failed} failed</span>` : ""}${jobs.testsFailed ? ` · <span class="bad-text">tests failed</span>` : ""}` : "—"}</td>
                    <td class="num">${esc(duration(run.started_at || run.created_at, run.status === "completed" || run.status === "lost" ? run.completed_at : null))}</td>
                    <td class="num">${when(run.created_at)}</td></tr>`;
            })
            .join("");
    }
    $("more").hidden = !state.more;
}

async function loadRuns({ append = false } = {}) {
    const params = filters();
    if (append && state.runs.length) params.set("before", state.runs[state.runs.length - 1].created_at);
    const response = await fetch(`/api/runs?${params}`, { headers: { Accept: "application/json" } });
    if (!response.ok) throw new Error(`runs: HTTP ${response.status}`);
    const body = await response.json();
    state.runs = append ? state.runs.concat(body.runs) : body.runs;
    state.more = body.more;
    renderRuns();
}

// ---- detail ----

async function openRun(id) {
    const dialog = $("detail");
    $("detail-title").textContent = "Run";
    $("detail-body").innerHTML = empty("Loading…");
    if (!dialog.open) dialog.showModal();
    try {
        const response = await fetch(`/api/run/${encodeURIComponent(id)}`);
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        const run = await response.json();
        $("detail-title").textContent = run.title || run.id;
        const summary = run.summary || {};
        $("detail-body").innerHTML = `
            <div class="meta mt-14">${badgeFor(run)}<span class="badge">${esc(run.source === "ship" ? "Ship to stable" : run.workflow || "GitHub")}</span>
                ${run.branch ? `<span>${esc(run.branch)}</span>` : ""}${run.commit_sha ? `<span class="mono">${esc(short(run.commit_sha))}</span>` : ""}
                ${when(run.created_at, "started ")}<span>${esc(duration(run.started_at || run.created_at, run.completed_at))}</span>${link(run.html_url, "On GitHub")}</div>
            ${run.release_id ? `<p class="small">Published <span class="mono">${esc(run.release_id)}</span>${summary.where ? ` to ${esc(summary.where)}` : ""}.</p>` : ""}
            ${summary.error ? `<div class="notice error mt-12">${esc(summary.error)}</div>` : ""}
            ${summary.notes?.length ? `<div class="part notes-part"><div class="label">Notes</div><ul class="small notes-list">${summary.notes.map((note) => `<li>${esc(note)}</li>`).join("")}</ul></div>` : ""}
            ${(run.jobs || [])
                .map(
                    (job) => `<div class="job"><div class="job-head">${dot(job)}<span class="name">${esc(job.name)}</span><span class="small muted">${esc(duration(job.started_at, job.completed_at))}</span>${link(job.html_url, "Log")}</div>
                    ${stepper(job.steps, job)}
                    ${job.tests || /build and test/i.test(job.name) ? testsHtml(job.tests, job.tests_checked) : ""}</div>`,
                )
                .join("") || empty("No jobs yet")}`;
    } catch (error) {
        $("detail-body").innerHTML = `<div class="notice error">Could not load this run: ${esc(error.message)}</div>`;
    }
}

// ---- refresh ----

function setChip(kind, message) {
    $("chip").className = `chip chip-${kind}`;
    $("chip-text").textContent = message;
}

function tick() {
    for (const element of document.querySelectorAll("time[datetime]")) {
        element.textContent = (element.dataset.prefix || "") + ago(element.getAttribute("datetime"));
    }
    $("checked").textContent = state.checkedAt ? `Checked ${ago(new Date(state.checkedAt).toISOString())}` : "";
}

async function loadOverview() {
    const response = await fetch("/api/overview", { headers: { Accept: "application/json" } });
    if (response.status === 403) {
        const body = await response.json().catch(() => ({}));
        throw new Error(`Not signed in through Cloudflare Access${body.reason ? ` (${body.reason})` : ""}`);
    }
    if (!response.ok) throw new Error(`overview: HTTP ${response.status}`);
    const overview = await response.json();
    state.overview = overview;
    state.seq = overview.seq;
    state.inFlight = overview.inFlight;
    renderStable(overview.stable, overview.config);
    renderDev(overview.dev, overview.config);
    renderPcs(overview.pcs, overview.stable.live, overview.config);
    $("platforms").innerHTML = renderPlatform("Windows", overview.platforms.windows) + renderPlatform("Linux", overview.platforms.linux) + renderPlatform("macOS", null);
    renderSources(overview);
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
    await loadRuns();
}

async function poll() {
    try {
        const response = await fetch(`/api/changes?since=${state.seq ?? 0}`, { headers: { Accept: "application/json" } });
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        const body = await response.json();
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

function onClickRun(event) {
    const target = event.target.closest("[data-run]");
    if (target && !target.disabled) openRun(target.dataset.run);
}

async function start() {
    document.body.addEventListener("click", onClickRun);
    $("runs").addEventListener("keydown", (event) => {
        if (event.key === "Enter") onClickRun(event);
    });
    $("detail-close").addEventListener("click", () => $("detail").close());
    $("detail").addEventListener("click", (event) => {
        if (event.target === $("detail")) $("detail").close();
    });
    let typing = null;
    $("filters").addEventListener("input", () => {
        clearTimeout(typing);
        typing = setTimeout(() => loadRuns().catch(() => {}), 250);
    });
    $("filters").addEventListener("submit", (event) => event.preventDefault());
    $("more").addEventListener("click", () => loadRuns({ append: true }).catch(() => {}));
    document.addEventListener("visibilitychange", () => {
        if (!document.hidden) poll();
        else clearTimeout(state.timer);
    });
    setInterval(tick, 15000);

    try {
        await refreshAll();
        state.checkedAt = Date.now();
        setChip(state.inFlight ? "live" : "ok", state.inFlight ? `Live · ${state.inFlight} in flight` : "Up to date");
    } catch (error) {
        setChip("off", "Offline");
        $("notices").innerHTML = `<div class="notice error">${esc(error.message)}</div>`;
        state.failures = 1;
    }
    tick();
    schedule();
}

start();
