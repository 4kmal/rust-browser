import assert from "node:assert/strict";
import { beforeEach, test } from "node:test";
import { checkAccess, forgetAccessKeys } from "../src/access.js";

const TEAM = "oxide-tests.cloudflareaccess.com";
const AUD = "audience-tag-for-tests";

const pair = await crypto.subtle.generateKey(
    { name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" },
    true,
    ["sign", "verify"],
);
const publicJwk = { ...(await crypto.subtle.exportKey("jwk", pair.publicKey)), kid: "key-1" };
const fetcher = async () => [publicJwk];

function base64Url(bytes) {
    return Buffer.from(bytes).toString("base64").replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

async function token(claims, { kid = "key-1", key = pair.privateKey } = {}) {
    const header = base64Url(new TextEncoder().encode(JSON.stringify({ alg: "RS256", kid, typ: "JWT" })));
    const payload = base64Url(new TextEncoder().encode(JSON.stringify(claims)));
    const signature = await crypto.subtle.sign("RSASSA-PKCS1-v1_5", key, new TextEncoder().encode(`${header}.${payload}`));
    return `${header}.${payload}.${base64Url(new Uint8Array(signature))}`;
}

const now = Date.parse("2026-12-05T10:00:00Z");
const seconds = Math.floor(now / 1000);
const good = { aud: [AUD], email: "owner@example.com", exp: seconds + 3600, iat: seconds - 10, iss: `https://${TEAM}` };
const env = { ACCESS_TEAM_DOMAIN: TEAM, ACCESS_AUD: AUD };

function request(jwt, url = "https://oxide-ops.example.workers.dev/api/overview") {
    return new Request(url, { headers: jwt ? { "Cf-Access-Jwt-Assertion": jwt } : {} });
}

beforeEach(() => forgetAccessKeys());

test("a token Access signed for this application lets the request in", async () => {
    const result = await checkAccess(request(await token(good)), env, { fetcher, now });
    assert.deepEqual(result, { ok: true, email: "owner@example.com" });
});

test("the cookie Access sets works as well", async () => {
    const jwt = await token(good);
    const result = await checkAccess(new Request("https://oxide-ops.example.workers.dev/", { headers: { Cookie: `a=b; CF_Authorization=${jwt}` } }), env, { fetcher, now });
    assert.equal(result.ok, true);
});

test("everything else is refused", async () => {
    const other = await crypto.subtle.generateKey(
        { name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" },
        true,
        ["sign", "verify"],
    );
    const cases = [
        [null, "no Cloudflare Access token"],
        ["not.a.jwt.at.all", "malformed token"],
        [await token({ ...good, aud: ["another-app"] }), "token for another application"],
        [await token({ ...good, exp: seconds - 1 }), "expired token"],
        [await token({ ...good, iss: "https://other.cloudflareaccess.com" }), "token from another team"],
        [await token(good, { key: other.privateKey }), "bad signature"],
        [await token(good, { kid: "key-2" }), "unknown signing key"],
    ];
    for (const [jwt, reason] of cases) {
        const result = await checkAccess(request(jwt), env, { fetcher, now });
        assert.deepEqual(result, { ok: false, reason }, `expected "${reason}"`);
    }
    const unsigned = await token(good);
    const [header, payload] = unsigned.split(".");
    const forged = `${header}.${base64Url(new TextEncoder().encode(JSON.stringify({ ...good, email: "attacker@example.com" })))}.${unsigned.split(".")[2]}`;
    assert.equal((await checkAccess(request(forged), env, { fetcher, now })).reason, "bad signature");
    assert.ok(payload);
});

test("without its configuration, nothing gets in", async () => {
    const result = await checkAccess(request(await token(good)), {}, { fetcher, now });
    assert.equal(result.ok, false);
});

test("the local exception only covers wrangler dev on this PC", async () => {
    const local = { DEV_ALLOW_LOCAL: "1" };
    assert.equal((await checkAccess(request(null, "http://127.0.0.1:8787/api/overview"), local, { fetcher, now })).ok, true);
    assert.equal((await checkAccess(request(null, "https://oxide-ops.example.workers.dev/api/overview"), local, { fetcher, now })).ok, false);
});
