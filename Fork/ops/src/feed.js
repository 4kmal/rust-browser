// What the cloud feed serves, read through a binding to its R2 bucket (FEED), never written: the live release
// (latest.json), the releases it keeps (releases.json) and their manifests, which never change once published.

import { getState, getStateJson, nextSeq, setState, takeLease } from "./store.js";
import { RELEASE_ID, nowIso } from "./util.js";

async function readJson(bucket, key) {
    const object = await bucket.get(key);
    if (!object) return null;
    try {
        return JSON.parse(await object.text());
    } catch {
        return null;
    }
}

// The package's file name and SHA-256 as a manifest gives them; '' for a manifest that has none, so that it is not
// read again.
function packageName(manifest) {
    const name = manifest.package?.name;
    return typeof name === "string" && /^[A-Za-z0-9._-]{1,80}$/.test(name) ? name : "";
}

function packageHash(manifest) {
    const hash = manifest.package?.sha256;
    return typeof hash === "string" && /^[0-9a-f]{64}$/i.test(hash) ? hash.toLowerCase() : "";
}

export async function syncFeed(env, { minimumSeconds = 60 } = {}) {
    if (!env.FEED) return { skipped: "no feed bucket bound" };
    const db = env.DB;
    if (!(await takeLease(db, "lease:feed", minimumSeconds))) return { skipped: "ran recently" };

    const latest = await readJson(env.FEED, "latest.json");
    const index = await readJson(env.FEED, "releases.json");
    const ids = Array.isArray(index?.releases) ? index.releases.map((release) => release.id).filter((id) => RELEASE_ID.test(id)) : [];

    let changed = false;
    // Releases that were stored before their package's name and hash were kept get them from their manifest, a few
    // at a time.
    let packagesToRead = 2;
    for (const id of ids) {
        const known = await db.prepare("SELECT id, in_feed, package_sha256 FROM release WHERE id = ?1").bind(id).first();
        if (known) {
            if (!known.in_feed) {
                await db.prepare("UPDATE release SET in_feed = 1, change_seq = ?2 WHERE id = ?1").bind(id, await nextSeq(db)).run();
                changed = true;
            }
            if (known.package_sha256 === null && packagesToRead > 0) {
                packagesToRead -= 1;
                const manifest = await readJson(env.FEED, `releases/${id}/manifest.json`);
                if (manifest) {
                    await db
                        .prepare("UPDATE release SET package_name = ?2, package_sha256 = ?3, change_seq = ?4 WHERE id = ?1")
                        .bind(id, packageName(manifest), packageHash(manifest), await nextSeq(db))
                        .run();
                    changed = true;
                }
            }
            continue;
        }
        const manifest = await readJson(env.FEED, `releases/${id}/manifest.json`);
        if (!manifest) continue;
        await db
            .prepare(
                "INSERT INTO release (id, commit_sha, branch, product_version, dirty, published_at, notes_json, size, package_name, package_sha256, in_feed, change_seq) " +
                    "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, 1, ?11) ON CONFLICT(id) DO NOTHING",
            )
            .bind(
                id,
                typeof manifest.commit === "string" ? manifest.commit : null,
                typeof manifest.branch === "string" ? manifest.branch : null,
                typeof manifest.productVersion === "string" ? manifest.productVersion : null,
                manifest.dirty === true ? 1 : 0,
                typeof manifest.publishedAt === "string" ? manifest.publishedAt : null,
                JSON.stringify(Array.isArray(manifest.notes) ? manifest.notes.slice(0, 50) : []),
                Number(manifest.package?.size) || null,
                packageName(manifest),
                packageHash(manifest),
                await nextSeq(db),
            )
            .run();
        changed = true;
    }
    // Releases the feed has pruned stay in the history, marked as gone from the feed.
    const known = await db.prepare("SELECT id FROM release WHERE in_feed = 1").all();
    for (const row of known.results) {
        if (ids.length && !ids.includes(row.id)) {
            await db.prepare("UPDATE release SET in_feed = 0, change_seq = ?2 WHERE id = ?1").bind(row.id, await nextSeq(db)).run();
            changed = true;
        }
    }

    const liveId = latest && RELEASE_ID.test(latest.id || "") ? latest.id : null;
    if (liveId !== (await getState(db, "feed_live_id"))) {
        await setState(db, "feed_live_id", liveId || "");
        await nextSeq(db);
        changed = true;
    }

    // The bucket's size, every ten minutes.
    const stats = await getStateJson(db, "feed_stats");
    if (!stats || Date.parse(stats.at) < Date.now() - 600 * 1000) {
        let bytes = 0;
        let objects = 0;
        let cursor;
        do {
            const page = await env.FEED.list({ prefix: "releases/", cursor, limit: 1000 });
            for (const object of page.objects) {
                bytes += object.size;
                objects += 1;
            }
            cursor = page.truncated ? page.cursor : undefined;
        } while (cursor);
        await setState(db, "feed_stats", { at: nowIso(), bytes, objects, releases: ids.length });
    }
    await setState(db, "feed_synced_at", nowIso());
    return { changed };
}
