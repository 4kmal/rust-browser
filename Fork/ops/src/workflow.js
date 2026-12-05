// The graph of a run's jobs, read from its workflow file at the run's commit. GitHub's API never says which job waits
// for which (`needs:`), and it creates a waiting job only once the job it waits for has finished, so neither the
// webhook nor the REST API can draw a run's graph on their own.
//
// Only the `jobs:` block is read, and of each job only its key, `name:` and `needs:`; everything else in the file is
// passed over. The result is [{ key, name, needs: [key, ...] }, ...] in the file's order.

import { getState, setRunGraph, setState } from "./store.js";
import { hasToken, readText, repositoryOf } from "./util.js";

const FILE_LIMIT = 256 * 1024;
const MAX_JOBS = 64;
const WORKFLOW_PATH = /^\.github\/workflows\/[A-Za-z0-9._-]{1,100}\.ya?ml$/;
// The workflow file of runs recorded before the path was kept, by workflow name.
const KNOWN_PATHS = { "Fork CI": ".github/workflows/fork-ci.yml" };

export function workflowPathOrNull(path) {
    return typeof path === "string" && WORKFLOW_PATH.test(path) ? path : null;
}

function indentOf(line) {
    return line.length - line.trimStart().length;
}

// A YAML scalar as written after `key:`: single-quoted ('' is a quote), double-quoted (with backslash escapes), or
// plain, where " #" starts a comment.
export function scalar(raw) {
    const value = raw.trim();
    if (value.startsWith("'")) {
        let out = "";
        for (let i = 1; i < value.length; i++) {
            if (value[i] === "'") {
                if (value[i + 1] === "'") {
                    out += "'";
                    i++;
                    continue;
                }
                return out;
            }
            out += value[i];
        }
        return out;
    }
    if (value.startsWith('"')) {
        let out = "";
        for (let i = 1; i < value.length; i++) {
            if (value[i] === "\\" && i + 1 < value.length) {
                const next = value[++i];
                out += { n: "\n", t: "\t", '"': '"', "\\": "\\" }[next] ?? next;
                continue;
            }
            if (value[i] === '"') return out;
            out += value[i];
        }
        return out;
    }
    const comment = value.search(/(^|\s)#/);
    return (comment >= 0 ? value.slice(0, comment) : value).trim();
}

// `[a, b]` → ["a", "b"].
function flowSequence(raw) {
    const value = raw.trim();
    const end = value.indexOf("]");
    if (!value.startsWith("[") || end < 0) return null;
    return value
        .slice(1, end)
        .split(",")
        .map((item) => scalar(item))
        .filter(Boolean);
}

function isContent(line) {
    const trimmed = line.trim();
    return trimmed !== "" && !trimmed.startsWith("#");
}

export function parseWorkflowJobs(yaml) {
    if (typeof yaml !== "string") return [];
    const lines = yaml.replace(/^﻿/, "").split("\n").map((line) => line.replace(/\r$/, ""));
    const start = lines.findIndex((line) => /^jobs:\s*(#.*)?$/.test(line));
    if (start < 0) return [];

    const jobs = [];
    let jobIndent = null;
    let propertyIndent = null;
    let current = null;
    for (let i = start + 1; i < lines.length; i++) {
        const line = lines[i];
        if (!isContent(line)) continue;
        const indent = indentOf(line);
        if (indent === 0) break; // the next top-level key
        if (jobIndent === null) jobIndent = indent;
        if (indent < jobIndent) break;

        if (indent === jobIndent) {
            const key = /^\s*([A-Za-z_][A-Za-z0-9_-]*)\s*:\s*(#.*)?$/.exec(line);
            if (!key) {
                current = null;
                continue;
            }
            if (jobs.length >= MAX_JOBS) break;
            current = { key: key[1], name: null, needs: [] };
            jobs.push(current);
            propertyIndent = null;
            continue;
        }
        if (!current) continue;
        if (propertyIndent === null) propertyIndent = indent;
        if (indent !== propertyIndent) continue; // deeper: steps, a matrix, a block scalar …

        const property = /^\s*([A-Za-z_-]+)\s*:(.*)$/.exec(line);
        if (!property) continue;
        const [, name, rest] = property;
        if (name === "name") {
            current.name = scalar(rest) || null;
        } else if (name === "needs") {
            const value = rest.trim();
            if (value.startsWith("[")) {
                current.needs = flowSequence(value) || [];
            } else if (value && !value.startsWith("#")) {
                current.needs = [scalar(value)].filter(Boolean);
            } else {
                // A block list: `- a` lines, at the key's indent or deeper.
                const needs = [];
                for (let j = i + 1; j < lines.length; j++) {
                    if (!isContent(lines[j])) continue;
                    const item = /^\s*-\s+(.*)$/.exec(lines[j]);
                    if (!item || indentOf(lines[j]) < propertyIndent) break;
                    needs.push(scalar(item[1]));
                    i = j;
                }
                current.needs = needs.filter(Boolean);
            }
        }
    }
    const keys = new Set(jobs.map((job) => job.key));
    return jobs.map((job) => ({ key: job.key, name: job.name || job.key, needs: job.needs.filter((need) => keys.has(need) && need !== job.key) }));
}

async function fetchWorkflowFile(env, sha, path, signal) {
    const repository = repositoryOf(env);
    let response;
    if (hasToken(env)) {
        response = await fetch(`https://api.github.com/repos/${repository}/contents/${path}?ref=${sha}`, {
            headers: {
                Accept: "application/vnd.github.raw+json",
                Authorization: `Bearer ${env.GITHUB_TOKEN}`,
                "User-Agent": "oxide-ops",
                "X-GitHub-Api-Version": "2022-11-28",
            },
            signal,
        });
    } else {
        // The repository is public, so its files at a commit need no token.
        response = await fetch(`https://raw.githubusercontent.com/${repository}/${sha}/${path}`, { headers: { "User-Agent": "oxide-ops" }, signal });
    }
    if (response.status === 404) return { missing: true };
    if (!response.ok) return null;
    const { text, truncated } = await readText(response, FILE_LIMIT);
    return truncated ? { missing: true } : { text };
}

// Reads and stores the graph of `runId`'s jobs, unless it has one. A file that cannot be read as a workflow stores an
// empty graph, so that it is not read again; a failed request is tried again after ten minutes.
export async function ensureGraph(env, runId, { timeoutMs = 4000 } = {}) {
    const db = env.DB;
    const run = await db.prepare("SELECT id, workflow, workflow_path, commit_sha, graph_json FROM run WHERE id = ?1 AND source = 'github'").bind(runId).first();
    if (!run || run.graph_json !== null) return run?.graph_json ? JSON.parse(run.graph_json) : null;
    const path = workflowPathOrNull(run.workflow_path) || KNOWN_PATHS[run.workflow] || null;
    if (!path || !/^[0-9a-f]{40}$/.test(run.commit_sha || "")) return null;

    const triedKey = `graph_tried:${runId}`;
    const tried = Number((await getState(db, triedKey)) || 0);
    if (tried > Date.now() - 600 * 1000) return null;
    await setState(db, triedKey, String(Date.now()));

    const file = await fetchWorkflowFile(env, run.commit_sha, path, AbortSignal.timeout(timeoutMs)).catch(() => null);
    if (!file) return null;
    const graph = file.missing ? [] : parseWorkflowJobs(file.text);
    await setRunGraph(db, runId, graph);
    await db.prepare("DELETE FROM state WHERE key = ?1").bind(triedKey).run();
    return graph;
}
