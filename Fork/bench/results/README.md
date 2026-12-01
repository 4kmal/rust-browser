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
