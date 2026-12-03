# WebGPU trial, 2 December 2026

Ladybird has no WebGPU: no `navigator.gpu`, and none of the libraries that implement it. This trial was to find out
what real WebGPU would cost this fork on Windows, not to ship it.

**In short:** nothing technical stands in the way. Dawn, Chrome's WebGPU engine, builds inside this fork's own
build in 12 minutes, and draws into the browser's kind of GPU texture with the hand-over the browser already uses
for WebGL. What stands in the way is size: everything between a page's script and Dawn is still to be written, and
that is months of work, not days. **Recommendation: not now.** The reasons are at the end; the decision is yours.

## What upstream has tried

Upstream's tracking issue is 6514, "WebGPU Support" (opened 20 October 2025, still open, last touched 24 November
2026). It records three attempts by one contributor, and no decision by the maintainers:

| Attempt | What it was | What became of it |
|---|---|---|
| Pull request 4958 | An own WGSL shader compiler and an own GPU layer with a Vulkan backend, and a triangle. 7,239 lines in 108 files. | Closed unmerged, 24 July 2025 |
| Pull request 5783 | `navigator.gpu` started up through Dawn, which was taken from the Skia package's Dawn feature. 2,248 lines in 68 files. | Closed unmerged, 20 October 2025 |
| Branch `webgpu-staging` of `ayeteadoe/ladybird`, announced 4 November 2025 | A layer of the browser's own between the page and a backend, with Dawn as the first backend. Clears the canvas and draws a triangle. | macOS only. Not in upstream. |

Two more pull requests (5008, 5009) and one with a null backend and a Dawn backend (6698) were also closed unmerged.

So upstream moved from "write it all ourselves" to "Dawn behind a layer of our own", and has nothing on Windows.

## What was tried here

Steps 2 and 3 of the plan: get Dawn building for Windows inside this build, on Direct3D 12, and have it draw into
the browser's shared texture. Step 4, a minimal `navigator.gpu`, was not started; see the estimate below.

`Fork\trials\webgpu-dawn\build.ps1` builds Dawn and a small program, and runs the program:

```powershell
.\Fork\trials\webgpu-dawn\build.ps1
```

Dawn comes from the package manager that the browser's build already uses (the `dawn` port of its vcpkg checkout,
version 20261111.144539, with only the Direct3D 12 backend), built with the browser's compiler and the browser's
settings for packages, into a folder of its own (`Build\dawn-trial`). The browser's own build is not touched.

The program does what the browser's GPU process would have to do for a WebGPU canvas:

1. It makes a Direct3D 12 texture exactly as the browser makes one for a WebGL canvas (`Gfx::D3DSharedTexture`: a
   texture that other devices can open by a handle), on a device of its own that stands for the browser's.
2. Dawn opens the handle, draws a triangle into the texture with a shader written in WGSL, and hands back a fence:
   a marker on the GPU's timeline that says when its drawing is done.
3. The other device waits for the fence, as the browser's compositor would since change 1, and copies the texture
   out.
4. The pixels are checked.

## What worked

All of it, once the first of the two things below was fixed:

| | |
|---|---|
| Dawn found the GPU | Direct3D 12 on the RTX 3060, the same adapter as the browser's side |
| Starting Dawn (instance, adapter, device) | 163 ms, once per GPU process |
| Opening the browser's texture in Dawn | 0.6 ms |
| Compiling the shader and the pipeline, first time | 33 ms |
| First frame, drawn, handed over and read back | 6.7 ms |
| 300 more frames, each handed over with a fence | 0.16 ms a frame |
| Pixels | The triangle, the right way up, in the right colours, at all four places checked |

The hand-over is the part that could have failed, and it is the part that took upstream's WebGL path on Windows a
`glFinish` per frame before change 1. With Dawn it is the same fence that change 1 uses, and Dawn supplies it itself.

Two things came up on the way, both small, both of the kind that a real integration meets too. The first stopped
the program until it was fixed; the second does not matter to a program that is one process:

- Dawn's Direct3D 12 backend loads Microsoft's shader compiler (`dxcompiler.dll`, `dxil.dll`) by name when it makes
  a device. Nothing in a program refers to those files, so the build does not copy them next to it; without them
  Dawn finds the GPU and then fails to make a device. The trial's `CMakeLists.txt` copies them.
- The package installs the headers of Dawn itself and of the client side of its "wire" (the part that carries
  WebGPU calls from one process to another), but not the classes that run the wire. A browser that keeps pages and
  the GPU in separate processes, as Ladybird does, needs those, so the package would need a small overlay. Whether
  the built library contains them was not checked.

## What it costs

| | |
|---|---|
| Build time | 12 minutes for Dawn, with 8 compile jobs on this PC while it was busy with other work. Once: the result is cached like every other package. |
| Disk, while building | 1.3 GB |
| Added to the browser's files | 31.6 MB in four libraries: `dxcompiler.dll` 21.2 MB, `webgpu_dawn.dll` 7.6 MB, `dxil.dll` 1.9 MB, `abseil_dll.dll` 0.9 MB. The browser's own programs and libraries are 203 MB today, so about 16% more. |
| New dependencies | `dawn`, and `directx-dxc` (Microsoft's shader compiler, downloaded as built files, not compiled) |

## What three.js's WebGPU renderer would still need

Everything between a page's script and Dawn. This is an estimate from reading how WebGL is built in this browser and
what three.js r187's WebGPU renderer calls; none of it was built.

| Piece | What it is | Rough size |
|---|---|---|
| The interface for script | Several dozen interfaces of the WebGPU specification and as many dictionaries: adapters, devices, buffers, textures, samplers, bind groups, pipelines, encoders, passes, queues, errors. Many return promises, and mapped buffers have rules of their own for when their memory can be touched. | 3 to 5 weeks for what three.js uses; far more for all of it |
| Across the process boundary | Pages run in their own process and may not touch the GPU. Dawn's wire carries the calls; it has to be fitted to the browser's channels in both directions, because WebGPU answers script later (a pipeline is ready, a buffer is mapped, an error happened). | 2 to 3 weeks |
| The canvas | `getContext('webgpu')`, a new texture per frame handed to the compositor with a fence (what the trial shows), resizing, transparency. | 1 to 2 weeks |
| Images, canvases and video as textures | `copyExternalImageToTexture`, and video frames. Change 3 showed how much there is to get wrong here. | 1 to 2 weeks, more for video |
| Losing the GPU | A device can be lost at any time, and script is told. The GPU process can also end. | 1 week |
| Testing | The specification's own test suite is very large; a first target would be a handful of three.js examples and pixel checks like the ones for WebGL here. | Ongoing |

Together: **two to three months of full-time work before the simpler three.js WebGPU examples run**, and that is
before security review of a shader compiler that takes its input from web pages, which Chrome treats as a project of
its own. I would not trust an estimate of mine here to better than a factor of two.

Two things reduce what it would buy:

- three.js's WebGPU renderer uses WebGL 2 by itself in a browser without WebGPU. Pages built on it do not need
  WebGPU to run. Whether that fallback runs in this build was **not** tested; it needs one more file of three.js
  r187 (`three.webgpu.js`) in `Fork\bench\vendor` and a scene, an hour's work.
- In the benchmark so far, this browser's WebGL was never limited by the GPU interface itself. It was limited by
  the page recording its calls, by the hop to the GPU process, by handing frames to Windows. WebGPU makes fewer
  calls per frame, but takes the same hops.

## Recommendation: not now

- **It is feasible.** The two things that had to be shown on Windows are shown: Dawn builds inside this build
  without special treatment, and it can share textures and fences with the browser's compositor at a cost that does
  not matter (0.16 ms a frame).
- **It is large**, and upstream is part-way through its own third design for it. A fork that builds a different one
  would have to carry it alone against a code base that changes every week, or throw it away when upstream's lands.
- **It is not where the frames are.** The aim here is frame rate on GPU-heavy pages. The next gains on the WebGL
  path are far cheaper and reach every page that exists today: the GPU process still hands frames to Windows on the
  thread that does everything else, frames are still timed by a software clock and not by the screen, and changes 1
  to 4 are still to be measured again by frames shown.

A sensible point to look again: when upstream's layer is merged. The Windows half of it, a Direct3D 12 backend
through Dawn with the hand-over shown here, would then be a small, separate piece that this fork could add.

If you need pages that work **only** with WebGPU (no WebGL fallback, or compute shaders), say so: that changes the
answer, and the first step would be the `navigator.gpu` skeleton behind `--expose-experimental-interfaces`.

## Files

| File | Purpose |
|---|---|
| `Fork\trials\webgpu-dawn\build.ps1` | Builds Dawn and the program, runs it, prints the numbers above |
| `Fork\trials\webgpu-dawn\shared-texture-triangle.cpp` | The program |
| `Fork\trials\webgpu-dawn\vcpkg.json`, `CMakeLists.txt` | Which Dawn, and how the program is built |
