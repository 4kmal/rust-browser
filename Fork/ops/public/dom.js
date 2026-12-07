// How the page writes to the document. A section is written only when its HTML changed, so the regular refresh neither
// replays an animation nor drops what the reader has under the pointer or in focus; it appears once, and rows that
// are new slide in. Also here: the texts that time moves (ages, running times, progress bars), skeletons, and dialogs
// that close with an animation.

import { ago, esc, seconds, span } from "./format.js";

const written = new WeakMap();
const CLOSE_MS = 150;

const reducedMotion = () => window.matchMedia?.("(prefers-reduced-motion: reduce)").matches === true;
const quoted = (value) => String(value).replace(/["\\]/g, "\\$&");

// A selector that finds `element` again after its section was rewritten, or null.
function selectorOf(element) {
    if (!(element instanceof Element)) return null;
    if (element.dataset.key) return `[data-key="${quoted(element.dataset.key)}"]`;
    if (element.dataset.run) return `[data-run="${quoted(element.dataset.run)}"]${element.dataset.job ? `[data-job="${quoted(element.dataset.job)}"]` : ""}`;
    if (element.dataset.proof) return `[data-proof="${quoted(element.dataset.proof)}"]`;
    return element.id ? `#${element.id}` : null;
}

// Plays the animation of the class `name` on `element` once.
export function play(element, name) {
    if (reducedMotion()) return;
    if (element.classList.contains(name)) {
        element.classList.remove(name);
        // Reading a size makes the browser forget the animation that ran, so that the class starts it again.
        void element.offsetWidth;
    }
    element.classList.add(name);
    setTimeout(() => element.classList.remove(name), 700);
}

// The running times and progress bars under `root`, as of `now`.
export function fillRunning(root = document, now = Date.now()) {
    for (const element of root.querySelectorAll("[data-since]")) element.textContent = span(seconds(element.dataset.since, null, now));
    for (const bar of root.querySelectorAll("[data-bar-since]")) {
        const typical = Number(bar.dataset.barTypical);
        if (!typical) continue;
        const elapsed = seconds(bar.dataset.barSince, null, now) ?? 0;
        // NB: The page's policy allows no inline style attributes; setting a property from script is not one. A bar
        //     that is new takes its place at once, as a transition needs a style to come from; later it glides.
        bar.style.transform = `scaleX(${Math.min(1, elapsed / typical).toFixed(4)})`;
        bar.classList.toggle("over", elapsed > typical);
    }
}

// Every text under `root` that time moves.
export function fillTimes(root = document, now = Date.now()) {
    for (const element of root.querySelectorAll("time[datetime]")) element.textContent = (element.dataset.prefix || "") + ago(element.getAttribute("datetime"));
    fillRunning(root, now);
}

// Writes `html` into `element` if it differs from what was written last. The first write ends the skeleton and fades
// the content in; with `keyed`, children with a data-key that was not there before slide in. Answers whether it wrote.
export function setHtml(element, html, { keyed = false, reveal = true } = {}) {
    if (!element) return false;
    const before = written.get(element);
    if (before === html) return false;
    const first = before === undefined;
    const known = keyed && !first ? new Set([...element.querySelectorAll("[data-key]")].map((child) => child.dataset.key)) : null;
    const focused = document.activeElement && element.contains(document.activeElement) ? selectorOf(document.activeElement) : null;

    element.innerHTML = html;
    written.set(element, html);
    fillTimes(element);

    if (first) {
        element.removeAttribute("aria-busy");
        if (reveal) play(element, "reveal");
    } else if (known) {
        for (const child of element.querySelectorAll("[data-key]")) if (!known.has(child.dataset.key)) play(child, "enter");
    }
    if (focused) element.querySelector(focused)?.focus({ preventScroll: true });
    return true;
}

// Forgets what was written to `element`, so that the next write counts as its first.
export function forget(element) {
    written.delete(element);
}

// ---- skeletons ----

// Lines of a skeleton; each of `shapes` is a list of classes, such as "w-60" or "h-14 w-30".
export function bones(...shapes) {
    return `<span class="bones" aria-hidden="true">${shapes.map((shape) => `<i class="bone ${esc(shape)}"></i>`).join("")}</span>`;
}

export function skeletonRows(count, columns) {
    const widths = ["w-60", "w-30", "w-90", "w-50", "w-40", "w-50", "w-60"];
    const row = `<tr class="skeleton-row" aria-hidden="true">${Array.from({ length: columns }, (_, index) => `<td><i class="bone ${widths[index % widths.length]}"></i></td>`).join("")}</tr>`;
    return row.repeat(count);
}

// ---- dialogs ----

const openers = new WeakMap();

export function openDialog(dialog) {
    if (dialog.open) return;
    const opener = document.activeElement;
    openers.set(dialog, { element: opener, selector: selectorOf(opener) });
    dialog.classList.remove("is-closing");
    dialog.showModal();
}

// Closes `dialog` after its closing animation.
export function closeDialog(dialog) {
    if (!dialog.open || dialog.classList.contains("is-closing")) return;
    if (reducedMotion()) {
        dialog.close();
        return;
    }
    dialog.classList.add("is-closing");
    setTimeout(() => {
        if (dialog.open) dialog.close();
    }, CLOSE_MS);
}

// Esc and a click beside the dialog close it; focus goes back to what opened it.
export function wireDialog(dialog, onClosed = () => {}) {
    dialog.addEventListener("cancel", (event) => {
        event.preventDefault();
        closeDialog(dialog);
    });
    dialog.addEventListener("click", (event) => {
        if (event.target === dialog) closeDialog(dialog);
    });
    dialog.addEventListener("close", () => {
        dialog.classList.remove("is-closing");
        const opener = openers.get(dialog);
        openers.delete(dialog);
        // What opened it may have been written anew meanwhile.
        const target = opener?.element?.isConnected ? opener.element : opener?.selector ? document.querySelector(opener.selector) : null;
        target?.focus?.({ preventScroll: true });
        onClosed();
    });
}
