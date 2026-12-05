// Cloudflare Access sits in front of the page and its API; this checks the token Access adds to every request it lets
// through (Cf-Access-Jwt-Assertion, or the CF_Authorization cookie), so that the page stays closed if Access is ever
// switched off or bypassed. Configuration: ACCESS_TEAM_DOMAIN (<team>.cloudflareaccess.com) and ACCESS_AUD (the
// application's audience tag).

let cachedKeys = null;

function base64UrlBytes(text) {
    const base64 = text.replace(/-/g, "+").replace(/_/g, "/").padEnd(Math.ceil(text.length / 4) * 4, "=");
    const binary = atob(base64);
    return Uint8Array.from(binary, (character) => character.charCodeAt(0));
}

function base64UrlJson(text) {
    return JSON.parse(new TextDecoder().decode(base64UrlBytes(text)));
}

async function fetchKeys(teamDomain) {
    const response = await fetch(`https://${teamDomain}/cdn-cgi/access/certs`);
    if (!response.ok) throw new Error(`Access keys: HTTP ${response.status}`);
    const body = await response.json();
    return Array.isArray(body.keys) ? body.keys : [];
}

async function keysFor(teamDomain, fetcher, now) {
    if (cachedKeys && cachedKeys.teamDomain === teamDomain && cachedKeys.until > now) return cachedKeys.keys;
    const keys = await fetcher(teamDomain);
    cachedKeys = { teamDomain, keys, until: now + 3600 * 1000 };
    return keys;
}

export function forgetAccessKeys() {
    cachedKeys = null;
}

function tokenOf(request) {
    const header = request.headers.get("Cf-Access-Jwt-Assertion");
    if (header) return header;
    const cookie = request.headers.get("Cookie") || "";
    const match = /(?:^|;\s*)CF_Authorization=([^;]+)/.exec(cookie);
    return match ? match[1] : null;
}

function isLocal(request) {
    const host = new URL(request.url).hostname;
    return host === "localhost" || host === "127.0.0.1";
}

// Answers { ok: true, email } or { ok: false, reason }.
export async function checkAccess(request, env, { fetcher = fetchKeys, now = Date.now() } = {}) {
    // NB: Only `wrangler dev` on this PC is let in without Access, and only when its configuration says so.
    if (env.DEV_ALLOW_LOCAL === "1" && isLocal(request)) return { ok: true, email: "local" };

    const teamDomain = env.ACCESS_TEAM_DOMAIN;
    const audience = env.ACCESS_AUD;
    // NB: The example configuration's placeholders count as nothing.
    if (!teamDomain || !audience || !/^[a-z0-9-]+\.cloudflareaccess\.com$/.test(teamDomain) || audience.includes("<")) {
        return { ok: false, reason: "Cloudflare Access is not configured for this Worker" };
    }

    const token = tokenOf(request);
    if (!token) return { ok: false, reason: "no Cloudflare Access token" };
    const parts = token.split(".");
    if (parts.length !== 3) return { ok: false, reason: "malformed token" };

    let header;
    let payload;
    try {
        header = base64UrlJson(parts[0]);
        payload = base64UrlJson(parts[1]);
    } catch {
        return { ok: false, reason: "malformed token" };
    }
    if (header.alg !== "RS256" || typeof header.kid !== "string") return { ok: false, reason: "unexpected token algorithm" };

    let keys;
    try {
        keys = await keysFor(teamDomain, fetcher, now);
    } catch {
        return { ok: false, reason: "cannot read Cloudflare Access's keys" };
    }
    let jwk = keys.find((key) => key.kid === header.kid);
    if (!jwk) {
        // The keys rotate; look once more before refusing.
        forgetAccessKeys();
        try {
            keys = await keysFor(teamDomain, fetcher, now);
        } catch {
            return { ok: false, reason: "cannot read Cloudflare Access's keys" };
        }
        jwk = keys.find((key) => key.kid === header.kid);
        if (!jwk) return { ok: false, reason: "unknown signing key" };
    }

    let valid = false;
    try {
        const key = await crypto.subtle.importKey("jwk", jwk, { name: "RSASSA-PKCS1-v1_5", hash: "SHA-256" }, false, ["verify"]);
        valid = await crypto.subtle.verify(
            "RSASSA-PKCS1-v1_5",
            key,
            base64UrlBytes(parts[2]),
            new TextEncoder().encode(`${parts[0]}.${parts[1]}`),
        );
    } catch {
        valid = false;
    }
    if (!valid) return { ok: false, reason: "bad signature" };

    const seconds = Math.floor(now / 1000);
    const audiences = Array.isArray(payload.aud) ? payload.aud : [payload.aud];
    if (!audiences.includes(audience)) return { ok: false, reason: "token for another application" };
    if (typeof payload.exp !== "number" || payload.exp < seconds) return { ok: false, reason: "expired token" };
    if (typeof payload.nbf === "number" && payload.nbf > seconds + 60) return { ok: false, reason: "token not valid yet" };
    if (payload.iss !== `https://${teamDomain}`) return { ok: false, reason: "token from another team" };
    return { ok: true, email: typeof payload.email === "string" ? payload.email : null };
}
