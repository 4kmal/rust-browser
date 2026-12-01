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
