# Oxide Operations

A private dashboard of this fork's CI, the stable feed and the installed copies of Oxide, as they happen: what is live
on stable, what is shipping, what is not shipped yet, how the newest Fork CI run is going on Windows, macOS and Linux
(with a picture of the browser running on each runner), which build each PC runs, and every run in one table. It is a
Cloudflare Worker of its own, `oxide-ops`, at its workers.dev address, behind Cloudflare Access. It only watches:
nothing on it can start, stop or ship anything.

## The page

| Part | Shows |
|---|---|
| Stable | The release the cloud feed serves (LIVE NOW), a ship in progress (SHIPPING), the commits on `windows-perf` after the live one (NOT SHIPPED YET), and the last releases with their ships' durations (HISTORY) |
| Dev | The newest Fork CI run on `windows-perf`, the jobs of the run going, and the runs before it |
| PCs | Each installed Oxide, named by its feed token's label: the release it runs, an update waiting, its state and its last check-in |
| Desktop builds | A card per system (Windows, macOS, Linux), four rows each. **Stable**: the live release with its size and its package's SHA-256, or that the system has no stable release yet (the launcher and the update feed are for Windows). **Build and test**: the newest Fork CI job with one line of test figures; a job whose tests failed counts as failed, although Fork CI lets the test step fail without failing the job. **Running there**: the newest picture of the browser on that system's runner, which opens whole with the facts recorded beside it. **History**: the last three builds, and a link that filters Runs to that system |
| Pipeline | The Fork CI run going (or the newest) as a graph of its jobs, the way GitHub draws a run: a box per job, one column per level of `needs:`, linked to what it waits for. Each box has its status, time, current step and a bar against the job's usual time; a job GitHub has not made yet has a dashed box that says what it waits for. Above it: how long the run has gone, an estimate of when it ends (from each job's usual time, along the graph), how long it waited for the run before it, and which runs wait for it. A ship in progress shows as a chain of its steps |
| Trends | The last 20 Fork CI runs: the share that passed, the typical run time, the typical wait before a run's first job, ships this week; time per run on each system, stacked by phase (libraries, build, tests, setup and caches); a grid of test results per run, with the tests that failed in more than one run; and the compiler cache's hit rate per run |
| Sources and activity | The feed bucket's size, whether the webhook and the GitHub token are set up, GitHub's remaining requests, the reporters, and a feed of everything the Worker received: GitHub's deliveries, ship steps, and changes reported by PCs |
| Runs | Every Fork CI run and every ship, filtered by source, status, system and branch |

A run opens in a drawer: its graph, a timeline of its jobs on one time axis (each job's steps as segments, its wait for a
runner as a dotted line, the run's own wait as a band), the five steps that took longest, and each job's steps and tests.
Every chart has a tooltip per mark and a table view. "Usual" times are the median of the last five passed jobs of the
same name, and of their steps.

The page polls a change counter (`/api/changes`): every 5 seconds while something runs, every 30 seconds otherwise,
never while its tab is hidden, and less often after failures. Running times count up every second in between.

Every section starts as a skeleton and is written through `setHtml` (`public/dom.js`), which leaves a section alone
when its HTML is what was written last: a poll that changes nothing redraws nothing, content fades in once, and only
rows that are new slide in. Times and progress bars are filled in by tickers that touch text and one transform, never
the HTML. Surfaces are materials rather than flat fills (raised panels and buttons, recessed wells), all from the
tokens at the top of `style.css`. With "reduce motion" set in the system, nothing moves.

## How data gets in

```text
GitHub ──webhook──▶ /hooks/github ─┐
GitHub REST ◀──reconcile───────────┤
ship.ps1 ──events──▶ /ingest/ship ─┼──▶ D1 (oxide-ops) ◀── the page: /api/*, behind Cloudflare Access
Oxide launchers ──▶ /ingest/checkin┘
R2 bucket oxide-updates ──binding──▶ Stable (read only)
```

- **GitHub webhook** (`workflow_run`, `workflow_job`, `push`), checked with HMAC-SHA256 before anything is stored, from
  `4kmal/rust-browser` only, each delivery counted once. A delivery that arrives late never takes a run back. GitHub
  sends a job's events when it is queued, starts and ends, not per step.
- **The run graph**: GitHub's API never says which job waits for which, and it makes a waiting job only once what it
  waits for has finished. So when a run starts, the Worker reads its workflow file at the run's commit (from
  `raw.githubusercontent.com`, as the repository is public; through the contents API when it has the token), takes the
  jobs' keys, names and `needs:` from it (`src/workflow.js`), and keeps that graph with the run.
- **GitHub REST**, with a fine-grained read-only token: every ten minutes (cron) and while someone watches a running run
  (at most every 5 s), it backfills the last 30 runs, refreshes unfinished ones (so steps move while a job runs), and
  reads each finished build-and-test job's log for its test results and the compiler cache's statistics (`ccache -s`
  after the build). "Not shipped yet" uses GitHub's compare; without the token, it falls back to the pushes the
  webhook saw.
- **Ships**: `Fork/stable/ship.ps1` reports its steps through `report.ps1`, with the ingest token. It never fails a ship.
- **Check-ins**: the launcher reports after each check of the cloud feed and whenever its state changes, at most once a
  minute, with its feed token, to the address in its `stable\cloud-feed.json` (`checkinUrl`).
- **The feed**: read through a binding to the R2 bucket; manifests are copied into D1 once, as they never change.
- **Pictures**: each build-and-test job of Fork CI starts the browser it built on a page of its own
  (`Fork/ci/proof.py`), takes a picture of the runner's screen (or, where no window can be captured, lets the browser
  draw the page without one, and says so) and uploads it as the artifact `proof-<system>`. CI has no secrets and sends
  nothing here: as its last step the reconcile fetches one such artifact per pass with the read-only token, as soon
  as the job's upload step is done. It follows GitHub's redirect to the storage host by hand, so that the token goes
  to `api.github.com` only, reads the archive itself (`src/zip.js`: sizes capped, a picture must be a whole PNG or
  JPEG of at most 1.5 MB), and keeps the newest three of each system in D1, as artifacts expire after 7 days. A job is
  tried at most five times; what GitHub answered is in the Activity feed. `/api/proof/<job id>` serves a picture,
  behind Cloudflare Access like the rest.

Runs that stop reporting are marked lost: a ship after 20 minutes without word, a GitHub run unfinished after a day.

## Files

| File | Purpose |
|---|---|
| `src/worker.js` | Routes, security headers, the cron |
| `src/access.js` | Checks Cloudflare Access's signed token on every page and `/api` request |
| `src/github.js` | The webhook, the REST reconcile, test results from job logs, the runners' pictures, GitHub's compare |
| `src/zip.js` | Reads an artifact's archive, and checks that a picture is one |
| `src/workflow.js` | A run's graph, read from its workflow file |
| `src/ingest.js` | Ship events and check-ins |
| `src/feed.js` | The feed bucket |
| `src/api.js` | What the page reads: the overview, runs, a run, trends, the Activity feed, usual times, a picture |
| `src/store.js`, `migrations/` | D1: the schema, and writes that bump the change counter |
| `src/summary.js` | Finds ctest's and test-web's results and ccache's statistics in a job log |
| `public/` | The page, no build step: `app.js` (the sections), `platforms.js` (the Desktop builds cards), `dom.js` (writing a section only when it changed, skeletons, dialogs), `graph.js` (the run graph and the estimate), `timeline.js`, `charts.js`, `format.js` |
| `report.ps1` | The ship reporter that `ship.ps1` loads |
| `setup.ps1` | Sets everything up, and brings it up to date |
| `test/` | `node --test`, on Node's built-in SQLite with the real migrations and no network; `seed.mjs` for working on the page |

## Setting it up

Everything runs through your `wrangler` login and `gh`. Private files live in `%USERPROFILE%\.oxide\publish\`:
`ops-wrangler.toml` (the configuration, with account and database ids), `ops-url.txt`, and `ops-webhook.dpapi` and
`ops-ingest.dpapi` (secrets, encrypted with DPAPI for your Windows user). None of them go into the repository.

```powershell
.\Fork\ops\setup.ps1
```

This makes the D1 database, applies the schema, deploys the Worker, sets its secrets, creates the GitHub webhook and
points this PC's check-ins at it. Two parts need you:

### The GitHub token

1. Open https://github.com/settings/personal-access-tokens/new.
2. Token name: `Oxide Operations`. Resource owner: you. Expiration: as you like (it can be replaced any time).
3. Repository access: **Only select repositories**, then `rust-browser`.
4. Permissions, Repository: **Actions: Read-only** and **Contents: Read-only** (Metadata is added by itself).
5. Generate it, copy it, and run `.\Fork\ops\setup.ps1 -GitHubToken`. It asks for the token without showing it, and
   hands it to the Worker. It is not stored anywhere else.

### Cloudflare Access

1. In the Cloudflare dashboard: **Workers & Pages → oxide-ops → Settings → Domains & Routes**, and on the workers.dev
   row choose **Enable Cloudflare Access**. If Zero Trust asks for a team name first, pick one and the Free plan. This
   makes an Access application for the Worker's address that lets your email in with a one-time code.
2. **Zero Trust → Access → Applications → Add an application → Self-hosted**, named `Oxide Operations ingest`, for the
   same address with the paths `hooks/*` and `ingest/*`, and one policy: action **Bypass**, include **Everyone**.
   GitHub and the launchers cannot type an email code; those two paths check their own secrets.
3. Open the application from step 1 and copy its **Application Audience (AUD) Tag**. Your team name is the first part
   of `<team>.cloudflareaccess.com` (Zero Trust → Settings).
4. Run `.\Fork\ops\setup.ps1 -AccessTeam <team> -AccessAud <tag>`.

Until then the page and its API answer 403 to everything: the Worker checks Access's token itself, and refuses
without one. Webhooks, ships and check-ins are recorded meanwhile.

### Feed tokens

The check-ins use the feed tokens (`Fork/stable/README.md`, "The cloud feed"). `oxide-release feed-token` sets the
list on both Workers; `--checkin-url <address>/ingest/checkin` stores the check-in address with a new token.
`oxide-release checkin-url --set <address>/ingest/checkin` (or `--clear`) changes it for an install that has a token.

## Working on the page

```powershell
node --test --disable-warning=ExperimentalWarning "Fork/ops/test/*.test.mjs"
```

To look at the page with sample data, make a local configuration from `wrangler.example.toml` with absolute paths,
no Access settings and `DEV_ALLOW_LOCAL = "1"` under `[vars]`. `test/seed.mjs` writes ten runs with times relative to
now, so that the newest is going while you look (with a job GitHub has not made yet, and a newer run waiting behind
it), plus ships, a PC, the Activity feed, and pictures for macOS and Linux but none for Windows, to show the empty
state. In Git Bash, so that the file stays UTF-8:

```bash
node Fork/ops/test/seed.mjs > seed.sql
npx --yes wrangler@4.151.3 d1 migrations apply oxide-ops --local --config <local config>
npx --yes wrangler@4.151.3 d1 execute oxide-ops --local --config <local config> --file seed.sql
npx --yes wrangler@4.151.3 dev --config <local config> --local --port 8788
```

`DEV_ALLOW_LOCAL` only lets in requests to `localhost` or `127.0.0.1`. Wrangler 4.151.3's local runtime knows
compatibility dates up to 2026-10-26, hence the Worker's. It also does not hand `.dev.vars` secrets to the Worker;
put test values under `[vars]` of the local configuration instead.

The page is read in Oxide, so it uses only what Oxide's engine draws: keyframes rather than `@starting-style`, no
container queries, no `color-mix()`, and timers rather than `animationend` to end an animation. To see a change the
way Oxide draws it, without a window: `ladybird.exe --headless=screenshot --screenshot-path <png> <address>`.

## Limits

- It watches only: no buttons that rerun, cancel or ship.
- macOS and Linux have builds, tests and pictures, but no stable release, launcher or downloads.
- A picture shows GitHub's runner, taken once per job; it needs the GitHub token, and a job older than 7 days has
  none left to fetch.
- Logs open on GitHub; the page shows the steps and test results, not the logs. GitHub hands out a job's log only once
  the job has finished, and only with a token.
- Without the GitHub token, a running job's steps show when it starts and ends, not as they go; test results and the
  compiler cache's rates are not read.
- No cards for Cloudflare Worker versions, which would need a Cloudflare API token.
- A PC that is off does not check in; the page says when one has not been heard from in an hour.
