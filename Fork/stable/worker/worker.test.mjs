// node --test Fork/stable/worker/worker.test.mjs
//
// The Worker against an R2 bucket held in memory. Node has the same Request, Response, Headers and WebCrypto as the
// Workers runtime.

import { test } from "node:test";
import assert from "node:assert/strict";
import worker from "./worker.js";

const TOKEN = "test-token-0123456789abcdefghij";

async function sha256(text) {
    const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text));
    return [...new Uint8Array(digest)].map((byte) => byte.toString(16).padStart(2, "0")).join("");
}

function bucket(objects) {
    const stored = new Map(Object.entries(objects).map(([key, text]) => [key, new TextEncoder().encode(text)]));
    const describe = (key) => {
        const bytes = stored.get(key);
        return { key, size: bytes.length, httpEtag: `"etag-${key}"`, uploaded: new Date(Date.UTC(2026, 11, 4)) };
    };
    return {
        async head(key) {
            return stored.has(key) ? describe(key) : null;
        },
        async get(key, options = {}) {
            if (!stored.has(key)) return null;
            let bytes = stored.get(key);
            if (options.range) bytes = bytes.slice(options.range.offset, options.range.offset + options.range.length);
            return { ...describe(key), body: new Blob([bytes]).stream() };
        },
    };
}

const RELEASE = "releases/20261204-093005-227cc75";

async function environment() {
    return {
        FEED_TOKENS: `other-pc=${"0".repeat(64)}, this-pc=${await sha256(TOKEN)}`,
        BUCKET: bucket({
            "latest.json": '{"id":"20261204-093005-227cc75"}',
            "releases.json": '{"schema":1,"releases":[]}',
            [`${RELEASE}/oxide.zip`]: "0123456789",
            [`${RELEASE}/manifest.json`]: "{}",
            [`${RELEASE}/manifest.sig`]: "signature",
            "secret.txt": "not in the feed",
        }),
    };
}

function request(path, { token = TOKEN, method = "GET", headers = {} } = {}) {
    const all = new Headers(headers);
    if (token) all.set("Authorization", `Bearer ${token}`);
    return new Request(`https://feed.example${path}`, { method, headers: all });
}

test("refuses requests without a known token before looking at the path", async () => {
    const env = await environment();
    for (const token of [null, "wrong-token-0123456789abcdef", "short"]) {
        for (const path of ["/latest.json", "/secret.txt", "/nothing"]) {
            const response = await worker.fetch(request(path, { token }), env);
            assert.equal(response.status, 401, `${path} with ${token}`);
        }
    }
    const response = await worker.fetch(request("/latest.json"), { ...env, FEED_TOKENS: "" });
    assert.equal(response.status, 401, "no list of tokens lets nobody in");
});

test("serves the feed's files and nothing else", async () => {
    const env = await environment();
    const latest = await worker.fetch(request("/latest.json"), env);
    assert.equal(latest.status, 200);
    assert.equal(await latest.text(), '{"id":"20261204-093005-227cc75"}');
    assert.equal(latest.headers.get("Cache-Control"), "no-store");
    assert.equal(latest.headers.get("ETag"), '"etag-latest.json"');

    const zip = await worker.fetch(request(`/${RELEASE}/oxide.zip`), env);
    assert.equal(zip.status, 200);
    assert.equal(zip.headers.get("Content-Type"), "application/zip");
    assert.match(zip.headers.get("Cache-Control"), /immutable/);
    assert.equal(await zip.text(), "0123456789");

    for (const path of ["/secret.txt", "/releases/../secret.txt", `/${RELEASE}/other.bin`, "/releases/2026-x/oxide.zip", "/"]) {
        assert.equal((await worker.fetch(request(path), env)).status, 404, path);
    }
    for (const method of ["POST", "PUT", "DELETE"]) {
        assert.equal((await worker.fetch(request("/latest.json", { method }), env)).status, 404, method);
    }
});

test("answers an unchanged file with 304", async () => {
    const env = await environment();
    for (const tag of ['"etag-latest.json"', 'W/"etag-latest.json"', '"x", "etag-latest.json"', "*"]) {
        const response = await worker.fetch(request("/latest.json", { headers: { "If-None-Match": tag } }), env);
        assert.equal(response.status, 304, tag);
        assert.equal(await response.text(), "");
    }
    const changed = await worker.fetch(request("/latest.json", { headers: { "If-None-Match": '"old"' } }), env);
    assert.equal(changed.status, 200);
});

test("resumes downloads with ranges", async () => {
    const env = await environment();
    const path = `/${RELEASE}/oxide.zip`;
    const from = await worker.fetch(request(path, { headers: { Range: "bytes=4-" } }), env);
    assert.equal(from.status, 206);
    assert.equal(from.headers.get("Content-Range"), "bytes 4-9/10");
    assert.equal(await from.text(), "456789");

    const middle = await worker.fetch(request(path, { headers: { Range: "bytes=2-3" } }), env);
    assert.equal(await middle.text(), "23");

    const suffix = await worker.fetch(request(path, { headers: { Range: "bytes=-3" } }), env);
    assert.equal(await suffix.text(), "789");

    const past = await worker.fetch(request(path, { headers: { Range: "bytes=10-" } }), env);
    assert.equal(past.status, 416);
    assert.equal(past.headers.get("Content-Range"), "bytes */10");

    const head = await worker.fetch(request(path, { method: "HEAD" }), env);
    assert.equal(head.status, 200);
    assert.equal(head.headers.get("Content-Length"), "10");
});
