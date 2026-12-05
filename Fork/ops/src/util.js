// Small helpers that the Worker's modules share.

export const RELEASE_ID = /^\d{8}-\d{6}-[0-9a-f]{7}$/;

export function hex(buffer) {
    return [...new Uint8Array(buffer)].map((byte) => byte.toString(16).padStart(2, "0")).join("");
}

export async function sha256Hex(text) {
    return hex(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text)));
}

// Compares two strings of the same length in time that does not depend on where they differ.
export function sameText(a, b) {
    if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
    let difference = 0;
    for (let i = 0; i < a.length; i++) difference |= a.charCodeAt(i) ^ b.charCodeAt(i);
    return difference === 0;
}

export function json(value, status = 200, headers = {}) {
    return new Response(JSON.stringify(value), {
        status,
        headers: { "Content-Type": "application/json; charset=utf-8", "Cache-Control": "no-store", ...headers },
    });
}

export function text(message, status) {
    return new Response(message, { status, headers: { "Content-Type": "text/plain; charset=utf-8", "Cache-Control": "no-store" } });
}

export function nowIso(now = Date.now()) {
    return new Date(now).toISOString().replace(/\.\d{3}Z$/, "Z");
}

// Reads a request's body, refusing more than `limit` bytes however the sender labels it.
export async function readBody(request, limit) {
    const declared = Number(request.headers.get("Content-Length") || "0");
    if (declared > limit) return null;
    if (!request.body) return new Uint8Array();
    const reader = request.body.getReader();
    const chunks = [];
    let size = 0;
    for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        size += value.byteLength;
        if (size > limit) {
            await reader.cancel();
            return null;
        }
        chunks.push(value);
    }
    const body = new Uint8Array(size);
    let offset = 0;
    for (const chunk of chunks) {
        body.set(chunk, offset);
        offset += chunk.byteLength;
    }
    return body;
}

export function parseJson(bytes) {
    try {
        return JSON.parse(new TextDecoder().decode(bytes));
    } catch {
        return undefined;
    }
}

// A short string from untrusted input, or null.
export function clip(value, length) {
    if (typeof value !== "string") return null;
    const trimmed = value.trim();
    return trimmed ? trimmed.slice(0, length) : null;
}

export function isoOrNull(value) {
    if (typeof value !== "string" || value.length > 40) return null;
    const time = Date.parse(value);
    return Number.isNaN(time) ? null : nowIso(time);
}

// The repository the dashboard watches, as "owner/name".
export function repositoryOf(env) {
    const repository = env.GITHUB_REPOSITORY || "4kmal/rust-browser";
    return /^[A-Za-z0-9-]{1,39}\/[A-Za-z0-9._-]{1,100}$/.test(repository) ? repository : "4kmal/rust-browser";
}

// Whether the Worker has its read-only GitHub token.
export function hasToken(env) {
    return typeof env.GITHUB_TOKEN === "string" && env.GITHUB_TOKEN.length > 20;
}

// A response's text, up to `limit` bytes; what comes after is dropped. Answers { text, truncated }.
export async function readText(response, limit) {
    if (!response.body) return { text: "", truncated: false };
    const reader = response.body.getReader();
    const decoder = new TextDecoder();
    let size = 0;
    let result = "";
    for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        size += value.byteLength;
        if (size > limit) {
            await reader.cancel();
            return { text: result + decoder.decode(), truncated: true };
        }
        result += decoder.decode(value, { stream: true });
    }
    return { text: result + decoder.decode(), truncated: false };
}

export function bearer(request) {
    const match = /^Bearer ([A-Za-z0-9_-]{20,200})$/.exec(request.headers.get("Authorization") || "");
    return match ? match[1] : null;
}
