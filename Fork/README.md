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
| A frame that shows a page's WebGL drawing has finished once the GPU has drawn it. Since the fence of the first change, a frame that changed nothing but a WebGL canvas had finished the moment it was submitted, and was handed to Windows before its picture was drawn: where the GPU is the limit, frames went out in pairs and the monitor showed one of each pair. Frames now go out evenly, and a tenth to a fifth more pictures reach the monitor there. A fifth of the frames still does not. A page whose frames take about as long as the monitor's refresh pays for it: one such scene draws a tenth fewer frames and shows as many, and another lost a steady 60 on the 60 Hz monitor in two runs of four. | `Services/Compositor/CompositorState.cpp`, `Libraries/LibGfx/Direct3DContext.cpp`, `Services/Compositor/OpenGLContext.cpp` | `LADYBIRD_WEBGL_FRAME_FINISH=early` brings the old moment back. `LADYBIRD_WEBGL_FRAME_TICKS=drawingfirst` leaves out the wait before a WebGL frame is given to the GPU. |
| Two switches for comparing the two ways the GPU process has of handing frames to Windows: textures that Windows shows as they are (the default where Windows can), and swap chains that frames are copied into. Swap chains put every frame on the monitor where the GPU is the limit, a sixth to a quarter more than the default. | `Services/Compositor/Rust/src/window_server/direct_composition/` | `LADYBIRD_COMPOSITION_TEXTURES=off` has frames copied into swap chains. `LADYBIRD_COMPOSITION_HAND_OFF=finished` has those handed over only once the GPU has finished the frame, as textures are. |
| The log of frames shown (`--stats-log-dir=<folder>`) works on Windows. It stopped the browser at startup. | `Libraries/LibCore/StatsLog.cpp` | |

Frames handed to Windows are not yet pictures on the monitor. The fourth to sixth rows count the first. The second
was first counted for the seventh, with `bench/on-screen.py`.

Tried and not kept, with the reasons in the same file:

| Change | Kept as |
|---|---|
| WebGL buffers shown by Windows as they are, without a copy into a swap chain per frame. No gain where it worked, and the picture froze whenever the GPU was the limit. | `notes/webgl-direct-presentation.patch` |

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
| `bench/` | WebGL benchmark scenes and the tools that record their results; see [bench/README.md](bench/README.md). |
| `notes/webgpu-trial.md` | What a trial of WebGPU through Dawn showed, what it would cost, and a recommendation. |
| `trials/webgpu-dawn/` | The trial itself: builds Dawn with the browser's package manager and draws into the browser's kind of shared texture (`.\Fork\trials\webgpu-dawn\build.ps1`). |
| `tools/sample.ps1` | Shows where a running process spends its CPU time (`.\Fork\tools\sample.ps1 -Name ladybird-render`). Needs no admin rights. Not to be run while a benchmark is being recorded. |
| `tools/test-rust.ps1` | Runs the unit tests of one of the browser's Rust crates (`.\Fork\tools\test-rust.ps1 -Crate libweb_bindings_rust -Filter web_gl::`). The build's own targets for this do not link on Windows; the script says why and what it does about it. |
