# Fork notes

This repository is an unofficial personal fork of [Ladybird](https://github.com/LadybirdBrowser/ladybird). It is not
made, endorsed or supported by the Ladybird Browser Initiative.

Its aim is narrow: make GPU-heavy pages (three.js and other WebGL content) run faster in the experimental native
Windows build.

Everything this fork adds outside the browser's own source lives in this folder, so that rebasing onto upstream never
conflicts with it.

## Branches

| Branch | What it is |
|---|---|
| `master` | A plain mirror of upstream `master`. Never committed to here. |
| `windows-perf` | Upstream plus this fork's changes, one commit per change. Rebased onto `master` regularly. |

### Commits taken from upstream ahead of a rebase

On 7 December 2026 upstream `master` was 1,657 commits ahead of the commit this branch starts from. These were picked
from it with `git cherry-pick -x`, each under its own message, because they fix what a user sees or close a hole. A
rebase onto a `master` that holds them drops them. Two needed a change to fit: the test of `718cade1477` names a
setting this fork lacks, and a test of this fork expected the old place of empty WebGL data.

| What | Commits |
|---|---|
| What a page shows | Content inside sticky boxes that vanished (`0c63934064e`, `3b0334c18af`), content under a clip that the planner could not place (`61282053c9f`, from the release branch), layers the window server cannot show, which on Windows logged "Unable to show a sublayer" for every video scrolled out of view and presented frames that changed nothing (`718cade1477`), filters inside SVG images (`853c987bb6c`), scrollbars above positioned boxes (`cabdf7deeff`). |
| Crashes | Cookie and HSTS writes that fail are tried again (`3fa3fc38162`). |
| Security | `resource:` URLs are refused to web content and stay inside the resource directory (`621938ed4f5`, `a0ab0fb706c`, from the release branch), font data is copied out of shared memory before it is decoded (`bb8bf7a5d6a`), WebGL data other than pixel values is copied before it is replayed (`71e5c960d2f`). |
| JavaScript | Five fixes of wrong results in compiled code (`d14e937e9f4`, `9439a090810`, `0f62a5d13d6`, `5b25110567c`, `28a6ff1caed`) and one of modules whose dependencies fail (`a6982b88cd5`). |
| The event loop on Windows | A loop is woken through its completion port (`3ab6467b082`), and posted events are delivered while Windows runs a message loop of its own, as it does while a window is moved (`3c7b8b437a0`). |
| WebGL | Empty data no longer loses the context (`83271771e2c`). What is bound is tracked as GL tracks it (`de1fd7b9135`, `4642410964b`, `dcc6313cf5b`, `1ac2d8e109e`, `c8286c7d03e`, `39f3c92fe29`, `93ddd5a5a6b`, `c95b77de362`, `2fc6e43fe07`), and more of WebGL 2 is there: `getIndexedParameter()`, `isQuery()`, `isSampler()`, `isTransformFeedback()`, RED and RG image uploads, uploads from a pixel buffer, `copyTexSubImage3D()` (`282a929b5f2`, `3c9ce46772c`, `3c16ef112d7`, `7f1d1a1ba2d`, `e1a5db7c347`, `bbab194240e`, `840514ff384`). The commits that add their tests came along. |

## Building on Windows

Needed once: Visual Studio 2022 Build Tools (C++ x64 tools and a Windows SDK), LLVM 22 in `C:\Program Files\LLVM`,
Python 3, rustup, `ccache`, `sccache`, `pkg-config` and `wasm-tools`. Keep the checkout at a short path such as
`C:\lb`: the Qt dependency fails to build under long paths.

```powershell
.\Fork\build.ps1
```

The first run builds every third-party library (Qt, Skia, ANGLE, FFmpeg, ...) and takes hours. Later runs only
rebuild what changed.

```powershell
.\Fork\run.ps1 https://ladybird.org
```

`run.ps1` gives the build a profile folder of its own (`C:\lb-profile`), so it does not touch an installed Ladybird.
The build is called Oxide, and a run without `--profile-path` keeps its profile in `%LOCALAPPDATA%\Oxide`, never in an
installed Ladybird's folder.

## Oxide, the stable app

Oxide is this fork's browser installed as an app of its own (`%LOCALAPPDATA%\Programs\Oxide`, Start menu "Oxide"), for daily
use beside the dev builds. It updates itself from signed releases: `.\Fork\stable\ship.ps1` builds, tests, packs,
signs and publishes one, and Oxide then offers **Restart to update**. See [stable/README.md](stable/README.md).

**Oxide Operations** ([ops/README.md](ops/README.md)) shows all of it on one page: the release live on stable, ships
step by step, what is not shipped yet, each Fork CI run as a graph of its jobs with a timeline and an estimate of when
it ends, trends of run times, tests and the compiler cache over the last 20 runs, and which build each installed Oxide
runs.

## CI

`.github/workflows/fork-ci.yml` runs on every push to `windows-perf`, on GitHub's free standard runners (Ladybird's
own workflows in that folder only run in Ladybird's repository, on paid runners, and are switched off here):

| Job | What it does |
|---|---|
| Oxide's launcher and cloud feed | Formatting and tests of `stable/` (Rust and the Worker) and of `ops/` (Oxide Operations), on Windows. Minutes. |
| Windows, third-party libraries | Configures the Release build on `windows-2025`, which builds the libraries into vcpkg's binary cache. |
| Windows, build and test | Builds everything and runs `ctest`. |
| Linux, third-party libraries; build and test | The same on `ubuntu-24.04`, in Ladybird's CI image (Ubuntu 26.04, Qt 6.10). |

Built from scratch, the libraries take longer than one job may run (six hours), so the library jobs save what they
finished even when they are cut off, and the next run goes on from there. The repository variable `FORK_CI_MODE` sets
how far a run goes: `probe` (tools and caches), `deps` (the libraries) or `full` (the default). The runners have no
graphics processor, so test failures do not fail a run until the tests that need one are known. CI never signs or
publishes anything. A push waits for the run that is going instead of cancelling it.

### Results

The first run that built and tested everything, on both systems, was run 6 (commit `22ff2ba`, 5 December 2026). Run 16
(commit `b72e87e`, the same day) was the first in which every test passed on both, and the first Windows build from the
compiler cache; it took 54 minutes, against 96 for run 15. The WebGL page tests pass on both, without a graphics
processor. Run 16:

| | Windows (`windows-2025`, 4 cores) | Linux (`ubuntu-24.04`, Ladybird's CI image) |
|---|---|---|
| Third-party libraries | 6 min, from the cache (run 6 built the last of them in 36 min; earlier runs had built the rest, cut off or failed) | 2 min, from the cache |
| Build | 15 min, 99.9% from the compiler cache (65 to 70 min without it, below) | 12 min, 99.9% from the compiler cache |
| Test groups (`ctest`) | 49 of 49 passed (`test-js-jit` left out, below) | 105 of 105 passed |
| Page tests | all passed (run 6: 20,868 passed, 142 skipped, 1 timed out) | all passed |

Runs 17 to 28 (5 and 6 December 2026) tested the work on WebGL canvases without alpha, Web Audio and video frames.
Seven of them finished and one failed to build; runs 19, 21, 22 and 27 were replaced by the next push while they
waited for the run before them. The workflow goes on past a test that fails, so that the other tests still run, and
the run is then green all the same: what passed is read from the logs of the two build-and-test jobs
(`gh run view --job <id> --log`), where `ctest` and the page tests each print a total.

| Run | Commit | Windows, test groups | Linux, test groups |
|---|---|---|---|
| 17 | `e2a965c` | 49 of 49 | 105 of 105 |
| 18 | `1344e2a` | 49 of 49 | 105 of 105 |
| 20 | `31fc522` | 49 of 49 | 105 of 105 |
| 23 | `1341de8` | 49 of 49 | did not build (below) |
| 24 | `f7b8fd7` | 49 of 49 | 104 of 105: one page test of 21,016 timed out (below) |
| 25 | `5fb2d37` | 49 of 49 | 105 of 105 |
| 26 | `cdaeaa5` | 49 of 49 | 105 of 105 |
| 28 | `ab801ac` | 49 of 49 | 105 of 105 |
| 29 | `965cff9` | 49 of 49 | 105 of 105 |
| 30 | `485a012` | 49 of 49 | 105 of 105 |
| 31 | `4865717` | 49 of 49 | 105 of 105 |
| 32 | `6b561f7` | 49 of 49 | 105 of 105 |
| 33 | `c4e9f2c` | 49 of 49 | 105 of 105 |

Run 28 took 73 minutes from the push's turn to the last job: 43 minutes for Windows to build and test, 70 for Linux,
whose tests alone took 37 minutes there against 23 to 30 in the runs before.

Runs 29 to 31 (6 December 2026) tested the wait for the GPU's queue, the ticks that follow a display's refreshes,
and the two changes to the WebRTC helper. Run 31 was the first to build the patched copies of `webrtc-mdns` and
`webrtc-util` on Linux. Each run took 60 to 80 minutes from its push to its last job.

Runs 32 and 33 (6 December 2026) tested the log of how a page's frames come about, the display lists that a page no
longer sends again, and the limit on the worker threads of Windows' video decoders. Run 32 took 63 minutes; run 33
waited 16 minutes for it and then took 59.

Runs 34 and 35 (6 December 2026) tested the GPU process that is replaced when the driver removes a device, and the
copy of a WebGL canvas that a 2D canvas makes. Windows passed all 49 groups in run 35, and in run 34 all but the page
test that times out under the runner's load. Linux failed `RustWorkspace` in both and `TestLibWebView` in run 35; both
are in the table below.

Run 36 (6 December 2026) tested the 42 commits taken from upstream and the fix of this fork's test. Every group
passed on both systems, 49 on Windows and 105 on Linux, the JIT's tests on Linux among them. The commits change files
that most of the browser includes, so little came from the compiler cache: the run took 94 minutes, 88 of them for
Windows to build and test.

What failed, and what came of it:

| Failure | Cause | Now |
|---|---|---|
| Linux, `TestRequestServer` (passed the run before) | `FileSystem::remove` followed a link to a directory when it removed a tree recursively, emptying the link's target and then failing to remove the link as a directory. `TestResourceMapSandbox` cleans up a folder that holds such a link, and whether that failed depended on the order the file system listed it in. | Fixed in `Libraries/LibFileSystem/FileSystem.cpp`, with a test in `Tests/LibCore/TestLibCoreDirectory.cpp` |
| Windows, `test-js-jit` | With the JIT on, two of Ladybird's tests near the call stack's limit (`Runtime/long-environment-chain-lookups.js`, `Runtime/reference-text-near-stack-limit.js`) overflow the stack, on this PC as on the runner. The fork changes nothing in LibJS. | Left out on Windows in `fork-ci.yml`; check again after a rebase |
| Windows, `Text/input/HTML/render-blocking-resource-cancellation.html` timed out | The runner's load: it passes three times in three on this PC | Watched; not left out |
| Linux, `RustWorkspace` in runs 34 and 35: `a_multi_draw_carries_the_lists_of_its_draws_one_after_the_other` of `libweb_bindings_rust` | A commit taken from upstream gives WebGL data that is empty the empty span, and this fork's test still expected the lists of a multi-draw without draws to start past the end of the payload. The page tests and the Compositor's tests were run for that commit on this PC, and not this crate's | Fixed (commit `fc980fe`) |
| Linux, `TestLibWebView` in run 35: a page crashed in `view_source_of_source_page` | `navigate_to_a_fragment` verifies that a document without a latest entry is the initial `about:blank`, and the document of the source page was not. That is Ladybird's code, which the fork leaves as it is there. The test passes on this PC, and passed in every run before | Watched |
| Linux, one media page test in runs 13, 15 and 24: `Text/input/HTML/createImageBitmap-video.html` failed (a pixel's colour) in 13, `Text/input/HTML/media-source-waiting-at-end-of-appended-audio.html` timed out in 15 and again in 24 | Each passed in the other runs, the second in seven of the eight Linux runs since 15; most likely the runner's load | Watched; not left out |
| Linux build, run 23: `Libraries/LibAudio/PumpThreadPriority.h`, "private field 'm_task' is not used" | Only Windows has something to give back when the audio pump ends, so nothing read the two fields that keep it elsewhere, and Clang refuses such a field when warnings are errors. The build on this PC is the Windows one | Fixed (commit `f7b8fd7`): the fields are marked as possibly unused. Run 24 built |
| Oxide's launcher, `holds_a_second_launch_until_the_browser_is_up` (run 15) | The test reads the stand-in browser's `runs.jsonl` while it is written, and `writeln!` wrote each line in pieces, so the test read half a line | Fixed in `stable/crates/oxide` (commit `b72e87e`): one write per line, and the tests skip an unfinished last line |

**The Windows compiler cache.** Every Windows build compiled everything (65 and 67 minutes in runs 6 and 9), while Linux
answered 99.9% of its compiles from the cache. Oxide Operations, reading the build logs, showed why: ccache counted
none of the 3,140 Windows compiles as cacheable ("Unsupported compiler option"), the same on this PC. clang-cl hands
the compiler an option it does not take itself through `/clang:`, and ccache refuses any compile with one; each had
four: `-clang:-std=c++23` from CMake, and `-ffp-contract=off`, `-fstrict-flex-arrays=2` and
`-ftrivial-auto-var-init=zero` from `Meta/CMake/compile_options.cmake`. Those now go as `/std:c++23preview`, through
`-Xclang`, and as clang-cl's own option (a row of the table below): the compiler gets the same options, and the
machine code of four files compiled both ways is the same. On this PC a rebuilt library then came entirely from the
cache (44 of 44 compiles).

Run 13 still had all 3,140 uncacheable. Since version 4.3, CMake asks clang-cl for each compile's dependency file
through `/clang:` too (`-clang:-MD -clang:-MT<object> -clang:-MF<file>`); the runner's CMake does, while the CMake 3.31
of Visual Studio on this PC uses `/showIncludes`. `compile_options.cmake` now goes back to `/showIncludes` when CMake picks
the `/clang:` form; Ninja gets the same headers from it. To find that out in a minute rather than after an hour, the
Windows libraries job now compiles one file twice, and when the second time is not from the cache, prints ccache's
reasons and warns ("Check that the compiler cache keeps a compile"). Only a build that finished prunes the compiler
cache: run 13's Linux build hit only 47%, because cancelled run 12 had saved the part of the cache it reached.

That worked: in run 15 all 3,140 Windows compiles were cacheable, and the build saved a 660 MB cache (every earlier one
was empty). In run 16, 3,136 of the 3,140 came from it, and the Windows build took 15 minutes instead of 70.

Earlier runs found three more, all fixed: two Direct3D-only helpers that broke the Linux build under `-Werror`
(commit `011b7b2`), the WebGL extensions Linux enabled from the start (a row of the table below), and `TestProfile`
taking the data folder to be called Ladybird (commit `7b1d374`). The setup fixes are in the history of `fork-ci.yml`
and `ci/windows-environment.ps1` (LLVM 22, no `subst` drive, Ladybird's vcpkg).

## Changes to the browser

Each is a commit of its own on `windows-perf`, measured before and after with the benchmark in `bench/`. The numbers
are in [bench/results/README.md](bench/results/README.md).

| Change | Where | Switch |
|---|---|---|
| WebGL frames are ordered before compositing by a GPU fence that ANGLE's Direct3D 11 device and Skia's Direct3D 12 device share, instead of stopping the GPU process on every frame until the GPU is idle (`glFinish`). | `Services/Compositor/OpenGLContext.cpp` | `LADYBIRD_WEBGL_SYNC=finish` brings the old behaviour back. `LADYBIRD_WEBGL_SYNC_LOG=1` prints how long each frame waited. |
| Pixels of a canvas or an image that becomes a WebGL texture are copied into the layout WebGL wants, where that changes no value, instead of being drawn into it with Skia on the CPU. Rows that need arithmetic (alphas other than none and all, unless they are kept as they are) are still drawn. | `Services/Compositor/BitmapExport.cpp` | `LADYBIRD_WEBGL_UPLOAD_CONVERSION=draw` brings the old behaviour back. |
| The WebGL extension `WEBGL_multi_draw` is offered, so a page draws a batch of objects (a three.js `BatchedMesh`) with one call that carries a list, instead of a uniform and a draw call per object. | `Libraries/LibWeb/Bindings/Rust/src/web_gl/web_gl_multi_draw.rs`, `Services/Compositor/Rust/src/webgl/custom.rs` | `LADYBIRD_WEBGL_HIDDEN_EXTENSIONS=WEBGL_multi_draw` hides it from pages. The variable takes any extensions' names, separated by commas. |
| A page keeps to the GPU process's pace. It reuses the memory it shares with the GPU process for WebGL calls as soon as they are executed (a ring), instead of filling it and then waiting for all of it; and it is not asked for another animation frame while two of its WebGL frames wait to be executed. Fewer frames are drawn, and three times as many of them are handed to Windows. | `Libraries/LibWeb/Bindings/Rust/src/web_gl/proxy/recorder.rs`, `Services/WebContent/PageClient.cpp` | `LADYBIRD_WEBGL_FRAMES_AHEAD` takes another number of frames, or `unbounded`. `LADYBIRD_WEBGL_COMMAND_REGION=linear` brings the old use of the memory back. `LADYBIRD_WEBGL_PACING_LOG=1` prints how far ahead each page was. |
| The GPU process shows each WebGL frame before it executes the next one. A frame tick, the GPU's report that a frame is finished, and the hand-over of a frame to Windows each waited for a turn of the GPU process's event loop, and a page that is a frame ahead keeps those turns away. All three now get their turn before each WebGL frame is executed. Two and a half times as many frames are handed to Windows, and twice as many where the GPU is the limit. | `Services/Compositor/CompositorState.cpp`, `Services/Compositor/VSyncScheduler.cpp` | `LADYBIRD_WEBGL_FRAME_TICKS=timer` brings the old behaviour back. |
| Before the GPU process executes a page's next WebGL frame, it waits for the GPU to finish the frame that is on its way to the window, if another is ready to be painted behind it, and then paints that one. Where the GPU is the limit, the frame on its way was never finished at the moment anyone looked, and a third of what the page drew was handed to Windows. Now all of it is, two and a half times as many frames. On the monitor that came to two thirds of them, which the next change takes up. | `Services/Compositor/CompositorState.cpp`, `Services/Compositor/VSyncScheduler.cpp`, `Libraries/LibGfx/Direct3DContext.cpp` | `LADYBIRD_WEBGL_FRAME_TICKS=nowait` leaves the wait out. |
| A frame that shows a page's WebGL drawing has finished once the GPU has drawn it, so that the GPU process waits for it before it gives the GPU the page's next WebGL frame. Since the fence of the first change, a frame that changed nothing but a WebGL canvas had finished the moment it was submitted, and the page's next frame got to the GPU ahead of the copy that shows this one: where the GPU is the limit, frames went out in pairs and the monitor showed one of each pair. Frames now go out evenly, and a tenth to a fifth more pictures reach the monitor there. A fifth of the frames still did not, which the next change takes up. A page whose frames take about as long as the monitor's refresh paid for it when this was measured: one such scene drew a tenth fewer frames and showed as many, and another lost a steady 60 on the 60 Hz monitor in two runs of four. | `Services/Compositor/CompositorState.cpp`, `Libraries/LibGfx/Direct3DContext.cpp`, `Services/Compositor/OpenGLContext.cpp` | `LADYBIRD_WEBGL_FRAME_FINISH=early` brings the old moment back. `LADYBIRD_WEBGL_FRAME_TICKS=drawingfirst` leaves out the wait before a WebGL frame is given to the GPU. |
| A frame that waits for nothing but a page's WebGL drawing is handed to Windows as soon as it is submitted, instead of once the GPU has finished it. A WebGL canvas reaches Windows by a copy into a swap chain of its own, and that copy waits in the GPU's queue behind the drawing, so nobody has to hear first that the GPU has finished. Where the GPU is the limit every frame now reaches the monitor: 68 pictures a second of 68 frames in one scene and 62 of 62 in the other, where the hand-over before put up 50 to 54 of 70 and 45 to 47 of 63. A frame that also repaints part of the page is handed over as before, so a page that changes its own text or a 2D canvas every frame gains nothing. One scene that the page's script limits puts about four in a hundred fewer of its frames on the monitor. | `Services/Compositor/CompositorState.cpp`, `Services/Compositor/Rust/src/core/presenting.rs` | `LADYBIRD_WEBGL_FRAME_HAND_OFF=finished` brings the hand-over of the row above back. |
| Before the GPU process gives the GPU a page's next WebGL frame, it waits for the copies that show a frame it has just handed over. A page that repaints something of its own every frame (its text, or a 2D canvas such as a frame-rate meter) keeps the later hand-over of the row above: a part of the page that is repainted is a texture that Windows reads as it is. The copies of such a frame ran in no order with the next WebGL frame. When something else uses the GPU as well, every frame handed over now reaches the monitor, and the pictures follow one another more evenly (99% within 27 to 30 ms instead of 34 to 39 ms), for four frames in a hundred fewer drawn. With the GPU to itself nothing was lost before either, and the wait costs under one frame in a hundred. No page draws more frames for this. | `Services/Compositor/CompositorState.cpp`, `Services/Compositor/Rust/src/core/presenting.rs` | `LADYBIRD_WEBGL_FRAME_COPIES=unordered` leaves the wait out. |
| Two switches for comparing the two ways the GPU process has of handing frames to Windows: textures that Windows shows as they are (the default where Windows can), and swap chains that frames are copied into. Swap chains put every frame on the monitor where the GPU is the limit. The default did not until the row above, and is level with them since. | `Services/Compositor/Rust/src/window_server/direct_composition/` | `LADYBIRD_COMPOSITION_TEXTURES=off` has frames copied into swap chains. `LADYBIRD_COMPOSITION_HAND_OFF=finished` has those handed over only once the GPU has finished the frame, as textures are. |
| The log of frames shown (`--stats-log-dir=<folder>`) works on Windows. It stopped the browser at startup. | `Libraries/LibCore/StatsLog.cpp` | |
| Closing the last window ends the browser with 0. It crashed on its way out (an access violation): an event still queued held the Hub's UI connection, whose destructor then used the application after it was gone. | `Services/Hub/ConnectionFromUI.cpp` | |
| A second start with the profile of a browser that runs (a link from another app) hands its URLs over and ends with 0. It failed an assertion after handing them over, as it connected a UI to a Hub that had already stopped. | `UI/Qt/Application.cpp` | |
| A build can be given another name and data folder (`LADYBIRD_PRODUCT_NAME`, `LADYBIRD_DATA_DIRECTORY_NAME`); this fork builds as Oxide. The browser's side of the stable app (update notices, restarts through its launcher, taskbar identity) does nothing unless Oxide's launcher started it. | `Libraries/LibCore/`, `Libraries/LibWebView/`, `UI/Qt/StableChannel.cpp` | |
| On Linux, a WebGL context starts with its extensions disabled, as on Windows, and a page enables each with `getExtension()`. Ladybird created Linux contexts with every extension enabled, for the one its drawing buffers need (`GL_OES_EGL_image`), so a shader could use an extension the page had never asked for; Fork CI's Linux run caught it in `Text/input/WebGL/multi-draw.html`. That one extension is now asked for, as on Windows. Not yet tried on a Linux desktop with a GPU. | `Services/Compositor/OpenGLContext.cpp` | |
| Windows builds compile through ccache. clang-cl took four options through `/clang:` (the C++ standard, from CMake, and three of Ladybird's), and ccache calls any compile with one uncacheable, so every Windows build compiled everything. The C++ standard goes as `/std:c++23preview` with clang-cl 22 or later, two options through `-Xclang`, and one as clang-cl's own; the compiler gets the same options, and the machine code is the same. CMake 4.3 and later also ask for the dependency file through `/clang:`; it goes back to `/showIncludes`, as before. | `Meta/CMake/compile_options.cmake` | |
| Removing a folder with everything in it takes a link to a directory away as the link itself. It followed the link, emptied its target, wherever that was, and then failed to remove the link as a directory; Fork CI's Linux run failed `TestRequestServer` on it, depending on the order the file system listed the folder in. | `Libraries/LibFileSystem/FileSystem.cpp` | |
| On Windows, a profile given with `--profile-path` keeps its socket and lock files in `%TEMP%`, as a named profile does, instead of in the profile's own `runtime` folder. A process of an MSIX-packaged app (anything started from the Claude desktop app) can neither connect to nor remove an AF_UNIX socket under `%LOCALAPPDATA%`: a second start could not hand its URLs over, quitting failed an assertion, and the socket left behind stopped every later start. A socket's path also has to fit in 108 bytes. | `Libraries/LibWebView/Profile.cpp` | |
| A WebGL canvas that a page creates with `alpha: false` gets a drawing buffer without alpha, as in Chrome. The page's `alpha` and `premultipliedAlpha` never reached the GPU process: every drawing buffer had alpha, whatever `getContextAttributes()` said, and where a page wrote an alpha below 1 the canvas showed what is behind it. three.js r128 creates its canvas without alpha unless told otherwise, and a page whose materials keep other data in alpha had its models in the colour of the page's background. The buffer's shared Direct3D texture is now given to ANGLE as one without alpha: what a page writes to alpha is dropped, alpha reads as 1, and `ALPHA_BITS` is 0. `premultipliedAlpha` is carried to the GPU process as well, and nothing acts on it yet. | `Services/Compositor/OpenGLContext.cpp`, `Libraries/LibWeb/Bindings/Rust/src/web_gl/drawing_buffer_alpha.rs` | `LADYBIRD_WEBGL_CONTEXT_ALPHA=ignore` gives every canvas a drawing buffer with alpha, as before. |
| The clear of a WebGL drawing buffer between two frames is of all of the buffer, as WebGL has it. It was a clear in whatever state the page had left: a scissor, a colour, depth or stencil write mask that was off, or `RASTERIZER_DISCARD`, kept it from part of the buffer, and the frame before stayed there under the next one. They are now taken away for the clear and put back after it. | `Services/Compositor/Rust/src/webgl/custom.rs` | `LADYBIRD_WEBGL_FRAME_CLEAR=limited` brings the old clear back. |
| A log of the errors that GL raises for a page, each with the WebGL command or call that raised it. A page learns of an error only when it asks, and never what raised it. The page collects the same errors as without the log. GL is asked for its errors after every command, so a page draws more slowly while it is on. | `Services/Compositor/Rust/src/webgl/replay.rs` | `LADYBIRD_WEBGL_ERROR_LOG=1` turns it on. |
| An oscillator of the type square, sawtooth or triangle, or with a wave of the page's, reads its samples from tables that are made once for each wave, as Chromium does. It added up a sine for each partial below half the sample rate, for every sample: thousands for a low note, which cost more time than the sound lasts, and the sound of a page with a few such oscillators came in pieces. The waves are now also as loud as in other browsers; a square was a fifth louder. | `Libraries/LibWeb/Rust/src/web_audio/rendering/wave_tables.rs` | `LADYBIRD_AUDIO_OSCILLATOR=additive` brings the sums back. |
| A log of how the thread that makes a page's sound keeps up: once a second, how often it came round and how late, how long it took to make the sound it was asked for, how little was left in the ring it writes to, and how much the loudspeakers got as silence because the ring had run out. The audio process counts that silence in the memory it shares with the page. | `Libraries/LibAudio/PumpLog.cpp` | `LADYBIRD_AUDIO_LOG=1` turns it on. |
| The thread that makes a page's sound comes round when it is meant to, on Windows. It waited for 15 ms after each round with a timeout that Windows ends on the next tick of its timer, 15.6 ms apart, and so came round every 30 to 45 ms, by which time its ring of 60 ms had run low, and ran out while the sound to refill it was made: a page with Web Audio played up to 190 ms of silence in a second. Rounds are now due 15 ms apart however long each took, and the process asks Windows for ticks of 1 ms while a stream of its wants sound. | `Libraries/LibAudio/PumpPacing.cpp` | `LADYBIRD_AUDIO_PUMP_WAIT=coarse` brings the old waits back. |
| The thread that makes a page's sound runs ahead of ordinary threads, on Windows: it joins the "Pro Audio" task of the Multimedia Class Scheduler Service, as the thread that plays the sound in the audio process does. At the priority of every other thread it waited its turn on a busy PC: with every processor kept busy, a page with Web Audio played 1.2 s of silence in 15 s, and none with the change. The service takes the priority away for a while from a thread that uses a processor without pause. | `Libraries/LibAudio/PumpThreadPriority.cpp` | `LADYBIRD_THREAD_PRIORITIES=off` leaves the thread at normal priority. |
| A `BiquadFilterNode` that gets silence and has nothing left in it is not worked out. A page that plays each note through a filter of its own leaves hundreds of them behind, connected and unused, until the garbage collector takes them, and each was worked out for every block of 128 samples: after 50 seconds of eight notes a second, they cost as much time as all the sound that was playing, and the sound came in pieces. What such a filter puts out is the same silence as before. | `Libraries/LibWeb/Rust/src/web_audio/rendering/render_nodes.rs` | `LADYBIRD_AUDIO_FILTERS_AT_REST=run` has them worked out again. |
| A log of how evenly a video's frames go on show: once a second for each video that plays, how often it was updated, how many frames it showed, how far apart and how long after their time, how many frames were due and never shown, how many of the updates were ticks of the display that shows it, how often the decoder had no frame ready, and how far the video's clock ran from the wall clock between two updates. | `Libraries/LibMedia/Sinks/VideoCadenceLog.cpp`, `Libraries/LibMedia/Sinks/DisplayingVideoSink.cpp` | `LADYBIRD_VIDEO_LOG=1` turns it on. |
| A video's frames are chosen for the ticks of the display that shows it, and kept in step with them. Before, the newest frame whose time had come was taken whenever anything updated the video, about 120 times a second: where the times of the frames fell close to those moments, a millisecond decided whether a frame was taken now or a tick later, so one frame stayed for two ticks and the next was never shown. A clip of 60 frames a second on a monitor of 60 Hz lost up to a third of its frames that way, for as long as the two stayed close, and the page was told that none was dropped. Now only a tick of the video's own display chooses a frame, for the time at which what the tick paints reaches the screen, and a frame is due when it is late by a time that is kept away from how late the frames lately were, counted from the tick before each (`VideoFramePace`): frames whose times fall on the ticks are all taken half a tick before or after their time. That time moves only when the video's clock drifts against the display's, and then one frame is shown twice or left out, as it must be. A video whose frames fall all over the ticks (60 frames a second on 144 Hz) is shown as before. | `Libraries/LibMedia/Sinks/VideoFramePace.cpp`, `Libraries/LibMedia/Sinks/DisplayingVideoSink.cpp`, `Libraries/LibMedia/MediaTime.h`, `Services/Compositor/CompositorState.cpp`, `Services/Compositor/Rust/src/core/presenting.rs` | `LADYBIRD_VIDEO_FRAME_SELECTION=now` chooses frames as before. |
| A frame of a video that was due and never shown counts as dropped. A page asks `getVideoPlaybackQuality()` how many frames a video dropped, and a video site goes by the answer when it chooses a size and a frame rate. Before, a frame that an update passed over counted as presented wherever the update ended at a frame that was on time, so a video that showed two frames of three told its page that it dropped none. Now, of the frames that one update takes, the one it ends at is presented and the others are dropped, as long as a display shows the video. A video that nothing shows (a tab in the background, a video scrolled out of sight) passes over most of its frames and counts them as before, and so does the first tick after such a time. `presentedFrames` of `requestVideoFrameCallback` goes up by one for each frame shown. | `Libraries/LibMedia/Sinks/DisplayingVideoSink.cpp`, `Services/Compositor/CompositorState.cpp` | `LADYBIRD_VIDEO_DROPPED_COUNT=upstream` counts as before. |
| A wait for the GPU goes on until the GPU has done what the wait is for. Before a page's next WebGL frame goes to the GPU, the GPU process waits for the frame that is in flight, for 100 ms at most, and all its waits share one event that the GPU's queue sets. A wait that gave up left its request with the queue: the event set for it later ended the next wait, which was for later work, that wait left its own request for the one after it, and so on. After one frame that took the GPU more than 100 ms, as the first frame of a heavy WebGL page can, the process waited for nothing, for every page it showed from then on, unless the queue happened to reach two marks at once. In the two starts where that was followed step by step from a scene's first frame, a scene of 2,000,000 boxes ran at 47 and 46 frames a second for all its time instead of 60. Now an event that was set for other work is passed over. A scene that takes the GPU 130 ms a frame has every frame it draws shown, 133 ms apart, where one or two of 77 were never shown and the frame before stayed for 232 ms. That the scene of 2,000,000 boxes keeps its 60 with the change is not yet counted, since the PC was in use. | `Libraries/LibGfx/Direct3DContext.cpp`, `Libraries/LibGfx/WaitForMark.h` | `LADYBIRD_GPU_MARK_WAIT=first` has the first setting of the event end a wait again. |
| The ticks of a display follow its refreshes. Before, a timer counted the ticks off by the refresh rate that the display's mode tells, on a clock of its own: against a monitor of 60.0017 refreshes a second its ticks wandered through the refreshes once in ten minutes, and for some three of the ten the frames were done about when the window manager puts together what a refresh shows. Some frames were then in time for a refresh and others just missed it, and the monitor showed one frame for two refreshes and the next for none, up to three times a second. Now the UI tells the compositor which monitor a window is on, a thread hears the vertical blanks of each monitor that shows a page, and the ticks are kept in one place against them. Where Windows tells when its window manager begins the frames that it hands the monitor (Windows 11), that place is such that a frame is drawn in full half way between the frame of one refresh and the frame of the next, going by how long frames took of late, and the ticks move only when that place is more than 1.5 ms from where they are, no more often than once a second; elsewhere the ticks come at the refreshes. Of 18,000 refreshes of that monitor while a video of 60 frames a second played, one showed none or two frames; with the timer it was 140 of 9,000. A display whose blanks are not heard keeps the timer, as does Linux; on macOS the ticks were the display's own before. | `Services/Compositor/DisplayRefreshGrid.cpp`, `Services/Compositor/DisplayBlanksWindows.cpp`, `Services/Compositor/VSyncScheduler.cpp`, `Services/Compositor/CompositorState.cpp`, `UI/Qt/WindowScreenObserver.cpp` | `LADYBIRD_VSYNC_SOURCE=timer` brings the timer's ticks back. `LADYBIRD_VSYNC_SOURCE=refresh` has the ticks come at the refreshes, whenever the window manager begins its frames. With `LADYBIRD_VIDEO_LOG=1` the GPU process prints what it hears of a display and where its ticks come. |
| A page that makes a WebRTC connection no longer has Windows Security ask whether the browser's WebRTC helper may take connections. Unless a page may use the camera or the microphone, its host candidates carry mDNS names in place of the computer's addresses, and for those names the helper opened UDP port 5353 on every interface. Windows asks its user about a program that opens a port to the network, once for each folder the program is run from, and the helper is run from a new folder after every update. Now, on Windows, the helper opens the port on the loopback interface only, which Windows asks nothing about, and the names are asked for and answered among the programs on this computer: the helper's mDNS sockets were bound to `0.0.0.0:5353` before and to `127.0.0.1:5353` after. A name is answered with the address of the interface that traffic to the Internet leaves by; before, a peer on the same computer was told the loopback address, which a candidate's socket cannot send to. What is given up: a peer on another computer of the local network that also hides its address behind such a name no longer finds this browser by name, nor is found by it, and the two connect only through the page's STUN or TURN server. A peer that shows its address connects as before. The browser builds with a copy of `webrtc-mdns` for this. | `Libraries/LibWebRTC/Rust/src/mdns.rs`, `Libraries/LibWebRTC/Patched/webrtc-mdns` | `LADYBIRD_WEBRTC_MDNS=network` opens the port to the network again. |
| Two WebRTC peers on the same computer connect, on Windows, and a candidate that sent a check to a closed port still hears its peer. There, the receive after a datagram that a UDP socket sent to a closed port fails once, with an error that says nothing about the datagrams that wait, and the ICE agent took nothing more from a candidate's socket after an error. Its checks go to closed ports as a matter of course, since every address that a peer's name stands for is tried with the ports of all of the peer's candidates, so the candidate that could reach the peer was often one that no longer heard it: a page with two peer connections and a data channel between them never got past "connecting" (not open after 15 s), and the channel opens at once with the change. Now a receive passes such an error over and gives the next datagram. The browser builds with a copy of `webrtc-util` for this. | `Libraries/LibWebRTC/Rust/src/udp.rs`, `Libraries/LibWebRTC/Patched/webrtc-util` | `LADYBIRD_WEBRTC_UDP_RESETS=stop` has a socket stop at such an error again. |
| A log of how a page's frames come about: once a second for each page that wanted a frame, how many ticks of its display came, how many of them wanted a frame and how many of those while a scroll or another animation of the GPU process's own ran, how many frames were painted, how many ticks were held back because the GPU had not finished the frame before, how many tiles were rastered and how many of them in place of other content that their layer held there (which a scroll alone brings few of, and content that changes where it is brings in every frame), how many frames took a new plan of layers into use, how long painting took and how long the GPU took from there, and how many display lists, and how many visual context trees without one, the page sent meanwhile. | `Services/Compositor/Rust/src/core/frame_pace_log.rs`, `Services/Compositor/Rust/src/core/presenting.rs`, `Services/Compositor/Rust/src/presenting/tiles.rs` | `LADYBIRD_FRAME_LOG=1` turns it on. |
| A page that writes to itself in every frame no longer sends the GPU process its whole display list in every frame. A recording gives its display list a new id whenever anything it reads has changed, and the items that hit testing reads change with every layout: a page whose script lays something out in each animation frame, as the pages of social sites do while they are scrolled, sent the same list again for every frame, 199 times a second on a display of 200 Hz, and with each the GPU process took the list in, checked it and made a new plan of layers. Now a list that holds what the GPU process's list holds goes as its visual context tree alone: the same chunks, which are named by their contents, the same window, colours and scrolling metadata, but for the place of a viewport that the GPU process scrolls itself, and the same fonts and pictures. Scrolling such a page (`bench/scenes/scrollfeed.html?writes=1`), six runs of each taken in turn, display lists fell from 199 to 8 a second, new plans of layers from 148 to 8, and the median time to paint a frame from 1.05 to 0.87 ms. The frames shown did not change beyond what runs differ by on a busy PC (185 and 188 a second). On x.com display lists fell from 141 to 51 a second and the frame rate did not change: other things hold it back there. | `Libraries/LibWeb/Rust/src/painting/presentation.rs`, `Libraries/LibWeb/Rust/src/painting/record/mod.rs` | `LADYBIRD_REPEATED_DISPLAY_LISTS=send` sends every list again. |
| The decoders that Windows ships for H.264 and HEVC video are told how many worker threads to start: four at most, as the decoders of the other codecs get. Left to themselves they start one for every logical processor and hand each a part of every picture, and on a PC with 32 of them most of the processor time a video took went into waking threads: a video of 1920x1080 at 60 frames a second kept the video process busy for 16.5 s of processor time in 15 s of playing, and takes 11.6 s now (three runs of each taken in turn), showing the same frames. On x.com, where one video of 30 frames a second plays while the page is at rest, the video process took 8.9 s in 15 s before and 7.6 s after. | `Libraries/LibMediaCodecs/WindowsMediaFoundation/WindowsMediaFoundationVideoDecoder.cpp` | `LADYBIRD_VIDEO_DECODE_THREADS=default` leaves the count to the decoder, and a number from 1 to 64 sets it. |
| The GPU process notices when the graphics driver has removed a device it draws with, and the browser replaces it. A driver removes a device whose work hung the GPU. Before, nobody noticed: the process stayed, every WebGL canvas of every page kept the last colour it was cleared to, for good, while the rest of the page was drawn as usual, and no page was told that its context was lost. That is what a three.js game showed after two minutes of play: its whole scene one pale colour, with the buttons above it intact. Windows had logged a driver error in the same second, and the browser's log held nine lines a second from then on saying that ANGLE's Direct3D 11 device was unavailable. Now the device is asked at every WebGL frame and at every frame of a page whether it was removed, the browser is told once, and it starts a new GPU process the way it does after one has crashed: pages get `webglcontextlost`, and those that ask for it get their context back. A device lost three times within five minutes is not replaced a fourth time, so a page that hangs the GPU over and over cannot keep the browser restarting. | `Services/Compositor/GpuDeviceLoss.cpp`, `Services/Compositor/OpenGLContext.cpp`, `Services/Compositor/CompositorState.cpp`, `Libraries/LibGfx/Direct3DContext.cpp`, `Libraries/LibWebView/Application.cpp` | `LADYBIRD_GPU_DEVICE_LOSS=ignore` keeps the GPU process that lost the device. For testing, `LADYBIRD_GPU_DEVICE_LOSS_AFTER_WEBGL_FRAMES=600` has a GPU process take its 600th WebGL frame for such a loss. |
| A 2D canvas that draws a WebGL canvas gets the picture the WebGL canvas held then. Pages that draw glass with one WebGL canvas draw one element into it, copy that into the element's own 2D canvas with `drawImage()`, and go on to the next element, many times within a frame. The copy was only noted, and done when the 2D canvas was next flushed; the WebGL canvas takes its buffers in turn, so three copies later the page was drawing into the buffer that the first copy was still to come from. On a site that draws its buttons this way, some buttons were missing and others had a stray ring, the picture of another element. `bench/scenes/copycheck.html` draws eight canvases this way: one of them held another's picture in 121 of 121 checks before, and none in any check after, and Chrome holds none. Now the copy goes to the GPU when it is made, and the WebGL canvas leaves that buffer alone until the GPU has done it: it draws into another buffer, a fourth one if need be, and waits for the GPU only when all of them are still being copied from. | `Services/Compositor/CanvasHost.cpp`, `Services/Compositor/OpenGLContext.cpp`, `Services/Compositor/WebGLColorBufferTurns.h`, `Services/Compositor/Canvas2DCommandPlayer.cpp` | `LADYBIRD_WEBGL_COPY_OUT=unordered` does the copies when the 2D canvas is flushed, as before. |
| An element with `backdrop-filter` that holds content the GPU process moves by itself (a transform that a CSS animation changes, a scroller, a box that sticks) no longer goes into one layer with that content. Before, the bars that pulse in the frosted bar at the top of `bench/scenes/scrollfeed.html?pulse=1` were part of the bar's layer, and each of the display's 200 frames a second rastered the tile of 1024 by 512 pixels they are in. Now the element is composited around layers of what it holds, as an element with an opacity already was: the bars are rastered once and then only moved, and a scroller in a frosted card gets a layer of its own in the same way. At rest the scene rasters no tile (200 a second before), painting a frame takes 0.7 to 0.9 ms at the median (0.9 to 1.0 before), and the GPU process uses 3.25 s of processor time in 6 s (3.39 and 3.45 before). Most of what is left is the blur itself, which is still made anew in every frame the bars move in: without the blur a frame takes 0.3 ms. The picture is the same: a still page with such a bar shows no pixel of difference between the two groupings, and with a scroller in a frosted card on it, only the scroller's translucent scroll bar differs, by 2 levels of 255 at most. An element whose backdrop a mask draws, or that blends with what is below it, is placed whole as before, and so is one that holds nothing but one animated box. | `Libraries/LibCompositing/Rust/src/display_list/layers/planning.rs` | `LADYBIRD_BACKDROP_FILTER_GROUPING=whole` places such an element whole in one layer, as before. |
| A tab whose page process the GPU process cuts off shows the crash page, and no longer freezes. The GPU process cuts the connection of a page process that sends it something it rejects, such as WebGL data that lies outside its message. The page process cannot tell that from the GPU process itself going away, so it waited for the browser to connect it to a new one. The browser was never told, and the GPU process was still running, so none came: the tab kept its last picture and took no clicks or keys, for good, and nothing on screen said why. It was seen when the GPU process rejected an empty span of WebGL data, which a commit taken from Ladybird has since stopped it doing. Now the GPU process tells the browser which connection it cut and what for, and the browser ends that page process the way it ends one whose message it rejects itself: the tab shows "This tab crashed", and Reload starts a new process. Tried with a page that draws a WebGL canvas and a GPU process told to reject its 1,200th frame: before, the page's frame count stood at 1,200 in pictures eight seconds apart; now the page process is ended in the millisecond of the cut, the crash page shows, and after Reload the page draws on past frame 2,500. A worker's connection, which only draws canvases, is not a page process's, and its cut is only logged. | `Services/Compositor/ConnectionFromWebContent.cpp`, `Services/Compositor/ConnectionFromClient.cpp`, `Services/Compositor/CompositorControlClient.ipc`, `Libraries/LibWebView/Application.cpp`, `Libraries/LibWebView/WebContentClient.cpp`, `Services/Compositor/Rust/src/core/rejection_on_request.rs` | `LADYBIRD_PAGE_CUT_OFF_BY_COMPOSITOR=wait` leaves the page process waiting, as before. For testing, `LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME=1200` has a GPU process reject the 1,200th WebGL frame presented to it. |

Frames handed to Windows are not yet pictures on the monitor. The fourth to sixth rows count the first. The second
was first counted for the seventh, with `bench/on-screen.py`.

Tried and not kept, with the reasons in the same file:

| Change | Kept as |
|---|---|
| WebGL buffers shown by Windows as they are, without a copy into a swap chain per frame. No gain where it worked, and the picture froze whenever the GPU was the limit. | `notes/webgl-direct-presentation.patch` |
| A frame that is handed over just before a page's next WebGL frame, shown only once the GPU has that WebGL frame. Where the GPU is the limit, a page that repaints something of its own every frame drew four frames in a hundred more, and every picture reached the monitor about 13 ms later: Windows' window manager composes in the millisecond that this takes away. | `notes/webgl-show-after-next-frame.patch` |

The switches are environment variables, read when the browser's processes start, so they are set before the browser
is:

```powershell
$env:LADYBIRD_WEBGL_SYNC = 'finish'; .\Fork\run.ps1 https://threejs.org/examples/
```

## Files

| File | Purpose |
|---|---|
| `env.ps1` | Loads the build environment into the current PowerShell session. |
| `build.ps1` | Configures and builds into `Build\release`. |
| `run.ps1` | Starts the built browser with a separate profile. |
| `stable/` | Oxide, the stable app: its launcher, release tool, cloud feed Worker and `ship.ps1`; see [stable/README.md](stable/README.md). |
| `ops/` | Oxide Operations, a private dashboard of Fork CI, the stable feed's releases and the installed copies of Oxide (a Cloudflare Worker behind Cloudflare Access); see [ops/README.md](ops/README.md). |
| `ci/windows-environment.ps1` | Prepares a GitHub Windows runner for `fork-ci.yml`. |
| `ci/setup/` | Ladybird's CI setup action without its macOS steps, whose third-party action the fork's Actions settings do not allow. Compare it with `.github/actions/setup` after a rebase. |
| `bench/` | WebGL benchmark scenes and the tools that record their results; see [bench/README.md](bench/README.md). |
| `notes/webgpu-trial.md` | What a trial of WebGPU through Dawn showed, what it would cost, and a recommendation. |
| `trials/webgpu-dawn/` | The trial itself: builds Dawn with the browser's package manager and draws into the browser's kind of shared texture (`.\Fork\trials\webgpu-dawn\build.ps1`). |
| `tools/sample.ps1` | Shows where a running process spends its CPU time (`.\Fork\tools\sample.ps1 -Name ladybird-render`). Needs no admin rights. Not to be run while a benchmark is being recorded. |
| `tools/test-rust.ps1` | Runs the unit tests of one of the browser's Rust crates (`.\Fork\tools\test-rust.ps1 -Crate libweb_bindings_rust -Filter web_gl::`). The build's own targets for this do not link on Windows; the script says why and what it does about it. |
| `tools/netlog.py` | Records what pages ask of the network, through the DevTools server of a browser started with `--devtools`, in a form that can be shown to someone else: for each request to the hosts named, the method, the path, the status, the size and type of the reply and how long it took, the names of the headers and of the query parameters, and of a reply that refuses something the codes and messages of its errors (`python Fork\tools\netlog.py --hosts example.com --out record.jsonl`). It never asks the browser for what a request sent or for cookies, and keeps the values of a few headers only, none of which holds a secret. Its tests are in `tools/test_netlog.py`. |
