// Oxide's cloud feed: serves a private R2 bucket, read-only, to the PCs that hold a feed token. Releases are written
// with wrangler (oxide-release publish-r2), never through this Worker. See Fork/stable/README.md, "The cloud feed".
//
// Every request needs `Authorization: Bearer <token>`. The secret FEED_TOKENS lists `label=<sha256 of the token>`
// pairs, comma-separated, one per PC; tokens themselves are never stored. A request without a known token gets 401
// before its path is even looked at.

const RELEASE_FILE = /^releases\/\d{8}-\d{6}-[0-9a-f]{7}\/(oxide\.zip|manifest\.json|manifest\.sig)$/;
const INDEX_FILES = new Set(["latest.json", "releases.json"]);

function contentType(key) {
    if (key.endsWith(".json")) return "application/json";
    if (key.endsWith(".zip")) return "application/zip";
    return "application/octet-stream";
}

function hex(buffer) {
    return [...new Uint8Array(buffer)].map((byte) => byte.toString(16).padStart(2, "0")).join("");
}

// Compares two strings of the same length in time that does not depend on where they differ.
function sameText(a, b) {
    if (a.length !== b.length) return false;
    let difference = 0;
    for (let i = 0; i < a.length; i++) difference |= a.charCodeAt(i) ^ b.charCodeAt(i);
    return difference === 0;
}

export async function isAuthorized(request, tokenList) {
    const header = request.headers.get("Authorization") || "";
    const match = /^Bearer ([A-Za-z0-9_-]{20,200})$/.exec(header);
    if (!match || !tokenList) return false;
    const presented = hex(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(match[1])));
    let authorized = false;
    for (const entry of tokenList.split(",")) {
        const [label, hash] = entry.trim().split("=");
        if (!label || !/^[0-9a-f]{64}$/.test(hash || "")) continue;
        // Every entry is compared, so the time taken does not say which one matched.
        if (sameText(presented, hash)) authorized = true;
    }
    return authorized;
}

function headersFor(object, key) {
    const headers = new Headers();
    headers.set("Content-Type", contentType(key));
    headers.set("ETag", object.httpEtag);
    headers.set("Last-Modified", object.uploaded.toUTCString());
    headers.set("Accept-Ranges", "bytes");
    // A release's files never change once published; the two indexes change with every release.
    headers.set("Cache-Control", INDEX_FILES.has(key) ? "no-store" : "private, max-age=31536000, immutable");
    return headers;
}

function parseRange(header, size) {
    const match = /^bytes=(\d*)-(\d*)$/.exec(header || "");
    if (!match || (match[1] === "" && match[2] === "")) return null;
    if (match[1] === "") {
        const suffix = Math.min(Number(match[2]), size);
        return { offset: size - suffix, length: suffix };
    }
    const offset = Number(match[1]);
    const end = match[2] === "" ? size - 1 : Math.min(Number(match[2]), size - 1);
    if (offset >= size || end < offset) return { unsatisfiable: true };
    return { offset, length: end - offset + 1 };
}

function matchesETag(header, etag) {
    if (!header) return false;
    if (header.trim() === "*") return true;
    const bare = (tag) => tag.trim().replace(/^W\//, "");
    return header.split(",").some((tag) => bare(tag) === bare(etag));
}

export default {
    async fetch(request, env) {
        if (!(await isAuthorized(request, env.FEED_TOKENS))) return new Response("Unauthorized\n", { status: 401 });
        if (request.method !== "GET" && request.method !== "HEAD") return new Response("Not found\n", { status: 404 });

        const key = new URL(request.url).pathname.replace(/^\//, "");
        if (!INDEX_FILES.has(key) && !RELEASE_FILE.test(key)) return new Response("Not found\n", { status: 404 });

        const head = await env.BUCKET.head(key);
        if (!head) return new Response("Not found\n", { status: 404 });
        const headers = headersFor(head, key);

        if (matchesETag(request.headers.get("If-None-Match"), head.httpEtag)) return new Response(null, { status: 304, headers });

        const range = parseRange(request.headers.get("Range"), head.size);
        if (range && range.unsatisfiable) {
            headers.set("Content-Range", `bytes */${head.size}`);
            return new Response(null, { status: 416, headers });
        }
        if (range) {
            headers.set("Content-Range", `bytes ${range.offset}-${range.offset + range.length - 1}/${head.size}`);
            headers.set("Content-Length", String(range.length));
            if (request.method === "HEAD") return new Response(null, { status: 206, headers });
            const object = await env.BUCKET.get(key, { range: { offset: range.offset, length: range.length } });
            if (!object) return new Response("Not found\n", { status: 404 });
            return new Response(object.body, { status: 206, headers });
        }

        headers.set("Content-Length", String(head.size));
        if (request.method === "HEAD") return new Response(null, { status: 200, headers });
        const object = await env.BUCKET.get(key);
        if (!object) return new Response("Not found\n", { status: 404 });
        return new Response(object.body, { status: 200, headers });
    },
};
