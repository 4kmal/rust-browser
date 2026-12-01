# Results

One `<label>.jsonl` per set of runs, as posted by the scenes, and `conditions/<label>.jsonl` with what each run was
measured under. Print any of them with `python Fork\bench\summarize.py <label> <label> ...`.

All of these were measured on one PC: Ryzen 9 5950X, RTX 3060, Windows 11, canvas 1920 x 1080. The PC was busy with
other work throughout (91 to 100% CPU), so differences of a few percent between labels mean nothing.

## Baseline, 1 December 2026

Upstream `6f8a31e5187` with no change to the browser's code (fork commit `3a9fb8ba1fa`), three runs each.
`chrome-180hz` is Chrome 157 on the same monitor, as a reference for what this PC can do.

| scene | Ladybird, 180 Hz | Chrome, 180 Hz | Ladybird, 60 Hz |
|---|---:|---:|---:|
| pacing | 176 fps | 125 fps | 60 fps |
| drawcalls | 65 fps | 130 fps | 58 fps |
| instanced | 44 fps | 52 fps | 33 fps |
| fillrate | 45 fps | 50 fps | 32 fps |
| postfx | 72 fps | 134 fps | 59 fps |
| uploads | 45 fps | 44 fps | 42 fps |

What this says:

- **`instanced` and `fillrate` are limited by the GPU**, and Ladybird gets about 87% of what Chrome gets out of it.
  On the 60 Hz monitor they fall to half the refresh rate (33 fps), because a frame that misses a tick waits for the
  next one.
- **`drawcalls` and `postfx` are limited by the browser**, and Chrome is about twice as fast. In `drawcalls` the
  page's own script takes 13.6 ms per frame in Ladybird and 3.6 ms in Chrome, for the same 1000 draw calls.
- **`uploads` is level** with Chrome, although the page's script takes far longer per frame in Ladybird (17 ms
  against 1.5 ms): Chrome spends the time elsewhere.
- **`pacing`** shows Ladybird holding the refresh rate on a busy PC better than Chrome does. Chrome's number is low
  partly because this scene runs first, while a Chrome with a new profile is still starting up.

## Change 1: a fence instead of `glFinish`, 1 December 2026

One build, two ways of keeping WebGL frames whole: the old one (`LADYBIRD_WEBGL_SYNC=finish`, labels `ab-finish-*`)
and the fence (labels `ab-fence-*`). Three rounds per monitor, each round one run of the old way and then one of the
fence, so that changes in how busy the PC was hit both alike.

The PC was busier during these runs than during the baseline (the old way's `pacing` is 99 fps here against 176 fps
there), so compare the two columns of one monitor with each other, not with the baseline table.

| scene | 180 Hz, `glFinish` | 180 Hz, fence | | 60 Hz, `glFinish` | 60 Hz, fence | |
|---|---:|---:|---:|---:|---:|---:|
| pacing | 99 fps | 117 fps | +18% | 55 fps | 55 fps | 0% |
| drawcalls | 45 fps | 51 fps | +13% | 42 fps | 49 fps | +19% |
| instanced | 45 fps | 62 fps | +38% | 33 fps | 54 fps | +64% |
| fillrate | 42 fps | 54 fps | +29% | 31 fps | 51 fps | +66% |
| postfx | 74 fps | 110 fps | +49% | 44 fps | 54 fps | +22% |
| uploads | 27 fps | 31 fps | +16% | 23 fps | 30 fps | +31% |

The slowest 1% of frames, which is what stutter feels like, got better or stayed level in every scene (for example
`instanced` at 180 Hz: 17 fps to 34 fps).

What this says:

- **The scenes that the GPU limits gain the most.** With `glFinish` the GPU process stood still for about 30 ms of
  every frame in `instanced` and `fillrate` (measured with `LADYBIRD_WEBGL_SYNC_LOG=1`), and nothing else could be
  prepared meanwhile. With the fence it waits about 20 ms, and only so that frames do not pile up faster than the GPU
  draws them.
- **On the 60 Hz monitor those scenes no longer fall to half the refresh rate.** They went from 33 fps and 31 fps to
  54 fps and 51 fps: most frames now make the next tick.
- **`drawcalls` barely moves**, as expected: it is limited by the page's script (14 ms per frame), which this change
  does not touch.

Checked besides the numbers:

- `check-sync.ps1` found no unfinished or mixed frame in 190 pictures of the window with the fence, and did find one
  within 40 pictures when the two GPU devices were left unordered (`LADYBIRD_WEBGL_SYNC=none`), so the check can fail.
- The six scenes and a three.js example from threejs.org (`webgl_animation_keyframes`) look as they did before.

Not checked: Ladybird's own LibWeb tests were not run. They paint on the CPU, where this change keeps `glFinish`, so
they would not exercise the fence.

Checked again later the same day, under a load the first check did not have: the scene at 512 steps, which holds the
GPU at about 30 frames a second, with the pictures copied from a 60 Hz monitor's output
(`check-sync.ps1 -Steps 512 -From screen`). 400 pictures in 12 runs each showed a whole frame, and within a run
nearly every picture showed a different one. With `glFinish`, 60 of 60 did too.

How much that proves is limited. With nothing ordering the two devices the check failed earlier in the day (1 of 40
pictures at 32 steps, 9 of 60 at 512), but when repeated after these runs it passed 420 pictures in a row (300 at
512 steps, 120 at 32): on a busy GPU the driver holds `glFlush` back for about 28 ms a frame by itself, which is usually long enough for the frame to
be finished. So the fault that the fence prevents is intermittent on this PC, and a clean check is evidence that the
fence works, not proof. What makes it sound is that Direct3D 12 guarantees a queue runs nothing past a `Wait` before
the fence is reached.

## Change 2, tried and not kept: showing WebGL buffers without a copy, 1 December 2026

Every WebGL frame is copied into a swap chain, which is then presented. A profile of the GPU process during
`drawcalls` showed its main thread inside that `Present` call for about a third of the time, 7 ms a frame. The change
handed the buffers that ANGLE draws into to Windows as they are (DirectComposition composition textures), which is
how the browser already shows the tiles of a page. It is kept as
[notes/webgl-direct-presentation.patch](../../notes/webgl-direct-presentation.patch) and is not in the browser.

**It gained nothing where it worked.** Two rounds on the 60 Hz monitor, one run with the copy and one without per
round (labels `ab-present-copy-60hz` and `ab-present-direct-60hz`):

| scene | with the copy | without | |
|---|---:|---:|---|
| pacing | 60 fps, 60 fps | 60 fps, 60 fps | level |
| drawcalls | 59.9 fps, 59.6 fps | 58.4 fps, 58.7 fps | both at the monitor's rate; slowest 1% of frames 52 and 39 fps against 26 and 25 fps |
| uploads | 48.9 fps, 47.5 fps | 48.5 fps, 48.2 fps | level |

The time in `Present` is not what holds these scenes back: `drawcalls` and `uploads` are limited by the page's
script, in another process.

**It broke where the GPU is the limit.** As soon as the GPU needed longer for a frame than one refresh of the monitor
(192 steps and more in `synccheck`), `IDCompositionDevice::Commit` began to fail within its first 60 calls with
`0x88810001`, "the presentation manager has been lost", and failed every time from then on. The page went on drawing
at full rate, and the picture on screen stood still: 1 or 2 different frames in 40 to 60 pictures. At 32 and 96 steps
no call failed.

What it was not:

- Not the number of buffers: the same with 3, 4, 6 and 8.
- Not the way frames are kept whole: the same with the fence, with `glFinish`, and with neither.
- Not a lost GPU device: the Direct3D 11 device that the composition textures are made on reported nothing.
- Not composition textures under load as such: the page's own tiles, changed every frame next to the canvas
  (`dom=1`) under the same load, were never refused.

Why Windows refuses these textures and not the tiles was not found. One difference left untried: Chromium makes a
composition texture from the texture of the device that draws into it, and here it was made from the same texture
opened on a third device.

The check had a hole, which this found: it counted 300 pictures of the frozen screen as 300 whole frames. It now also
fails when the pictures hardly differ from one another.
