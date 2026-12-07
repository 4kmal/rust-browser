// Oxide Operations: a private dashboard of Fork CI, the stable feed's releases and the installed copies of Oxide.
// See Fork/ops/README.md.
//
//   /hooks/github     GitHub's webhook, checked with GITHUB_WEBHOOK_SECRET          (Access lets it through)
//   /ingest/ship      ship.ps1's progress, with the ingest token                      (Access lets it through)
//   /ingest/checkin   installed copies of Oxide, with their feed tokens                (Access lets it through)
//   /api/...          what the page reads: overview, runs, run/<id>, trends, events, changes,
//                     and proof/<job id>, a job's picture of the browser it built        (Cloudflare Access)
//   everything else   the page itself, from ./public                                   (Cloudflare Access)

import { checkAccess } from "./access.js";
import { changes, events, overview, proofImage, runDetail, runs, trends } from "./api.js";
import { syncFeed } from "./feed.js";
import { handleWebhook, reconcile } from "./github.js";
import { handleCheckin, handleShip } from "./ingest.js";
import { sweepLost } from "./store.js";
import { json, text } from "./util.js";

const SECURITY_HEADERS = {
    "Content-Security-Policy": "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'",
    "X-Content-Type-Options": "nosniff",
    "Referrer-Policy": "no-referrer",
};

function withSecurityHeaders(response) {
    const headers = new Headers(response.headers);
    for (const [name, value] of Object.entries(SECURITY_HEADERS)) headers.set(name, value);
    return new Response(response.body, { status: response.status, statusText: response.statusText, headers });
}

// What follows `prefix` in a path; '' for one that is not encoded properly, which names nothing.
function lastPart(pathname, prefix) {
    try {
        return decodeURIComponent(pathname.slice(prefix.length)).slice(0, 80);
    } catch {
        return "";
    }
}

function backgroundRefresh(env, ctx, inFlight) {
    const work = async () => {
        await syncFeed(env).catch(() => {});
        await reconcile(env, { minimumSeconds: inFlight ? 5 : 60 }).catch(() => {});
    };
    if (ctx?.waitUntil) ctx.waitUntil(work());
}

async function page(request, env, ctx) {
    const url = new URL(request.url);
    const access = await checkAccess(request, env);
    if (!access.ok) {
        if (url.pathname.startsWith("/api/")) return json({ error: "forbidden", reason: access.reason }, 403);
        return text(`Oxide Operations is private, and this request did not come through Cloudflare Access (${access.reason}).`, 403);
    }

    if (url.pathname === "/api/overview") {
        backgroundRefresh(env, ctx, true);
        return overview(env);
    }
    if (url.pathname === "/api/runs") return runs(env, url);
    if (url.pathname === "/api/trends") return trends(env, url);
    if (url.pathname === "/api/events") return events(env, url);
    if (url.pathname.startsWith("/api/run/")) return runDetail(env, lastPart(url.pathname, "/api/run/"));
    if (url.pathname.startsWith("/api/proof/")) return proofImage(env, request, lastPart(url.pathname, "/api/proof/"));
    if (url.pathname === "/api/changes") {
        const response = await changes(env, url);
        const body = await response.clone().json();
        backgroundRefresh(env, ctx, body.inFlight > 0);
        return response;
    }
    if (url.pathname.startsWith("/api/")) return json({ error: "not found" }, 404);

    if (!env.ASSETS) return text("the page's files are not bound", 500);
    return env.ASSETS.fetch(request);
}

export default {
    async fetch(request, env, ctx) {
        const url = new URL(request.url);
        const method = request.method;
        let response;
        if (url.pathname === "/hooks/github") {
            response = method === "POST" ? await handleWebhook(request, env, ctx) : text("POST only", 405);
        } else if (url.pathname === "/ingest/ship") {
            response = method === "POST" ? await handleShip(request, env) : text("POST only", 405);
        } else if (url.pathname === "/ingest/checkin") {
            response = method === "POST" ? await handleCheckin(request, env) : text("POST only", 405);
        } else if (method !== "GET" && method !== "HEAD") {
            response = text("GET only", 405);
        } else {
            response = await page(request, env, ctx);
        }
        return withSecurityHeaders(response);
    },

    async scheduled(_controller, env, ctx) {
        ctx.waitUntil(
            (async () => {
                await syncFeed(env, { minimumSeconds: 30 }).catch(() => {});
                await reconcile(env, { minimumSeconds: 30 }).catch(() => {});
                await sweepLost(env.DB).catch(() => {});
            })(),
        );
    },
};
