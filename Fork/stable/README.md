# Oxide, the stable app

Oxide is this fork's browser installed as an app of its own, for daily use, beside the dev builds that are rebuilt all
the time. Dev builds run from `Build\release`; Oxide runs from `%LOCALAPPDATA%\Programs\Oxide` and changes only when you choose
**Restart to update**.

| | Oxide (stable) | Dev builds |
|---|---|---|
| Runs from | `%LOCALAPPDATA%\Programs\Oxide\stable\app\versions\<release>\` | `Build\release\bin\` |
| Started by | the Start menu or Desktop shortcut "Oxide" | `Fork\run.ps1` |
| Profile | `%LOCALAPPDATA%\Programs\Oxide\profile` | `C:\lb-profile` (`run.ps1`), or `%LOCALAPPDATA%\Oxide\Profiles\developer` |
| Window icon | Oxide's | Ladybird's |
| Updates itself | yes, from the local feed and the cloud feed | never |

An installed Ladybird is a third, separate browser: neither of these reads or changes `%LOCALAPPDATA%\Ladybird`.

## The loop

1. Change and test the browser as usual, in `Build\release`.
2. Commit, then **ship to stable**: `.\Fork\stable\ship.ps1`.
3. Within seconds, every Oxide window shows a card: **Restart to update**, **What's new**, **Later**.
4. **Restart to update** quits the browser and starts the new build, with your windows and tabs (not private ones).
5. Not happy with it? **Help → Roll Back to Build …** goes back, and that build is never offered again.

## Ship to stable

```powershell
.\Fork\stable\ship.ps1                         # the usual case
.\Fork\stable\ship.ps1 -Notes 'Faster WebGL'   # notes of your own
.\Fork\stable\ship.ps1 -Force                  # ship uncommitted changes too (the release says so)
.\Fork\stable\ship.ps1 -Full                   # also run the whole page-test suite (about 15 minutes)
.\Fork\stable\ship.ps1 -SkipR2                 # this PC only
```

| Step | What happens |
|---|---|
| 1. The tree | It must be committed, unless `-Force`; the release then says it has uncommitted changes. |
| 2. Dev browser | None may run from `Build\release\bin`, whose files the build replaces. |
| 3. Notes | Unless `-Notes`, the subjects of the commits since the commit the last release was built from. |
| 4. Build | `Fork\build.ps1` for the browser and again for `test-web`, which runs the page tests; then the launcher and `oxide-release` (`cargo build --release` in `Fork\stable`). |
| 5. Checks | The launcher's tests, the 41 WebGL page tests and the compositor's Rust tests; `-Full` adds every page test. |
| 6. Pack | `oxide-release pack`, then the packed copy is started on its own (another folder, a bare `PATH`) on a local page and on one over HTTPS. |
| 7. Publish | `oxide-release publish-local` signs the release and writes it to `%LOCALAPPDATA%\Programs\Oxide\feed`; then `publish-r2` uploads it to the cloud feed, when `%USERPROFILE%\.oxide\publish\wrangler.toml` exists. |

It prints one line at the end: the release id, the commit and where it went. A ship takes about four minutes after a
small change. Its log and test results stay in `Build\stable-ship\<time>\`.

Start it from the repository's folder, as above. rustup picks the Rust toolchain by the folder a command is run in
(`rust-toolchain.toml` here), so from another folder the launcher's build fails with "requires rustc 1.98".

What stops a ship: uncommitted changes (commit, or `-Force`), a dev browser that runs (close it), a failed build or
test (fix it), a packed copy that does not load a page (usually a library or Qt plugin the package lacks; see
`crates\oxide-core\src\package.rs`), or a missing signing key (see "Keys").

## What you see in Oxide

- **The card**, in every window, once a newer release is installed beside the running one: "A new Oxide build is ready
  to install" (or "Oxide 0.2.0 is ready…" when the version changed), the commit, branch and date, and up to three notes.
  - **Restart to update** quits as the menu's Quit does: a page may ask to stay, and running downloads ask first. If
    anything says no, nothing restarts and the card comes back.
  - **What's new** lists every note.
  - **Later** hides that release's card; a newer release, or **Check for Oxide Updates**, shows one again.
- **After a restart**, one card says what happened: restarted on a new build, rolled back, or rolled back by itself.
- **Help menu**: **Check for Oxide Updates**, **What's New in This Build**, **Roll Back to Build …**.

## Rolling back

- **Help → Roll Back to Build …** returns to the build that ran before the current one. The build you left goes into
  `stable\skipped.json` and is never offered again; the next ship is.
- **Start menu → "Oxide (previous build)"** does the same before anything starts, for a build that will not start.
- **By itself**: a new build that shows no window within a minute, or ends before it shows one, is rolled back and
  skipped. A build that started once is never rolled back for crashing later.
- **Offline**, with Oxide closed: `Build\stable-tools\release\oxide-release.exe roll-back`.

## Default browser

The installed Oxide registers itself with Windows as a web browser each time it starts, for your Windows user only
(`oxide_core::registration`). It then shows in **Settings → Apps → Default apps**; choose **Oxide** there and **Set
default**. Windows lets only you make that choice, never a program. Until you do, links from other apps open in your
current default browser, and Oxide is offered for `.htm`, `.html`, `.xht` and `.xhtml` files under **Open with**.

- **What it writes**, all under `HKEY_CURRENT_USER\Software`: the file type `Classes\OxideHTML`, the browser
  `Clients\StartMenuInternet\Oxide` (its `Capabilities` claim http, https and those four file types for `OxideHTML`),
  the line `RegisteredApplications\Oxide`, and `OxideHTML` under each file type's `OpenWithProgids`. Only the install
  at `%LOCALAPPDATA%\Programs\Oxide` registers; test installs elsewhere never do.
- **Links come in as one argument.** Windows starts `Oxide.exe --single-argument <link>`, and the launcher takes
  everything after the switch as one link, as Chrome does, so quotes or spaces in a link cannot add switches. A "link"
  that starts with `-` is dropped.
- **Going back to a build older than registration** (releases up to `20261205-101041-41041b6`) puts an older launcher in
  place, which does not know `--single-argument`; links from other apps then do not open until a newer build runs again.
- **To take it away**: `Build\stable-tools\release\oxide-release.exe unregister`, until Oxide starts again; with
  Oxide deleted, nothing registers it again. Windows sends links back to its default browser once the file type is gone.

## How it works

`Oxide.exe` is a launcher. It starts `versions\<current>\bin\ladybird.exe --profile-path <profile> <your arguments>`
and stays its parent; the browser's side is `UI/Qt/StableChannel.cpp`, which does nothing unless the launcher started it.

| Direction | How |
|---|---|
| Launcher to browser | `OXIDE_STABLE_DIR` and three other variables; `stable\status.json` (state, current, previous and ready releases, notice) |
| Browser to launcher | the exit code: 0 quit, 90 restart, 91 restart to update, 92 roll back; `stable\prefs.json` (Later, notices seen); `stable\browser.json` (up, with its first window); an event for "check now" |

- **Releases sit side by side.** A new release is unpacked into a folder of its own while the old one runs; nothing
  that runs is ever replaced. Pruning keeps the current, previous and ready releases.
- **One launcher per install.** A second start (a link from another app) hands its arguments to the first, which passes
  them to the browser once its window is up; a second launch never starts a browser of its own.
- **Consoles stay hidden.** `ladybird.exe` and its helpers are console programs; started with `CREATE_NO_WINDOW`, they
  share one hidden console.
- **Helpers are tracked.** The browser runs in a job object; helpers that outlive it by five seconds are ended before
  the next build starts. The job never ends anything when the launcher itself ends.
- **The taskbar** groups Oxide's windows under the AppUserModelID `Oxide.Browser`, which the shortcuts carry too, so a
  pinned Oxide starts the launcher, not one release's program.
- **The launcher updates itself** at a cold start, from the launcher its current release came with; the one before is
  kept as `Oxide.previous.exe`.
- **Crash reports stay on this PC.** The launcher points `LADYBIRD_REPORTS_ENDPOINT` at nothing: Oxide is a modified
  build, and its reports are not Ladybird's to triage. "Report a bug" in the menu still opens Ladybird's tracker.
- **Logs**: `stable\logs\oxide.log` (the launcher) and `stable\logs\browser.log` (the browser's output).

### Where things live

| What | Where |
|---|---|
| Launcher | `%LOCALAPPDATA%\Programs\Oxide\stable\app\Oxide.exe` |
| Releases | `%LOCALAPPDATA%\Programs\Oxide\stable\app\versions\<id>\` (`bin\`, `share\`, `launcher\`, `licenses\`, `release.json`) |
| Records | `%LOCALAPPDATA%\Programs\Oxide\stable\current.json`, `previous.json`, `skipped.json`, `status.json`, `prefs.json` |
| Local feed | `%LOCALAPPDATA%\Programs\Oxide\feed\` (`releases\<id>\`, `releases.json`, `latest.json`) |
| Profile | `%LOCALAPPDATA%\Programs\Oxide\profile\` |
| Signing key | `%USERPROFILE%\.oxide\update-signing\ed25519.key.dpapi` |
| This install's cloud feed | `%LOCALAPPDATA%\Programs\Oxide\stable\cloud-feed.json` (the token encrypted with DPAPI) |
| Publishing to the cloud feed | `%USERPROFILE%\.oxide\publish\` (`wrangler.toml`, `feed-tokens.txt`, `feed-url.txt`) |
| The profile's socket and lock files | `%TEMP%\Oxide-profile-<16 hex digits of its path>\` |

**Why `Programs\Oxide`.** "Ship to stable" usually runs from the Claude desktop app, which is an MSIX package, and so is
everything it starts. Windows redirects a folder that such a process makes directly in `%LOCALAPPDATA%` (or `%APPDATA%`)
into the package's own storage (`%LOCALAPPDATA%\Packages\Claude_…\LocalCache\Local\…`), where the Oxide that you start
from the Start menu never sees it. Folders that exist already, such as `%LOCALAPPDATA%\Programs` and the Start menu's,
are written in place. Oxide first lived in `%LOCALAPPDATA%\Oxide` and was installed into the package's storage that way;
the release tool now refuses to make a root that would be redirected. Processes of the package also cannot connect to,
or remove, an AF_UNIX socket anywhere under `%LOCALAPPDATA%`, so on Windows a profile's sockets live in `%TEMP%`
(`Libraries/LibWebView/Profile.cpp`). To see the disk as the rest of Windows does from such a process, start a command
through WMI (`Invoke-CimMethod -ClassName Win32_Process -MethodName Create`), which runs it outside the package.

## Releases and trust

A release is `oxide.zip` and `manifest.json`, which records the release id (`YYYYMMDD-HHMMSS-<commit>`, in UTC), the
version from `VERSION`, the commit and branch, whether it had uncommitted changes, the notes, and the package's size and
SHA-256. `manifest.sig` is an Ed25519 signature over the manifest's exact bytes.

The launcher accepts a release only when a key compiled into it (`keys\trusted.pub`) signed the manifest, and only
installs a package whose size and SHA-256 match it. Entries of the zip that could reach outside their folder are
refused. Whatever fails is never offered, and the error shows in the status.

### Keys

The private key lives only on the publishing PC: `%USERPROFILE%\.oxide\update-signing\ed25519.key.dpapi`, encrypted
with DPAPI for the Windows user who made it, so it is useless as a copied file. **Keep a backup of that folder**, made
by the same Windows user: without the key, installed copies accept no further releases and must be reinstalled.

To replace a lost key: `oxide-release keygen --trusted Fork\stable\keys\trusted.pub` (after moving the old folder
aside), commit `trusted.pub`, ship once, and reinstall Oxide, since the installed launcher only trusts the keys it was
built with.

## The cloud feed

Every ship also goes to a private Cloudflare R2 bucket, served read-only by a Worker (`worker/worker.js`) to PCs that
hold a token. An install reads it every fifteen minutes, and on **Check for Oxide Updates**, when it has the feed's
address and a token in `stable\cloud-feed.json` (the token encrypted with DPAPI for the Windows user). On the
publishing PC the local feed has every release first, so the cloud matters for other PCs; it also keeps every release
off this PC's disk.

| Piece | Where |
|---|---|
| Worker | `worker/worker.js` (GET and HEAD only; 401 before the path is looked at without a known token; ETags, ranges) |
| Its configuration | `%USERPROFILE%\.oxide\publish\wrangler.toml`, made from `worker/wrangler.example.toml`; never in the repository |
| Bucket | private; `releases\<id>\…`, `releases.json`, `latest.json`, as the local feed |
| Token hashes | the Worker's secret `FEED_TOKENS`, and `%USERPROFILE%\.oxide\publish\feed-tokens.txt` (hashes only) |

```powershell
$config = "$env:USERPROFILE\.oxide\publish\wrangler.toml"
npx --yes wrangler@4.151.3 deploy --config $config                                   # deploy the Worker
Build\stable-tools\release\oxide-release.exe publish-r2 --wrangler-config $config      # upload the newest release (ship.ps1 does this)
Build\stable-tools\release\oxide-release.exe feed-token --label this-pc --store-locally --feed-url <the Worker's address> --wrangler-config $config
Build\stable-tools\release\oxide-release.exe feed-token --label other-pc --wrangler-config $config   # prints a token once, for another PC
Build\stable-tools\release\oxide-release.exe feed-token --label other-pc --revoke --wrangler-config $config
node --test Fork\stable\worker\worker.test.mjs                                          # the Worker's tests
```

The uploads and the token list go through `wrangler`, logged in to the Cloudflare account (`npx wrangler login`); the
Worker itself never writes. Uploads follow the local feed's order (a release's files, then `releases.json`, then
`latest.json`), and releases the local feed has pruned are deleted from the bucket too. A release from the cloud is
checked exactly as one from the local feed, so even a feed that was tampered with cannot install anything unsigned.

## Oxide Operations

The dashboard in `Fork/ops` ([its README](../ops/README.md)) shows what this loop does. Two pieces of it live here:

- **Check-ins.** An install whose `stable\cloud-feed.json` has a `checkinUrl` tells the dashboard which release it runs,
  an update waiting, its state and its launcher's version: after each check of the cloud feed and whenever its state
  changes, at most once a minute, on a thread of its own, with its feed token. A failed check-in is logged and nothing
  more. `oxide-release checkin-url --set <address>/ingest/checkin` sets the address for an install that has a token;
  `feed-token --checkin-url` stores it with a new one, and `feed-token` sets the token list on the dashboard's Worker
  too, when `%USERPROFILE%\.oxide\publish\ops-wrangler.toml` exists.
- **Ship reports.** `ship.ps1` reports each step to the dashboard, through `Fork/ops/report.ps1`, once
  `Fork/ops/setup.ps1` has stored the dashboard's address and an ingest token. Reporting never fails a ship.

## Install

On the publishing PC, after a first ship, with Oxide closed:

```powershell
Build\stable-tools\release\oxide-release.exe install
```

It installs the newest release of the local feed, puts the launcher in place, and creates the shortcuts "Oxide"
(Start menu and Desktop) and "Oxide (previous build)" (Start menu). `--no-shortcuts` and `--no-launch` leave those
out; `--root <folder>` installs elsewhere, as the tests do. It also registers Oxide as a browser ("Default browser").
Uninstall: close Oxide, run `oxide-release.exe unregister`, then delete `%LOCALAPPDATA%\Programs\Oxide` and the three
shortcuts.

## Certificates

`certs\cacert.pem` is Mozilla's list of root certificates as curl publishes it (https://curl.se/ca/cacert.pem), checked
against the SHA-256 published beside it. The browser's network process trusts it (`bin\cacert.pem`). `ship.ps1` warns
once it is more than 60 days old; to refresh it, download both files, check the hash, replace the file and commit.

## Tests

```powershell
cargo test --manifest-path Fork\stable\Cargo.toml          # the library, and the launcher run against a stand-in browser
.\Fork\stable\tests\real-browser.ps1                       # the real browser in a temporary install, on DISPLAY2
.\Fork\stable\tests\cancelled-quit.ps1                     # Restart to update, called off by a page and by downloads
```

`real-browser.ps1` packs `Build\release`, installs it into a temporary folder, and checks: the browser is the
launcher's child and runs from its release's folder; no console opens; the AppUserModelID; a second launch is handed
over; a newer release is installed beside the running one and the card shows; **Restart to update** (pressed through
UI Automation) restarts on it with the tabs back and says so; closing the window ends everything. It reads window
metadata only, never what is on screen.

`cancelled-quit.ps1` does the same with a page that asks before it is left and a download that cannot be resumed. It
checks that the card comes back, and the browser stays on its build, when the page's prompt is answered **Stay**, and
again when the page is left but the downloads prompt is cancelled; then that the restart goes through once both agree.
Pages ask before they are left only once they have been clicked, so it clicks the page once with the mouse, after
checking that the test's window is the one under the pointer, and puts the pointer back. Both take `-Package` to use a
package made already, and `-Monitor` (default `DISPLAY2`).

## Limits

- **This PC only, for now.** The build is tuned for this PC's processor and relies on the Visual C++ runtime installed
  here; another PC needs a portable build and the runtime.
- **Security fixes come with rebases.** Oxide has Ladybird's fixes only up to the commit the fork is based on.
- **A dev browser blocks a ship**, because both use `Build\release`.
- **Private tabs do not come back** after a restart, as with Ladybird's own restart.
