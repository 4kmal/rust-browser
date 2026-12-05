// Shared measurement code for the benchmark scenes.
//
// A scene builds its three.js content, then calls run() with a function that draws one frame. run() lets the scene
// warm up, records the time between animation frames for a fixed period, shows the numbers, and posts them to
// collect.py (when the page is served by it).
//
// URL parameters every scene understands:
//   label=<text>     name of this set of runs, such as "baseline-180hz" (also the results file name)
//   seconds=<n>      how long to measure (default 12)
//   warmup=<n>       how long to run before measuring (default 3)
//   w=<px>&h=<px>    canvas size (default 1920x1080, so that numbers compare across windows and monitors)
//   fit=1            use the window size as the canvas size
//   n=<number>       the scene's load (each scene says what it counts)
//   suite=a,b,c&i=0  run these scenes one after another
//   series=1         also report the time of every measured frame, in order, as "frameMs" (for looking at how
//                    stalls are spaced; it makes the results file large)
//   repaint=<what>   also repaint something of the page's own every frame, next to the scene's canvas: "text" a line
//                    of the page's text, "canvas" a small 2D canvas with a graph, as a frame-rate meter draws one,
//                    "hidden" that canvas without showing it (a meter draws the graphs it does not show too)
//
// Any parameter can be given for one scene only by adding the scene's name, as in "n.drawcalls=8000". That is how a
// suite sets each scene's load.

import * as THREE from './vendor/three-0.187.0/three.module.js';

export { THREE };

const query = new URLSearchParams(location.search);
const sceneFile = location.pathname.split('/').pop().replace(/\.html$/, '');

function rawParam(name) {
    return query.get(`${name}.${sceneFile}`) ?? query.get(name);
}

export function numberParam(name, fallback) {
    const raw = rawParam(name);
    if (raw === null || raw === '')
        return fallback;
    const value = Number(raw);
    return Number.isFinite(value) ? value : fallback;
}

export function stringParam(name, fallback) {
    const raw = rawParam(name);
    return raw === null || raw === '' ? fallback : raw;
}

const overlay = document.createElement('pre');
overlay.id = 'overlay';
document.body.appendChild(overlay);

export function show(text) {
    overlay.textContent = text;
}

export function createRenderer(options = {}) {
    const fit = numberParam('fit', 0) === 1;
    const width = fit ? window.innerWidth : numberParam('w', 1920);
    const height = fit ? window.innerHeight : numberParam('h', 1080);

    const renderer = new THREE.WebGLRenderer({
        antialias: false,
        alpha: false,
        powerPreference: 'high-performance',
        ...options,
    });
    // A fixed pixel ratio, so that display scaling does not change how many pixels are drawn.
    renderer.setPixelRatio(1);
    renderer.setSize(width, height, true);
    // Counted per frame by run(), so that scenes which render several times per frame report all of it.
    renderer.info.autoReset = false;
    document.body.insertBefore(renderer.domElement, overlay);
    return renderer;
}

// What the page repaints of its own every frame, if anything: see "repaint" above. Pages with WebGL content often do,
// and a frame that changes more than a WebGL canvas takes another way to the screen in a browser than one that
// changes nothing else.
function createRepainter() {
    const what = stringParam('repaint', '');
    const place = 'position: fixed; left: 8px; top: 200px';
    let frames = 0;
    if (what === 'text') {
        const line = document.createElement('div');
        line.style.cssText = `${place}; padding: 4px; background: #000; color: #fff; font: 16px monospace`;
        document.body.appendChild(line);
        return () => {
            line.textContent = `frame ${++frames}`;
        };
    }
    if (what === 'canvas' || what === 'hidden') {
        const graph = document.createElement('canvas');
        graph.width = 160;
        graph.height = 96;
        graph.style.cssText = `${place}; width: 80px; height: 48px; display: ${what === 'hidden' ? 'none' : 'block'}`;
        document.body.appendChild(graph);
        const context = graph.getContext('2d');
        const header = 30;
        context.fillStyle = '#002';
        context.fillRect(0, 0, graph.width, graph.height);
        return (frameMs) => {
            // The graph moves a column to the left, and the new column is as high as the frame took long.
            const columns = graph.width - 2;
            const rows = graph.height - header;
            context.drawImage(graph, 2, header, columns, rows, 0, header, columns, rows);
            const height = Math.min(rows, Math.max(1, Math.round(frameMs)));
            context.fillStyle = '#002';
            context.fillRect(columns, header, 2, rows);
            context.fillRect(0, 0, graph.width, header);
            context.fillStyle = '#0ff';
            context.fillRect(columns, graph.height - height, 2, height);
            context.font = 'bold 18px monospace';
            context.fillText(`frame ${++frames}`, 6, 22);
        };
    }
    return null;
}

function percentile(sorted, fraction) {
    if (sorted.length === 0)
        return 0;
    const index = Math.min(sorted.length - 1, Math.max(0, Math.ceil(fraction * sorted.length) - 1));
    return sorted[index];
}

function round(value, digits = 2) {
    const factor = 10 ** digits;
    return Math.round(value * factor) / factor;
}

export function summarize(deltas, scriptTimes) {
    const sorted = [...deltas].sort((a, b) => a - b);
    const total = deltas.reduce((sum, delta) => sum + delta, 0);
    const median = percentile(sorted, 0.5);

    // "1% low": the frame rate of the slowest 1% of frames, which is what stutter feels like.
    const slowest = sorted.slice(-Math.max(1, Math.round(sorted.length * 0.01)));
    const slowestMean = slowest.reduce((sum, delta) => sum + delta, 0) / slowest.length;

    const sortedScript = [...scriptTimes].sort((a, b) => a - b);

    return {
        frames: deltas.length,
        avgFps: round(total > 0 ? (1000 * deltas.length) / total : 0),
        low1Fps: round(slowestMean > 0 ? 1000 / slowestMean : 0),
        medianMs: round(median),
        p95Ms: round(percentile(sorted, 0.95)),
        p99Ms: round(percentile(sorted, 0.99)),
        maxMs: round(sorted.length ? sorted[sorted.length - 1] : 0),
        // Frames that took over one and a half times the usual frame: visible hitches.
        longFrames: deltas.filter((delta) => delta > median * 1.5).length,
        // Time the page's own JavaScript spent per frame, including three.js issuing its WebGL calls.
        scriptMedianMs: round(percentile(sortedScript, 0.5)),
        scriptP95Ms: round(percentile(sortedScript, 0.95)),
    };
}

// How often the browser gives an idle page an animation frame: its idea of the display's refresh rate.
function measureTickRate(frames = 90) {
    return new Promise((resolve) => {
        const stamps = [];
        const step = (now) => {
            stamps.push(now);
            if (stamps.length <= frames) {
                requestAnimationFrame(step);
                return;
            }
            const deltas = [];
            for (let i = 1; i < stamps.length; ++i)
                deltas.push(stamps[i] - stamps[i - 1]);
            deltas.sort((a, b) => a - b);
            const median = percentile(deltas, 0.5);
            resolve(median > 0 ? round(1000 / median, 1) : 0);
        };
        requestAnimationFrame(step);
    });
}

function describeGpu(gl) {
    try {
        const extension = gl.getExtension('WEBGL_debug_renderer_info');
        if (extension)
            return String(gl.getParameter(extension.UNMASKED_RENDERER_WEBGL));
        return String(gl.getParameter(gl.RENDERER));
    } catch (error) {
        return `unknown (${error})`;
    }
}

function formatResult(result) {
    return [
        `${result.scene}   [${result.label}]${result.hiddenDuringRun ? '   INVALID: the page was hidden during the run' : ''}`,
        `average        ${result.avgFps} fps`,
        `slowest 1%     ${result.low1Fps} fps`,
        `frame time     median ${result.medianMs} ms, 95% ${result.p95Ms} ms, 99% ${result.p99Ms} ms, max ${result.maxMs} ms`,
        `long frames    ${result.longFrames} of ${result.frames}`,
        `page script    median ${result.scriptMedianMs} ms, 95% ${result.scriptP95Ms} ms per frame`,
        `draw calls     ${result.drawCalls} per frame, ${result.triangles} triangles`,
        `canvas         ${result.width} x ${result.height}`,
        `browser tick   ${result.tickHz} Hz when idle`,
        `GPU            ${result.gpu}`,
    ].join('\n');
}

async function postResult(result) {
    if (location.protocol !== 'http:' && location.protocol !== 'https:')
        return 'not saved (the page was not opened through collect.py)';
    try {
        const response = await fetch('/result', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(result),
        });
        return response.ok ? 'saved' : `not saved (the collector answered ${response.status})`;
    } catch (error) {
        return `not saved (${error})`;
    }
}

function continueSuite() {
    const suite = stringParam('suite', '');
    if (!suite)
        return;
    const scenes = suite.split(',').filter((scene) => /^[a-z0-9_-]+$/.test(scene));
    const next = numberParam('i', 0) + 1;
    const carried = new URLSearchParams();
    for (const name of ['label', 'seconds', 'warmup', 'w', 'h', 'fit', 'repaint']) {
        if (query.has(name))
            carried.set(name, query.get(name));
    }
    // Parameters meant for one scene ("n.drawcalls") travel along until that scene runs.
    for (const [name, value] of query) {
        if (/^[a-z]+\.[a-z0-9_-]+$/.test(name))
            carried.set(name, value);
    }
    setTimeout(() => {
        if (next < scenes.length) {
            carried.set('suite', scenes.join(','));
            carried.set('i', String(next));
            location.href = `${scenes[next]}.html?${carried}`;
        } else {
            location.href = `../index.html?finished=${encodeURIComponent(stringParam('label', 'unlabelled'))}`;
        }
    }, 1500);
}

// For a scene that measures something other than animation frames: shows what it measured, saves it, and goes on
// with the suite. The result needs "frames" and "avgFps", from which collect.py takes how long the scene was measured.
export async function finish(result, text) {
    show(`${text}\n\nsaving...`);
    const saved = await postResult(result);
    show(`${text}\n\n${saved}`);
    continueSuite();
}

export async function run({ name, renderer, frame, details = {} }) {
    const warmupMs = numberParam('warmup', 3) * 1000;
    const measureMs = numberParam('seconds', 12) * 1000;
    const label = stringParam('label', 'unlabelled');

    // Browsers stop or slow animation frames for a page that is not visible, which would ruin the numbers.
    let hiddenDuringRun = document.visibilityState !== 'visible';
    document.addEventListener('visibilitychange', () => {
        if (document.visibilityState !== 'visible')
            hiddenDuringRun = true;
    });

    show(`${name}: measuring the browser's idle frame rate`);
    const tickHz = await measureTickRate();

    const deltas = [];
    const scriptTimes = [];
    let drawCalls = 0;
    let triangles = 0;
    const repaint = createRepainter();

    await new Promise((resolve) => {
        let start = -1;
        let previous = -1;
        let overlayStamp = 0;
        let overlayFrames = 0;

        const step = (now) => {
            if (start < 0) {
                start = now;
                previous = now;
                overlayStamp = now;
            }
            const elapsed = now - start;

            renderer.info.reset();
            const before = performance.now();
            frame(elapsed / 1000);
            const scriptMs = performance.now() - before;
            drawCalls = renderer.info.render.calls;
            triangles = renderer.info.render.triangles;
            // NB: Not counted as the scene's script time, which says the same with and without it.
            if (repaint)
                repaint(now - previous);

            if (elapsed >= warmupMs && now > previous) {
                deltas.push(now - previous);
                scriptTimes.push(scriptMs);
            }
            previous = now;

            ++overlayFrames;
            if (now - overlayStamp >= 500) {
                const fps = (1000 * overlayFrames) / (now - overlayStamp);
                const phase = elapsed < warmupMs ? 'warming up' : 'measuring';
                const remaining = Math.max(0, (warmupMs + measureMs - elapsed) / 1000);
                show(`${name}: ${phase}, ${fps.toFixed(1)} fps, ${remaining.toFixed(0)} s left`);
                overlayStamp = now;
                overlayFrames = 0;
            }

            if (elapsed < warmupMs + measureMs)
                requestAnimationFrame(step);
            else
                resolve();
        };
        requestAnimationFrame(step);
    });

    const size = renderer.getSize(new THREE.Vector2());
    const gl = renderer.getContext();
    const result = {
        label,
        scene: name,
        when: new Date().toISOString(),
        ...summarize(deltas, scriptTimes),
        drawCalls,
        triangles,
        tickHz,
        width: size.x,
        height: size.y,
        devicePixelRatio: window.devicePixelRatio,
        gpu: describeGpu(gl),
        webgl2: typeof WebGL2RenderingContext !== 'undefined' && gl instanceof WebGL2RenderingContext,
        three: THREE.REVISION,
        hiddenDuringRun,
        repaint: stringParam('repaint', 'nothing'),
        userAgent: navigator.userAgent,
        params: Object.fromEntries(query),
        details,
    };
    if (numberParam('series', 0) === 1)
        result.frameMs = deltas.map((delta) => round(delta, 1));

    show(`${formatResult(result)}\n\nsaving...`);
    const saved = await postResult(result);
    show(`${formatResult(result)}\n\n${saved}`);

    continueSuite();
    return result;
}
