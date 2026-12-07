// A stand-in for Cloudflare D1 over Node's built-in SQLite, with the dashboard's real migration applied, so that the
// tests run the same SQL the Worker does.

import { readFileSync, readdirSync } from "node:fs";
import { DatabaseSync } from "node:sqlite";

const migrations = new URL("../migrations/", import.meta.url);

// NB: Tests never reach the network. A test that needs an answer from GitHub stubs fetch itself (workflow.test.mjs);
//     anything else that tries, such as a run's graph read on the side, fails the way a network error would.
globalThis.fetch = async (url) => {
    throw new Error(`no network in tests: ${url}`);
};

function normalize(value) {
    if (value === undefined) return null;
    if (typeof value === "boolean") return value ? 1 : 0;
    // D1 takes an ArrayBuffer for a BLOB; Node's SQLite wants a view of one.
    if (value instanceof ArrayBuffer) return new Uint8Array(value);
    return value;
}

function statement(sqlite, sql, params) {
    const values = () => params.map(normalize);
    return {
        bind(...bound) {
            return statement(sqlite, sql, bound);
        },
        async first() {
            return sqlite.prepare(sql).get(...values()) ?? null;
        },
        async all() {
            return { results: sqlite.prepare(sql).all(...values()) };
        },
        async run() {
            const prepared = sqlite.prepare(sql);
            if (/\bRETURNING\b/i.test(sql)) {
                const rows = prepared.all(...values());
                return { results: rows, meta: { changes: rows.length } };
            }
            const result = prepared.run(...values());
            return { meta: { changes: Number(result.changes) } };
        },
    };
}

export function makeDb() {
    const sqlite = new DatabaseSync(":memory:");
    for (const name of readdirSync(migrations).filter((file) => file.endsWith(".sql")).sort()) {
        sqlite.exec(readFileSync(new URL(name, migrations), "utf8"));
    }
    return {
        sqlite,
        prepare(sql) {
            return statement(sqlite, sql, []);
        },
    };
}
