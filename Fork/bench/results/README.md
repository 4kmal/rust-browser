# Results

One `<label>.jsonl` per set of runs, as posted by the scenes, and `conditions/<label>.jsonl` with what each run was
measured under. Print any of them with `python Fork\bench\summarize.py <label> <label> ...`.

All of these were measured on one PC: Ryzen 9 5950X, RTX 3060, Windows 11, canvas 1920 x 1080. The PC was busy with
other work throughout (91 to 100% CPU), so differences of a few percent between labels mean nothing.

**Two things found on 2 December apply to everything before "Change 5":** the frame rates are those of the page's
animation frames, which can be far more than the window shows; and from some time on the evening of 1 December
Windows' own window manager was slow, which caps every frame rate on the PC. Both are explained in
[Change 5](#change-5-the-page-keeps-to-the-gpu-processs-pace-2-december-2026). Changes 1, 3 and 4 were measured again
by frames shown on 3 December, on a fast desktop: each of their sections ends with that. For change 1 it turned the
result round in two scenes, which [Change 7](#change-7-waiting-for-the-frame-in-flight-3-december-2026) then put
right.

**A third thing, found on 4 December, applies to changes 5 to 7:** "frames shown" counts the frames that the browser
hands to Windows, and Windows does not put every one of them on the monitor. Counted on the monitor, change 7 showed
about 45 pictures a second in the two scenes that the GPU limits, not the 78 and 69 its section gives.
[Change 8](#change-8-a-frame-waits-for-the-webgl-drawing-it-shows-4-december-2026) has the count, the reason, and
what was done.

**A fourth thing, found later on 4 December, applies to change 8:** its section gets the reason wrong. A WebGL canvas
is not a texture that Windows reads as it is, and no frame reached Windows before its picture was drawn. Its numbers
stand. The section has a correction at its top, and
[Change 9](#change-9-a-frame-that-waits-only-for-webgl-drawing-is-handed-over-at-once-4-december-2026) has how a
canvas does reach Windows.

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

### Measured again by frames shown, 3 December 2026

The table above is the page's frame rate. Measured again by frames shown, on the 200 Hz monitor, with changes 3 to 6
in the build and the window manager at 200 passes a second: three rounds, each one run of the whole suite with
`glFinish` and one with the fence (labels `recheck-glfinish-suite-200hz` and `recheck-now-suite-200hz`). The PC was
at 41 to 80% CPU, and no other window was in front in any run.

| scene | shown, `glFinish` | shown, fence | page's fps, `glFinish` | page's fps, fence |
|---|---:|---:|---:|---:|
| pacing | 199.9 | 199.9 | 200.0 | 200.0 |
| drawcalls | 164.5 | 161.5 | 166.0 | 162.9 |
| batched | 197.6 | 197.3 | 197.9 | 197.6 |
| instanced | **64.0** | 30.1 | 63.9 | 82.2 |
| fillrate | **63.7** | 27.4 | 63.7 | 72.3 |
| postfx | 64.0 | **199.8** | 63.9 | 200.0 |
| uploads | 106.0 | **116.8** | 106.4 | 117.4 |

- **`postfx` is shown three times as often with the fence**, 200 times a second against 64, and `uploads` 10% more
  often.
- **`glFinish` holds each scene that it has to wait in to 64 frames a second**, `postfx` included, which the GPU can
  draw 200 times a second. 64 a second is one frame every 15.6 ms, the interval of Windows' default timer tick.
  Where inside `glFinish` such a wait sits was not traced.
- **In the two scenes that the GPU limits, the fence let the page draw more and showed less of it.** The page drew
  82 and 72 frames a second where it drew 64, which is the kind of gain the first table measured, and 30 and 27 of
  them reached the screen where 64 did. By frames shown the fence was behind in these two scenes.
  [Change 7](#change-7-waiting-for-the-frame-in-flight-3-december-2026) is the fix, and has the numbers with it.
- **The three other scenes are level**, within 2%.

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

## Change 3: copying pixels for a texture instead of drawing them, 1 December 2026

A page that uses a canvas or an image as a texture hands over pixels in one layout, and WebGL wants them in another:
red first instead of blue, upside down or not, multiplied by their alpha or not. The GPU process did that conversion
by drawing the picture with Skia, on the CPU, on its main thread. A profile of `uploads`, which uploads a
1024 x 1024 canvas every frame, showed that thread busy all of the time, a third of it in this drawing.

For most pictures the conversion is no arithmetic at all, only the same bytes in another order. Rows of that kind are
now copied, and the rows that do need arithmetic are drawn as before. Timed alone on this busy PC, converting one
megapixel of an opaque canvas with three.js's default settings takes about 1.5 ms instead of 9 to 11 ms.

One build, two ways (`LADYBIRD_WEBGL_UPLOAD_CONVERSION=draw` is the old one), four rounds per monitor, each round one
run of each (labels `ab-upload-draw-*` and `ab-upload-copy-*`):

| `uploads` | drawing | copying | |
|---|---:|---:|---:|
| 60 Hz, median of the rounds | 43.0 fps | 53.3 fps | +24% |
| 60 Hz, each round | 45.6, 38.7, 40.4, 47.3 | 52.4, 49.9, 57.8, 54.2 | |
| 200 Hz, median of the rounds | 44.4 fps | 52.4 fps | +18% |
| 200 Hz, each round | 42.0, 45.0, 43.8, 49.1 | 56.2, 49.0, 45.2, 55.7 | |

Copying was ahead in all eight rounds. The slowest 1% of frames stayed where it was within the noise (60 Hz: 20 fps
and 23 fps, 200 Hz: 26 fps and 30 fps). The PC was at 80% to 100% CPU throughout, and someone was working on another
monitor: in 8 of the 16 runs another window had the keyboard at some point. The browser's window stayed uncovered and
the page was never hidden.

What is copied:

- Only where the texture takes the picture at its own size, the picture has no color profile, and the texture's format
  is one of the 8 bit ones that are made from RGBA: `RGBA`, `RGB`, `LUMINANCE`, `LUMINANCE_ALPHA` and
  `RGBA` with `UNSIGNED_SHORT_5_5_5_1`.
- Every row of a picture without alpha, and of one whose pixels are multiplied by their alpha and stay so.
- Of other pictures, the rows in which every pixel is opaque or fully transparent. So an opaque canvas is copied
  whole, and a sprite with soft edges is copied above and below the sprite and drawn across it.

A picture with other alphas in every row gains nothing. If they sit at the right end of every row and nowhere else,
the conversion takes about a tenth longer than before, because each row is copied up to there and then drawn after
all (9.3 ms and 11.5 ms against 9.6 ms and 9.7 ms). With them 100 pixels into each row it was level within the noise.

Checked besides the numbers:

- A new test in `Tests/Compositor/TestBitmapExport.cpp` converts pictures both ways and compares the bytes: every
  bitmap format, either kind of alpha in and out, flipped or not, six sizes, rows of every kind in every order,
  the five formats above. 15,360 conversions, none different. The rest of `TestCompositor` passes.
- `check-uploads.ps1` (see [the benchmark's README](../README.md)) did the same with what a page really hands over:
  224 textures from canvases, a PNG, a JPEG, image data and an image bitmap were the same both ways, in two runs of
  each. With the copy made wrong on purpose it failed, for 84 of the 224.
- Upstream's own WebGL tests (`test-web` on `Text/input/WebGL/*`, `Text/input/canvas/webgl*`, `Crash/HTML/webgl*`
  and two more that upload images): 40 of 40 pass, as they do with drawing.

One case comes out differently, and should not occur: a bitmap in a format without alpha that does not hold 255
where the alpha would be. Skia is told that such a bitmap is opaque and still read that byte as an alpha; the copy
writes an opaque pixel. Canvases without alpha and JPEGs do hold 255 there (they are among the 224 textures).

What holds `uploads` back now, from a profile of the same scene after the change: the GPU process's main thread is
busy two thirds of the time instead of all of it. 30% goes to reading the canvas back from the GPU, 18% to the
conversion, most of which is now the first touch of memory that is mapped or allocated anew for every upload, and the
page's own process waits for the readback for over a third of its time. The pixels still travel from the GPU to the
page's process and back to the GPU. Upstream has a path that keeps a video frame on the GPU for this, on other
systems; on Windows it is switched off, with a note that the two GPU devices must be ordered first.

### Measured again by frames shown, 3 December 2026

`uploads` on the 200 Hz monitor with changes 4 to 6 in the build, the window manager at 200 passes a second, three
rounds of each way in turn (labels `recheck-draw-uploads-200hz` and, for copying, the scene's runs in
`recheck-now-suite-200hz`). The PC was at 37 to 76% CPU.

| `uploads`, 200 Hz | drawing | copying | |
|---|---:|---:|---:|
| frames shown a second | 92.2 | 116.8 | +27% |
| the page's fps | 92.8 | 117.4 | |
| the page's script, per frame | 9.9 ms | 7.6 ms | |

This scene shows what it draws either way, so the page's frame rate was the right measure for it, and the gain
holds: +27% here, +18% then. The two ways did not run quite alike: copying ran as one of the suite's seven scenes,
and drawing ran as the only scene. The 60 Hz monitor was not measured again.

## Change 4: the `WEBGL_multi_draw` extension, 1 December 2026

A page that draws many objects with one material can keep them in one batch (in three.js, a `BatchedMesh`). Where
the browser offers the WebGL extension `WEBGL_multi_draw`, three.js draws the whole batch with one call that carries
a list of the draws. Where it does not, three.js sets a uniform and issues a draw call for every object, every frame.
Ladybird did not offer it, so a batch of 20,000 objects cost the page 40,000 calls a frame, each of them a record
that crosses to the GPU process.

The extension is now offered, in WebGL 1 and WebGL 2. Each of its four functions records one command, which carries
its lists, and the GPU process hands them to ANGLE's own multi-draw.

The new scene `batched` is one `BatchedMesh` of boxes, spheres and other shapes that turn. One build, the extension
hidden (`LADYBIRD_WEBGL_HIDDEN_EXTENSIONS=WEBGL_multi_draw`, labels `ab-batched-without-*`) and offered (labels
`ab-batched-with-*`), four rounds per row, each round one run of each, 12 seconds a run:

| `batched` | hidden | offered | |
|---|---:|---:|---:|
| 20,000 objects, 200 Hz, median of the rounds | 62.2 fps | 114.0 fps | +83% |
| each round | 63.8, 59.0, 68.2, 60.5 | 115.4, 112.7, 115.2, 110.8 | |
| the page's script, per frame | 10.1 ms | 0.4 ms | |
| 60,000 objects, 200 Hz, median of the rounds | 29.2 fps | 55.5 fps | +90% |
| each round | 32.3, 30.4, 28.0, 20.3 | 56.9, 54.1, 57.8, 42.0 | |
| the page's script, per frame | 27.0 ms | 0.5 ms | |
| 60,000 objects, 60 Hz, median of the rounds | 21.6 fps | 34.5 fps | +60% |
| each round | 16.9, 23.9, 21.2, 21.9 | 33.9, 31.0, 35.1, 43.1 | |
| the page's script, per frame | 29.6 ms | 0.8 ms | |

The extension was ahead in all twelve rounds. The PC was at 62% to 100% CPU throughout, and in 3 of the 24 runs
another window had the keyboard at some point.

**The worst frames got worse in one row.** The slowest 1% of frames went from 21 fps to 30 fps at 20,000 objects,
and from 9 fps to 12 fps at 60,000 objects on the 60 Hz monitor. At 60,000 objects on the 200 Hz monitor it went
from 9 fps to 5 fps: the longest frame of each run was 115 to 146 ms with the extension hidden, and 310, 574, 385
and 1015 ms with it offered. Frames also arrive less evenly at 20,000 objects on that monitor: half of them within
5 ms of the one before, and one in twenty after 22 ms or more.

Why has not been traced. What is known: with the extension the page needs under a millisecond for a frame, and the
GPU process needs 9 to 18 ms to draw it, so for the first time in these scenes the page is far the faster side. One
candidate, from reading the code and not from a measurement: nothing holds the page to the GPU process's pace until
the memory the two share for commands is full, and the page then waits for everything in it to be drawn. That is the
next change to look at.

Chrome 157 as a reference, in the same rounds: 26.7 fps at 60,000 objects on the 60 Hz monitor (23.3, 23.1, 30.7,
30.1). It is not like for like, because Chrome's frames ticked at 179 Hz in those runs, not at 60 Hz. On the 200 Hz
monitor Chrome's runs are of no use: one of the four had its page hidden, and the others gave 26.7 to 60.2 fps at
20,000 objects.

Checked besides the numbers:

- A new test, `Tests/LibWeb/Text/input/WebGL/multi-draw.html`, draws four squares that take their colour from
  `gl_DrawID` with each of the four functions, in both kinds of context, and reads the pixels back: 10 ways of
  drawing, 12 lists that do not fit, 4 errors that only GL can find, and a draw after the errors. With it, upstream's
  WebGL tests pass, 41 of 41.
- The same page in Chrome prints the same in 68 of its 72 lines. The other four are two cases, once per kind of
  context. An offset of 2<sup>40</sup> into a list: Chrome takes offsets as 32 bit numbers, so it becomes 0 and Chrome
  draws; the specification says 64 bit, and Ladybird reports `INVALID_OPERATION`. A negative offset into the element
  array buffer: Ladybird reports `INVALID_VALUE`, as its `drawElements` does, and Chrome `INVALID_OPERATION`.
- The scene's picture is the same either way. `batched` reports a hash of the pixels of the frame at 3 seconds:
  it is the same with the extension hidden and offered, at 3,000 and at 20,000 objects, and at 3,000 the same as
  Chrome's.
- `capabilities.py` (see [the benchmark's README](../README.md)): Ladybird now offers 14 extensions in WebGL 1 and 10
  in WebGL 2, one more each. Chrome offers 35 and 32 on this PC (`capabilities-*`).

Not run at the time: four unit tests in Rust that came with the change (how the GPU process splits the lists, what
the page records, where a list ends). Upstream's test programs for single Rust crates do not link on Windows (55
symbols missing, none of them from this change). `Fork\tools\test-rust.ps1` gets round that, and on 2 December they
ran and passed with the rest: 98 tests of the page's side of WebGL, 22 of the GPU process's.

One run failed: the first try of `batched` at 20,000 objects reported nothing, while a compile was running on the
PC. The 39 runs after it all reported, 7 tries and the 32 above.

### Measured again by frames shown, 3 December 2026

`batched` on the 200 Hz monitor with changes 5 and 6 in the build, the window manager at 197 to 200 passes a second,
three rounds of each way in turn (labels `recheck-nomultidraw-batched-200hz`,
`recheck-nomultidraw-batched-60000-200hz`, `recheck-now-batched-60000-200hz` and, for 20,000 objects with the
extension offered, the scene's runs in `recheck-now-suite-200hz`). The PC was at 33 to 88% CPU.

| `batched`, 200 Hz | hidden | offered | |
|---|---:|---:|---:|
| 20,000 objects: frames shown a second | 133.5 | 197.3 | +48% |
| the page's fps | 135.3 | 197.6 | |
| the page's slowest 1% | 71.5 fps | 98.2 fps | |
| the page's script, per frame | 6.5 ms | 0.1 ms | |
| 60,000 objects: frames shown a second | 49.3 | 83.7 | +70% |
| the page's fps | 49.3 | 83.8 | |
| the page's slowest 1% | 25.0 fps | 46.5 fps | |
| the page's script, per frame | 18.5 ms | 0.3 ms | |

- **The gain holds by frames shown**: +70% at 60,000 objects. At 20,000 the scene reaches the monitor's 200 frames a
  second with the extension, so the +48% there is what the monitor leaves room for, not all that the extension is
  worth.
- **The worst frames are no longer worse with the extension.** At 60,000 objects the slowest 1% of frames ran at
  5 fps with it and 9 fps without. Now they run at 46 fps and 25 fps. That is change 5.
- **Both columns are far above the first table's** (49 fps hidden, where 29 were): the PC had much less other work on
  this day, and changes 5 and 6 are in the build. Numbers compare within a table.

## Change 5: the page keeps to the GPU process's pace, 2 December 2026

**The first table of this section was measured on a desktop that was itself slow. "The desktop was slow" says what
that means, and "Measured again on the fast desktop" has the numbers to use.**

### What the worst frames of change 4 were

With `series=1` the scene reports the time of every frame. In `batched` at 60,000 objects on the 200 Hz monitor the
long frames come at even distances, every 63 to 69 frames, about once a second (`stalls.py`, label
`ab-shown-before-*`). That is one cause that repeats: the page writes the records of its WebGL calls into 32 MiB of
memory that it shares with the GPU process, from the start to the end. When the end is reached, the page stands still
until the GPU process has executed everything in it, and begins at the start again. In those runs the page was 20
frames ahead of the GPU process at its furthest, waited 34 times, and for 353 ms at the longest.

### Part one: the shared memory as a ring

The page now reuses the memory behind the frames that the GPU process has executed, so it never has to wait for all
of it. That removes the waits (0 in every later row) and the stalls with them: the slowest 1% of the page's frames
went from 5.7 fps to 38.6 fps.

It also made the picture worse, which the page's own numbers do not show.

### A page's frame rate is not the screen's

Three rates had been taken for one:

- the page's animation frames, which is what a scene reports;
- the WebGL frames that the GPU process executes (`LADYBIRD_WEBGL_SYNC_LOG=1`, `drawn.py`);
- the frames that the GPU process hands to Windows to show in the window.

Upstream has a log for the third (`--stats-log-dir`, one line per frame handed over). It stopped the browser on
Windows at startup, because it opened its file in a mode that upstream's Windows file code does not have; that is
fixed in a commit of its own. `run-suite.ps1` now turns the log on, `collect.py` counts the frames handed over while
a scene was measured, and `summarize.py` prints them as "shown fps".

By that measure the ring alone halves what reaches the window: a page that never pauses keeps the GPU process
executing WebGL commands, and showing a frame waits its turn behind them.

### Part two: no new frame while two are waiting

A page is no longer asked for an animation frame while two of its WebGL frames have been handed over and not yet
executed. The page's process can tell without asking: the GPU process writes the number of the last flush it executed
into the shared memory. Where the answer is "two waiting", the page's process puts off the frame and looks again a
millisecond later, for at most a second.

`batched`, 60,000 objects, 200 Hz monitor, one build, three rounds of one run each in turn, 12 seconds a run:

| | frames shown a second | 99% of shown frames within | page's fps | page's slowest 1% | executed a second | furthest ahead |
|---|---:|---:|---:|---:|---:|---:|
| before: memory from the start, no limit (`ab-shown-before-*`) | 5.5 | 557 ms | 57.5 | 5.7 fps | 58.5 | 20 frames |
| ring, no limit (`ab-shown-ring-*`) | 2.8 | 652 ms | 64.2 | 38.6 fps | 65.6 | 25 frames |
| ring, at most 1 waiting (`ab-shown-ahead1-*`) | 17.5 | 138 ms | 30.8 | 8.0 fps | 30.4 | 2 frames |
| **ring, at most 2 waiting: the new default** (`ab-shown-ahead2-*`) | **16.7** | **124 ms** | 50.0 | 12.3 fps | 48.7 | 2 frames |
| ring, at most 3 waiting (`ab-shown-ahead3-*`) | 9.6 | 175 ms | 46.4 | 10.3 fps | 46.2 | 3 frames |

Three times as many frames are handed to Windows as before, and a frame that the page draws is on its way to the
screen after two frames at most instead of twenty. The page's own frame rate reads lower (50 against 57), and that is
the point of the change: the frames it no longer draws were never shown.

One waiting frame shows as many frames as two, but lets the page draw far fewer; three lets the GPU process fall
behind again. Two is the default. `LADYBIRD_WEBGL_FRAMES_AHEAD` takes another number, or `unbounded`;
`LADYBIRD_WEBGL_COMMAND_REGION=linear` uses the memory from its start as before.

### The desktop was slow

All of the above was measured before this was found: on that night Windows' own window manager (`dwm.exe`), through
which every window of every program reaches the screen, was composing the desktop about 17 times a second, on a
monitor that it aims to serve 200 times a second.

- `window-manager.py` (new) times its passes: 13 to 20 a second, with or without a test browser running.
- Chrome 157 ran the one-cube scene `pacing` at 27 fps (`slow-desktop-chrome-pacing-200hz`). In the baseline, the day
  before, it ran at 125 fps.
- This build ran `pacing` at 176 fps in the baseline, and at 77 fps that night, of which it handed 41 a second to
  Windows (`slow-desktop-ladybird-pacing-200hz`); on the 60 Hz monitor 39 and 36 (`slow-desktop-ladybird-pacing-60hz`).
- One thread of `dwm.exe` was busy all the time, and for four fifths of it inside one system call into the graphics
  kernel (`NtDCompositionBeginFrame`), by Windows' own sampling trace.

It was outside this build: nothing of this build was running when it was first measured. What it was is in "The
desktop made fast again" below.

What it means for the numbers:

- **The screen showed fewer frames than any row says.** "Shown fps" counts frames handed to Windows. The window
  manager puts on screen at most one of them per pass, so about 17 a second that night, whatever the row.
- **The GPU process waits for the window manager.** Handing a frame to Windows (`Present`) is done on the GPU
  process's main thread, which also executes the WebGL commands of every page. In `pacing` that thread spent 81% of
  its time waiting inside `Present`: of 200 calls about half came back within a millisecond and the others took 20 to
  80 ms, on the 200 Hz and on the 60 Hz monitor alike, with either way of ordering the two GPU devices, and whether
  or not Windows was asked not to wait. In the table's default row it was 26 to 29% of that thread's time. So a slow
  desktop does not just hide frames from this browser, it holds its GPU process up. Not changed here.
- **The size of the gain had to be measured again on a fast desktop**, which was done the same night: see below.
- **Every result from the evening of 1 December on may be affected**, changes 3 and 4 included, and all results
  before this section are the page's frame rate and not frames shown. They are to be measured again, by frames
  shown, once the desktop is fast. `run-suite.ps1` now records the window manager's pace with every run and says so
  when it is slow. (Measured again on 3 December: the sections of changes 1, 3 and 4 each end with it.)

### The desktop made fast again

A copy of the released Ladybird (2026.48.2, a separate installation, not this build) had been open on the PC since
19:40 the evening before, showing a page with WebGL. When it was closed, the window manager went from 13 to 20 passes
a second to 112 to 152 within seconds, and to 187 once a compile had finished as well.

| one cube (`pacing`), 200 Hz monitor | that copy open | that copy closed |
|---|---:|---:|
| the window manager's passes a second | 13 to 20 | 100 to 150 |
| this build: the page's fps, and frames handed to Windows | 77 and 41 | 200 and 199 |
| Chrome 157: the page's fps | 27 | 125 |

What a browser that animates costs the window manager can be measured from outside: the processor time of `dwm.exe`
divided by its passes. With nothing animating a pass cost it about 10 ms that night (6 ms once the compile was
done), which is why it did not reach 200 a second then. A day later, with much less open on the PC, it made 200. While this build ran `pacing` at 200 fps a pass cost
16 ms (62 to 70 passes a second); while Chrome ran it at 125 fps, 15 ms (68 to 70); and 10 ms again as soon as
either was closed. On the 60 Hz monitor this build cost it 13 ms (74 to 81 passes a second). So in a run of a
minute this build costs the window manager what Chrome does, and the more the more often it hands over a frame.

What the released copy did to cost it 60 ms a pass is not known: whether that grows with the hours a page is open,
comes from that page, or is fixed upstream since. None of those has been tried with this build.

### Measured again on the fast desktop

The same five ways, the same scene, three rounds of one run each in turn, with the window manager at 122 to 194
passes a second (labels `ab-fast-*`):

| | frames shown a second | 99% of shown frames within | page's fps | page's slowest 1% | executed a second | furthest ahead |
|---|---:|---:|---:|---:|---:|---:|
| before: memory from the start, no limit | 14.4 | 269 ms | 60.9 | 9.1 fps | 63.2 | 17 frames |
| ring, no limit | 7.9 | 470 ms | 64.1 | 38.3 fps | 64.2 | 37 frames |
| ring, at most 1 waiting | **36.5** | **61 ms** | 61.1 | 27.9 fps | 60.9 | 2 frames |
| ring, at most 2 waiting: the default | 22.0 | 80 ms | 62.5 | 32.1 fps | 63.0 | 2 frames |
| ring, at most 3 waiting | 14.2 | 126 ms | 67.1 | 30.6 fps | 66.4 | 3 frames |

What changes with a fast desktop, and what does not:

- **The change costs the page nothing now.** The page draws 61 to 62 frames a second with the limit and 61
  without. On the slow desktop it was 50 against 57: that loss was the GPU process waiting for the window manager.
- **The stalls are gone either way.** Before, the page still waited 36 times for the shared memory, 295 ms at the
  longest, and its slowest 1% of frames ran at 9 fps; with the default they run at 32 fps.
- **More frames are shown with the limit, and most with a limit of one**: 36.5 a second against 14.4 before, and
  22.0 with the default of two.
- **Most executed frames are still not shown.** The GPU process executes 61 to 66 frames a second in every row and
  shows 8 to 36 of them. The pattern across the rows says why: the fewer frames wait to be executed, the more are
  shown. In the code, a canvas that has a new frame is not shown at once. It is put down for the GPU process's next
  frame tick, which is a timer, and handing the result to Windows takes one more turn of that process's event loop.
  Neither gets its turn while messages from the page are waiting, and each waiting WebGL frame is such a message: the
  GPU process executes them one after another and shows what is there at the end. A limit of one leaves a gap after
  every frame; a limit of two rarely does. That is a fault in the order of the GPU process's work, not something a
  page should have to make room for, and it is the next change to make: with it fixed, a limit of two lets the page
  and the GPU process work at the same time, which a limit of one does not. Until then the default stays at two,
  and `LADYBIRD_WEBGL_FRAMES_AHEAD=1` shows more.
  [Change 6](#change-6-the-gpu-process-shows-each-webgl-frame-it-executes-3-december-2026) is that change, and
  what holds frames back turned out to have one more step than is described here.

### Tried on the way, and dropped

Each of these looked right by the page's frame rate or by frames executed, the measures at hand before frames shown:
waiting inside the call that hands a frame over until the GPU process had caught up; refusing the next animation
frame outright instead of putting it off; limits of 4, 6, 8 and 12 frames, which executed 55.9, 60.8, 60.8 and 64.3
frames a second (labels `ab-quiet-*`). Their results are kept under `ab-region-*`, `ab-pacing-*`, `ab-ahead-*`,
`ab-hold-*` and `ab-quiet-*`.

One thing had to be right for the limit to hold at all: where a page's style and layout are computed while its frame
is under way, the page asks for its next frame before it hands over the current one. The count of waiting frames is
therefore looked at again when that frame is done.

## Change 6: the GPU process shows each WebGL frame it executes, 3 December 2026

Change 5 ended with most executed frames not being shown. This change is the fix: on the scene measured there, the
GPU process now hands Windows every frame it executes.

### What held frames back

A frame of a page reaches Windows in steps, and in the GPU process each step waits for its own turn of the event
loop:

1. A frame tick, which is a timer on the display's refresh times, paints the page with the newest picture of its
   canvas and gives the work to the GPU.
2. A timer that runs every millisecond asks the GPU whether that work has finished.
3. On the turn after, the browser's own compositing code is told, and hands the frame to Windows. (Where Windows
   cannot show the browser's textures as they are, the frame is handed over sooner, on the turn after step 1.)
4. Only then may the next tick paint another frame.

Every message of a page that is waiting is handled in one turn. A page that is a frame ahead always has messages
waiting, and each WebGL frame is one: so a whole frame, 11 ms of work in the scene below, is executed between any
two of those steps. By the time a frame's turn comes, the canvas already holds a later one.

The first attempt moved only the tick, and changed nothing: 33 frames shown, as before. Counters put into the GPU
process for one run said why. In a second it executed about 88 frames and fired about 88 ticks, and 33 of the
ticks painted a frame. The others found the frame before them still waiting for steps 2 and 3. (This PC shows
textures as they are, so its frames wait for the GPU. The first attempt had assumed the other way.)

### The change

Before the GPU process executes a message of WebGL commands, it now does three things that otherwise wait for a
turn:

- it asks the GPU what has finished, and hands those frames to Windows;
- it fires a frame tick that was asked for, if one of the display's refresh times has gone by unused since the last
  tick;
- it hands over the frames that only waited for a turn (the other way of showing them).

Every frame tick also asks the GPU what has finished before it does anything else, so that a tick is not lost to a
frame that is done but not yet reported.

No more ticks fire than the display has refresh times, so nothing is painted that the screen could not show. A page
that is not ahead of the GPU process is treated as before: its ticks come from the timer.

`LADYBIRD_WEBGL_FRAME_TICKS=timer` brings the old behaviour back.

### The scene of change 5

`batched` with 60000 objects, on the 200 Hz monitor, three rounds of one run each in turn, the window manager at
200 passes a second throughout (labels `ab-ticks-*-batched-60000-200hz`). "Old" and "new" are this change off and
on; the number of frames is how far ahead change 5 lets the page get.

| | frames shown a second | 99% of shown frames within | page's fps | page's slowest 1% | executed a second |
|---|---:|---:|---:|---:|---:|
| old, 2 frames: before this change | 32.1 | 47 ms | 86.4 | 47.0 fps | 86.9 |
| **new, 2 frames: the default** | **81.9** | **23 ms** | 81.9 | 45.9 fps | 81.3 |
| old, 1 frame | 45.4 | 41 ms | 79.9 | 37.4 fps | 80.6 |
| new, 1 frame | 75.9 | 29 ms | 77.2 | 35.6 fps | 76.6 |
| new, 3 frames | 80.6 | 23 ms | 80.6 | 43.2 fps | 80.5 |

- **Every executed frame is shown**: 81.9 a second where 32.1 were, two and a half times as many.
- **The page draws 5% fewer** (81.9 against 86.4), because painting and handing over 50 more frames a second is
  work on the same thread that executes the page's WebGL calls.
- **Two frames ahead stays the default.** Change 5 left open whether one would be better, since one showed more
  while frames were held back. With that fixed, two shows the most.

The PC had far less other work on this day than on the days before, which is why this scene runs at 86 frames a
second here and ran at 62 in the tables of change 5. Numbers compare within a table, not across them.

### Every scene

All seven scenes with their usual loads, the old way and the new in turn, three rounds (labels
`ab-ticks-timer-suite-200hz` and `ab-ticks-shown-suite-200hz`):

| scene | shown, old | shown, new | page's fps, old | page's fps, new |
|---|---:|---:|---:|---:|
| pacing | 199.9 | 199.9 | 200.0 | 200.0 |
| drawcalls | 156.1 | 157.4 | 159.9 | 158.5 |
| batched | 93.7 | **197.8** | 198.9 | 198.5 |
| instanced | 14.7 | **30.4** | 83.0 | 82.1 |
| fillrate | 12.7 | **27.9** | 73.2 | 72.4 |
| postfx | 199.5 | 199.7 | 200.0 | 200.0 |
| uploads | 109.7 | 112.3 | 112.2 | 112.8 |

- **Nothing is slower.** The four scenes that already showed what they drew are within a percent or two.
- **`batched` with its usual load is shown at the monitor's rate**: 198 a second where 94 were.
- **`instanced` and `fillrate` show twice as many frames, and still only a third of what the page draws.** These
  are the two scenes the GPU limits. Their frames wait for the GPU to finish before Windows may read them, one
  frame at a time, and the GPU is busy with the frames the page has drawn since. The page draws 72 to 83 frames a
  second and 28 to 30 reach the screen; the rest cost GPU time and are never seen. This is the next thing to fix:
  if a page were not asked for a frame while one of its frames waits to be shown, the GPU's time would go to frames
  that are shown. [Change 7](#change-7-waiting-for-the-frame-in-flight-3-december-2026) fixes it from the other
  side: the GPU process waits for the frame that is being shown, and every frame the page draws is shown.

### The 60 Hz monitor

`batched` with 60000 objects on the 60 Hz monitor, three rounds (labels `ab-ticks-*-batched-60000-60hz`):

| | frames shown a second | 99% of shown frames within | page's fps |
|---|---:|---:|---:|
| old | 32.1 | 55 ms | 59.8 |
| new | **59.7** | **27 ms** | 60.0 |

The page was already kept to the monitor's 60 frames a second, and every other one was shown. Now all are, and no
more than the monitor refreshes.

### The other way of showing frames

On a PC where Windows cannot show the browser's textures as they are, frames are copied into swap chains and handed
over without waiting for the GPU. That path was tried with a switch put in for the purpose and taken out again: two
rounds of the scene of change 5 showed 41.8 frames a second the old way and 82.3 the new. Those runs are not kept.

### Tests

The 41 page tests for WebGL and the 22 unit tests of the GPU process's WebGL code pass. Because every frame tick
now starts by asking the GPU what has finished, for every page and not only for WebGL, all of the browser's page
tests were also run with the change and with `LADYBIRD_WEBGL_FRAME_TICKS=timer`: 20869 pass and 142 are skipped
either way, and none fails.

## Change 7: waiting for the frame in flight, 3 December 2026

Change 6 left the two scenes that the GPU limits showing a third of what the page drew. Measuring change 1 again by
frames shown said the same from the other side: in those two scenes the old `glFinish` showed 64 frames a second and
the fence 30. With this change the fence shows every frame the page draws, and more of them than `glFinish` did.

> **Corrected on 4 December.** "Shown" in this section means handed to Windows. With this change the frames of the
> two GPU-limited scenes were handed over in pairs, a millisecond or two apart and then nothing for 25 ms, and the
> monitor showed about one picture for each pair: about 45 a second, counted on the monitor, where this section says
> 78 and 69. So "every frame the page draws is shown" and "more than `glFinish` shows" below do not hold for what
> reaches the monitor. The uneven steps that this section leaves untraced were those pairs.
> [Change 8](#change-8-a-frame-waits-for-the-webgl-drawing-it-shows-4-december-2026) has the count and the cause.

### Why frames went unshown

The GPU process paints a frame of a page only once the GPU has finished the frame before it: one is in flight at a
time. Where the GPU is the limit, this is what became of the frame before:

1. The fence of change 1 puts that frame behind the page's WebGL drawing on the GPU, so the GPU starts on it at the
   moment it finishes that drawing.
2. The GPU process waits for the same fence before it executes the page's next WebGL frame, so it goes on at that
   same moment. It asks whether the frame before has finished (change 6), and the answer is no: the GPU has just
   started on it, and is done a fraction of a millisecond later.
3. Then a whole WebGL frame is executed, 12 to 14 ms in these scenes, before anyone asks again. By then the canvas
   holds a later picture, and the one that was ready to be painted all that time never is.

With `glFinish` this cannot happen, because it waits until the GPU has nothing left to do.

### The change

Before the GPU process executes a message of WebGL commands, after the steps of change 6:

- **It waits for the frame in flight, if a frame is ready to be painted behind it**: until the GPU has finished the
  work it was given for that frame, and 100 ms at the longest. The end of that work is marked on the GPU's queue
  when the frame is submitted (a Direct3D 12 fence that the queue signals), so the wait is for that frame, not for
  an idle GPU. Where no frame is held back there is nothing to wait for.
- **It then paints the frame that was held back**, with a frame tick of its own. Change 6 fires a tick here for a
  refresh time of the display that no tick has fired for. Where the GPU is the limit that tick has usually fired
  already, while the frame was held back, and painted nothing. So a tick now fires again for a refresh time that
  no frame was painted for. Refresh times are counted as they pass, a painted frame uses one up, and at most two are
  kept, so no more frames are painted than the display refreshes.

`LADYBIRD_WEBGL_FRAME_TICKS=nowait` leaves the wait out. (`timer` switches off change 6 and this change.)

### The scenes that the GPU limits

The whole suite on the 200 Hz monitor, four ways in turn, three rounds of one run each, the window manager at 200
passes a second and the PC at 30 to 71% CPU (labels `ab-wait-timer-suite-200hz`, `ab-wait-nowait-suite-200hz`,
`ab-wait-wait-suite-200hz`, `ab-wait-glfinish-suite-200hz`). "99% within" is the time within which 99% of the shown
frames follow the one before.

| `instanced`, 200 Hz | frames shown a second | page's fps | 99% within | page's slowest 1% |
|---|---:|---:|---:|---:|
| change 6 off (`timer`) | 14.5 | 83.5 | 73 ms | 54.6 fps |
| change 6, without the wait (`nowait`) | 30.6 | 82.5 | 37 ms | 55.7 fps |
| **with the wait: the default** | **78.2** | 78.2 | 25 ms | 40.0 fps |
| `glFinish` instead of the fence | 64.4 | 64.4 | 17 ms | 54.7 fps |

| `fillrate`, 200 Hz | frames shown a second | page's fps | 99% within | page's slowest 1% |
|---|---:|---:|---:|---:|
| change 6 off (`timer`) | 12.9 | 73.4 | 83 ms | 50.8 fps |
| change 6, without the wait (`nowait`) | 28.5 | 72.5 | 42 ms | 50.1 fps |
| **with the wait: the default** | **69.2** | 69.2 | 28 ms | 34.8 fps |
| `glFinish` instead of the fence | 64.6 | 64.5 | 29 ms | 44.1 fps |

- **Every frame the page draws is shown**: 78 and 69 a second where 31 and 28 were, about two and a half times as
  many, and over five times as many as before change 6.
- **More than `glFinish` shows**: 21% more in `instanced` and 7% more in `fillrate`.
- **The page draws 5% fewer frames than without the wait** (78 against 83, and 69 against 72). The GPU now also
  composes every one of them for the window, where it composed a third.
- **Frames come less evenly than with `glFinish` in `instanced`.** Half of the page's frames follow the one before
  within 11 ms, and one in a hundred takes 25 ms or more: with `glFinish` that is 15.5 ms and 18 ms. The page's
  slowest 1% of frames run at 40 fps against 55. In `fillrate` the two ways are level by the shown frames (28 and
  29 ms), and `glFinish` varied between its rounds (17, 29 and 31 ms) where the wait did not. Why the wait's frames
  come in uneven steps was not traced. It is the next thing to look at.

### The other scenes

The same rounds, and `batched` with 60000 objects in three rounds of its own (labels
`ab-wait-*-batched-60000-200hz`). Frames shown a second:

| scene | without the wait | with the wait | `glFinish` |
|---|---:|---:|---:|
| pacing | 200.0 | 199.9 | 200.0 |
| drawcalls | 163.5 | 160.8 | 164.2 |
| batched | 197.5 | 196.9 | 198.0 |
| batched, 60000 objects | 85.8 | 84.0 | 85.4 |
| postfx | 199.8 | 199.9 | 64.8 |
| uploads | 114.8 | 112.1 | 101.3 |

In all of these the page's frame rate is within two frames a second of the frames shown.

- **No scene loses more than 3%**, and the three that neither the monitor nor the GPU limits (`drawcalls`,
  `uploads`, `batched` with 60000 objects) are each about 2% lower with the wait. The rounds spread wider than that:
  `uploads` showed 101.6, 112.1 and 116.4 with the wait, and 114.8, 118.9 and 111.3 without. So these runs neither
  show that the wait costs those scenes something nor that it does not.

### The 60 Hz monitor

`instanced` and `fillrate` on the 60 Hz monitor, the same four ways, three rounds (labels `ab-wait-*-gpu-60hz`):

| `instanced`, 60 Hz | frames shown a second | page's fps | 99% within |
|---|---:|---:|---:|
| change 6 off (`timer`) | 60.0 | 60.0 | 18 ms |
| change 6, without the wait (`nowait`) | 30.2 | 80.0 | 37 ms |
| **with the wait: the default** | **60.0** | 60.0 | 18 ms |
| `glFinish` instead of the fence | 60.1 | 64.6 | 32 ms |

| `fillrate`, 60 Hz | frames shown a second | page's fps | 99% within |
|---|---:|---:|---:|
| change 6 off (`timer`) | 13.1 | 73.2 | 83 ms |
| change 6, without the wait (`nowait`) | 27.7 | 71.6 | 42 ms |
| **with the wait: the default** | **60.0** | 60.0 | 18 ms |
| `glFinish` instead of the fence | 59.9 | 64.3 | 31 ms |

- **With the wait both scenes run at the monitor's 60 frames a second, every frame shown, evenly.** In all six runs
  the longest gap between two shown frames was under 19 ms.
- **Without it the page drew more frames than the monitor refreshes**, 72 to 80 a second, and 28 to 30 were shown.
  A page that is ahead takes its pace from the GPU process's work and not from the display (change 5), which is how
  it gets past 60.
- **These are two states, not two points on a scale.** A page that keeps to the display's ticks leaves the GPU time
  to spare, 12 to 14 ms of work in every 16.7, so nothing is held back and it stays that way. A page that is ahead
  keeps the GPU busy with frames that are not shown, and stays that way too. `instanced` with change 6 off was in the
  first state in its three runs, and `fillrate` in the second. With the wait both scenes were in the first in six
  runs of six. What tips a run into one state or the other was not traced, so that the wait always does is
  observed here, not proven.
- **`glFinish` shows 60 too, but unevenly** (99% within 32 ms): the page draws 64 frames for 60 refreshes.

### The other way of showing frames

On a PC where Windows cannot show the browser's textures as they are, frames are copied into swap chains and handed
over without waiting for the GPU. No frame is in flight there in the sense above, so the wait should never be taken.
That path was run with a switch put into the build for the purpose and taken out again: two rounds on the 200 Hz
monitor and one run on the 60 Hz one. Those runs are not kept.

| swap chains | frames shown a second | page's fps | 99% within |
|---|---:|---:|---:|
| `instanced`, 200 Hz: change 6 off | 41.3 | 82.4 | 25 ms |
| without the wait | 80.8 | 80.8 | 13 ms |
| with the wait | 81.3 | 81.3 | 13 ms |
| `fillrate`, 200 Hz: change 6 off | 36.3 | 72.5 | 28 ms |
| without the wait | 71.8 | 71.8 | 15 ms |
| with the wait | 71.8 | 71.8 | 15 ms |
| `batched` with 60000 objects, 200 Hz: change 6 off | 42.8 | 87.4 | 45 ms |
| without the wait | 85.7 | 85.7 | 17 ms |
| with the wait | 83.2 | 83.3 | 18 ms |
| `instanced`, 60 Hz, with the wait | 60.0 | 82.2 | 25 ms |
| `fillrate`, 60 Hz, with the wait | 60.0 | 72.3 | 28 ms |

- **The wait changes nothing there**, as intended: change 6 alone shows every frame the page draws. One thing was
  put right for that. A frame that waits for nothing but its turn to be handed over is now handed over before the
  wait, so that it is not taken for a frame in flight.
- **On the 200 Hz monitor that path showed the two scenes more evenly than the default path does with the wait**:
  99% of the frames within 13 and 15 ms of the one before, where the default path has 25 and 28 ms. It also showed
  a few more of them (81 and 72 against 78 and 69), but those were different rounds an hour apart, so the counts do
  not compare. The evenness differs by two to one, which is more than rounds differ.
- **On the 60 Hz monitor it was the other way round**: the page drew 72 to 82 frames a second for the 60 that were
  shown, unevenly, where the default path with the wait has 60 of 60, evenly.

So which way of showing frames suits a page like these depends on the monitor, and on this PC neither was better on
both. A proper comparison needs the switch kept in the build and rounds that take the two ways in turn. That is
the next thing to try, together with the uneven steps of `instanced` above: the two may be one question.

### Tests

The 41 page tests for WebGL and the 22 unit tests of the GPU process's WebGL code pass. All of the browser's page
tests were run with the change: 20869 pass and 142 are skipped, as before it, and none fails.

### What was not measured

- **More than one page.** The wait is on the GPU process's main thread, which works for every page. While it waits
  for one page's frame, for as long as the GPU needs for it, the others' work waits too. The fence of change 1
  already waits in the same place, and `glFinish` waited there longer, but two pages at once were not tried.
- **Other GPUs and other systems.** The wait is for Direct3D only. Elsewhere nothing changes.

These results were measured before the change was committed. Their conditions files name the commit before it,
`e97394c6beb`.

## Change 8: a frame waits for the WebGL drawing it shows, 4 December 2026

Change 7 ended with a question: is the other way of handing frames to Windows, swap chains, the better one for these
pages? Answering it needed a count of what reaches the monitor, and that count showed three things: change 7 put far
fewer pictures on the monitor than it handed over, the fence of change 1 had let frames be handed over before the GPU
had drawn them, and swap chains do put more pictures on the monitor where the GPU is the limit.

> **Corrected on 4 December, with change 9.** The numbers in this section stand. Its account of the cause does not,
> in two places. First, a WebGL canvas is not one of the textures that Windows shows as they are (point 1 under "Why
> frames were handed over in pairs"): each canvas has a swap chain of its own, and its newest buffer is copied into
> that when a frame is handed over. Second, no frame "reached Windows before its picture was drawn" (point 2 there,
> the paragraph after the list, and "handed over before the GPU had drawn them" above): the copy and the swap
> chain's hand-over go into the queue that the fence holds back, so Windows had the picture only once it was drawn,
> before this change too. What made the pairs is what the second point under "The change" says: the page's next
> WebGL frame got to the GPU ahead of the copy that shows this one. Finishing a frame late made the wait of change 7
> apply to it, and the wait is what helped: the rows "without the wait" gain nothing. Finishing it late also moved
> its hand-over to the later moment, and that is where the fifth of the frames went that this section leaves lost.
> [Change 9](#change-9-a-frame-that-waits-only-for-webgl-drawing-is-handed-over-at-once-4-december-2026) hands such
> frames over early again and keeps the wait. That is the first point under "What this leaves", built.

### Counting pictures on the monitor

`on-screen.py` asks Windows each time its window manager has made a new picture for one monitor, and `collect.py`
counts those that change a tenth of the monitor or more while a scene is measured ("on screen fps"; how it works and
what to watch for is in [the benchmark's README](../README.md#four-frame-rates)). Only the times and the changed
areas are read, never the picture. All counts below are from the 200 Hz monitor, which had no other window on it.

### What reached the monitor before this change

Five ways of handing frames over and Chrome, in turn, three rounds of one run each on the 200 Hz monitor (labels
`paths-*-200hz`, measured on the build before this change, with the wait described under "The change" already in
it). In the second round every browser counted more pictures than its page drew (see the benchmark's README), so the
tables have the first and the third.

| `instanced`, 200 Hz | on screen, a second | handed over | page's fps |
|---|---:|---:|---:|
| change 7 as it was (`paths-textures-before`) | 48, 45 | 72, 70 | 72, 70 |
| with the wait before a WebGL frame goes to the GPU (`paths-textures`) | 50, 48 | 72, 70 | 72, 70 |
| swap chains, change 7 as it was (`paths-swapchains-before`) | 74, 73 | 72, 73 | 72, 73 |
| swap chains, with that wait (`paths-swapchains`) | 70, 75 | 76, 71 | 76, 71 |
| `glFinish` instead of the fence (`paths-glfinish`) | 50, 61 | 59, 64 | 59, 64 |
| Chrome (`paths-chrome`) | 70, 70 | | 68, 73 |

| `fillrate`, 200 Hz | on screen, a second | handed over | page's fps |
|---|---:|---:|---:|
| change 7 as it was | 43, 44 | 65, 64 | 65, 64 |
| with the wait before a WebGL frame goes to the GPU | 45, 42 | 64, 64 | 64, 64 |
| swap chains, change 7 as it was | 63, 70 | 65, 66 | 65, 66 |
| swap chains, with that wait | 58, 64 | 68, 64 | 68, 64 |
| `glFinish` instead of the fence | 43, 52 | 48, 56 | 48, 56 |
| Chrome | 65, 69 | | 62, 67 |

- **Change 7 put about 45 pictures a second on the monitor**, two thirds of the 64 to 72 frames it handed over. Its
  section says every frame was shown. That was the count of frames handed over.
- **Swap chains put up what they hand over**, 58 to 75 a second, which is what Chrome puts up.
- **`glFinish` puts up most of what it hands over** (85 to 95%), but hands over fewer.

In the scenes that the GPU does not limit, the ways do not differ by more than their rounds do. `pacing` hands over
200 frames a second every way, and 132 to 195 pictures were counted, with no way ahead of another. Chrome drew 145
to 179 frames a second there and put up nearly all of them. That loss is a different one, taken up under "What
this leaves".

### Why frames were handed over in pairs

Each event of the GPU process was logged with its time for one run, next to the pictures on the monitor. Where the
GPU is the limit, change 7 handed two frames over 2 ms apart, then none for 20 to 25 ms, and the monitor showed one
picture for the two. This is how:

1. Where Windows shows the browser's textures as they are (the default on this PC), a frame that changes nothing
   but a WebGL canvas gives the GPU no work of its own: the canvas is one of those textures.
2. The fence of change 1 holds the queue of the device that paints pages until the page's WebGL frame is drawn. A
   frame with no work on that queue is not held by it. It counted as finished the moment it was submitted, and was
   handed to Windows while the GPU still had 14 ms of drawing to do on the canvas it shows. Before change 1,
   `glFinish` had waited for that drawing.
3. Every other frame was caught by the wait of change 7, which waits for the queue itself, and was handed over
   when its canvas was drawn. The frame after it then went out at once, by 2.

So half of the frames reached Windows before their picture was drawn. Whether a half-drawn picture was ever on the
monitor was not checked: nothing here looks at the picture. Nothing promises that Windows waits for the drawing.

### The change

- **A frame that is submitted while the queue is held back by a page's WebGL drawing has finished once the queue is
  past that frame**, whether or not the frame gave the queue work. The queue is marked behind each fence it is told
  to wait for, and behind each frame (the Direct3D 12 fence of change 7).
  `LADYBIRD_WEBGL_FRAME_FINISH=early` brings the old moment back.
- **The frame in flight is finished and handed over before a page's next WebGL frame is given to the GPU.** The GPU
  takes up what waits on that queue only once it has nothing before it, so a WebGL frame given to it meanwhile is
  drawn first, and the frame in flight is finished a whole WebGL frame late. The GPU has the WebGL frame before to
  draw in that time, but it idles from the end of that until the next one reaches it, which costs frames where they
  are short (see "The scenes that the GPU does not limit"). `LADYBIRD_WEBGL_FRAME_TICKS=drawingfirst` leaves this
  wait out.
- **Two switches for comparing the ways of showing frames**, both kept in the build:
  `LADYBIRD_COMPOSITION_TEXTURES=off` has frames copied into swap chains, as on a PC where Windows cannot show the
  browser's textures as they are, and `LADYBIRD_COMPOSITION_HAND_OFF=finished` has those swap chains handed over
  only once the GPU has finished the frame.

### What reaches the monitor with this change

Six ways and Chrome, in turn, on the 200 Hz monitor (labels `paths2-*-200hz`): three rounds of one run each, then
two more of the default, swap chains and Chrome. All ran on the build with this change, the older ways through the
switches above. The PC was in use meanwhile: before the runs it was at 50 to 99% CPU, and the window manager made
169 to 197 passes a second. In 11 of the 48 runs another window had the keyboard at some point. Their numbers lie
among the others'.

Where Windows told of several pictures at once, only one of them is known to be the page's. The count is then a
range: without the others, and with them.

| `instanced`, 200 Hz | on screen, a second | handed over | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| the default before this change (`paths2-textures-early-finish`) | 46-47, 45-47, 46-52 | 66, 68, 68 | 30, 28, 29 ms | 47, 49, 50 |
| **the default with this change (`paths2-textures`)** | 50, 50-51, 52-53, 55-57, 53-60 | 65, 68, 66, 70, 63 | 18, 17, 18, 16, 19 ms | 51, 57, 52, 56, 49 |
| this change without the wait before a WebGL frame goes to the GPU (`paths2-textures-drawingfirst`) | 42-46, 44-47, 51-53 | 67, 67, 66 | 29, 29, 30 ms | 34, 33, 34 |
| swap chains before this change (`paths2-swapchains-early-finish`) | 66, 67-68, 65-75 | 66, 67, 65 | 17, 16, 18 ms | 56, 57, 52 |
| swap chains (`paths2-swapchains`) | 66, 68, 64, 62-63, 64-68 | 66, 68, 64, 66, 65 | 17, 16, 18, 20, 18 ms | 55, 57, 53, 44, 52 |
| swap chains handed over once finished (`paths2-swapchains-late`) | 57-66, 56-58, 53 | 62, 63, 59 | 18, 17, 21 ms | 53, 54, 40 |
| Chrome (`paths2-chrome`), which drew 72, 71, 67, 66, 68 | none, none, 59-82, 60-86, 60-85 | | | 34, 33, 30, 30, 30 |

| `fillrate`, 200 Hz | on screen, a second | handed over | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| the default before this change | 43-44, 41, 40-41 | 60, 61, 62 | 33, 32, 32 ms | 45, 46, 44 |
| **the default with this change** | 48-49, 48-54, 48-51, 47, 50 | 60, 60, 59, 63, 58 | 20, 19, 20, 18, 20 ms | 49, 47, 47, 54, 45 |
| this change without the wait before a WebGL frame goes to the GPU | 39-43, 41, 49-50 | 61, 60, 59 | 32, 32, 33 ms | 31, 31, 30 |
| swap chains before this change | 60, 61, 58-60 | 60, 61, 58 | 18, 18, 20 ms | 52, 53, 46 |
| swap chains | 60, 60-64, 58-61, 56, 58-60 | 61, 61, 59, 58, 58 | 18, 18, 19, 21, 20 ms | 52, 52, 50, 44, 48 |
| swap chains handed over once finished | 52-53, 50-51, 51-53 | 57, 57, 55 | 19, 19, 21 ms | 50, 50, 46 |
| Chrome, which drew 64, 65, 61, 59, 61 | none, none, 48-60, 52-59, 47-60 | | | 33, 32, 30, 30, 30 |

- **With this change the default puts more pictures on the monitor, in each of the three rounds that have both**: 50
  to 53 a second instead of 45 to 52 in `instanced`, and 48 to 54 instead of 40 to 44 in `fillrate`. Frames are
  handed over evenly, 99% of them within 16 to 20 ms of the one before instead of 28 to 33 ms. One or two fewer are
  handed over a second.
- **A fifth of the frames handed over still does not reach the monitor**: on average 52 to 54 of 66, and 48 to 50 of
  60. Before this change it was close to a third.
- **The wait before a WebGL frame goes to the GPU is what keeps the page's frames even.** Without it the slowest
  hundredth of the page's frames run at 30 to 34 a second instead of 45 to 57, and fewer pictures reach the monitor
  (46 to 49 of 67, and 43 to 45 of 60).
- **Swap chains put every frame on the monitor**: on average 65 to 66 of 66, and 59 to 60 of 59. That is 16 to 26%
  more than the default with this change. This change makes no difference to them, as a frame there always has a
  copy for the queue to make.
- **Handed over only once the GPU has finished, the same swap chains lose that**: 55 to 59 of 61, and 51 to 52 of
  57. That is close to what the default puts up, and a tenth to a sixth less than they put up when handed over
  early.
- **Chrome's count is too wide to use here.** `on-screen.py` wrote no log in Chrome's first two rounds: it had
  stopped by itself, for a reason it did not leave behind. One way that it can stop is closed since, and
  `run-suite.ps1` now says when it does. In the other rounds Windows told of an eighth to a third of Chrome's
  pictures along with another, so Chrome put up between 59 and all of the 66 to 68 frames it drew in `instanced`,
  and between 47 and all of the 59 to 61 in `fillrate`. In the rounds before this change it put up all of them (70
  and 70 of 68 and 73, and 65 and 69 of 62 and 67).

### Why swap chains handed over early reach the monitor one for one

A swap chain is handed over by a call that goes into the GPU's queue behind the drawing, the moment the frame is
submitted. Windows takes the frame when the GPU gets there, and no process has to hear of it first. A texture that
Windows shows as it is has nothing of the kind: Windows reads it whenever it makes its next picture. So this process
first has to hear that the GPU has finished, and only then tells Windows. The interface for such textures
(`IDCompositionTexture`) tells when Windows has stopped reading one, and nothing else.

That the moment decides, and not swap chain against texture, is what `paths2-swapchains-late` shows: the same swap
chains, the same copy, handed over at the later moment, and a tenth to a sixth fewer pictures reach the monitor. One
run of each way was also logged with the window manager's passes next to it. The window manager kept making 150 to
180 passes a second every way. With early swap chains every picture came 10 to 20 ms after the one before. With both
late ways some came less than 10 ms after the one before, and more came 25 to 35 ms after (41 and 91 in the run of
the default).

What happens to a frame that is handed over late was not traced further. The likely reading: by the time this
process has heard that the GPU finished, the GPU has the next WebGL frame, which takes 15 ms here, and the window
manager's picture with the frame in it waits behind that drawing, so that the frame after it arrives in time for the
same picture.

### The scenes that the GPU does not limit

Five ways, four runs each on the 200 Hz monitor, the mean of the four (`paths2-swapchains-early-finish` ran once and
is left out):

| | `postfx`: on screen / handed over / page's fps | `drawcalls` | `uploads` |
|---|---:|---:|---:|
| the default before this change | 140 / 187 / 182 | 108 / 112 / 113 | 65 / 65 / 65 |
| **the default with this change** | 138 / 165 / 164 | 104 / 107 / 107 | 64 / 64 / 64 |
| this change without the wait before a WebGL frame goes to the GPU | 132 / 190 / 186 | 109 / 112 / 113 | 68 / 68 / 68 |
| swap chains | 156 / 192 / 191 | 110 / 116 / 116 | 76 / 76 / 76 |
| swap chains handed over once finished | 146 / 171 / 170 | 103 / 107 / 108 | 69 / 69 / 69 |

- **`postfx` draws a tenth fewer frames with this change, and as many reach the monitor as before.** All four runs
  agree: 157 to 170 frames handed over a second instead of 182 to 194, and 126 to 146 pictures on the monitor
  either way. The page's frames are 5 to 6 ms apart here. The likely reason is the wait before a WebGL frame goes
  to the GPU: it leaves the GPU idle from the end of one frame until the next one reaches it, which is little of a
  frame of 15 ms (about two frames in a hundred, in the tables above) and much of a frame of 5 ms. Without that
  wait the frames are there. They were also there before this change, when a frame that showed nothing new but a
  canvas had finished at once and left the wait nothing to wait for. The frames that are no longer drawn are ones
  that did not reach the monitor before either. Somebody who watches a frame counter on such a page sees a lower
  number, and `LADYBIRD_WEBGL_FRAME_TICKS=drawingfirst` gives it back, at the price in the tables above.
- **`drawcalls` shows no difference.** The runs of one way differ by more than the ways do. One run of the default
  with this change (81 frames handed over) and one of swap chains (94) stand apart: the page's own script took
  longer in them (10.4 ms instead of 6.9, and 7.6 instead of 6.5), so the PC was busy. Without that run the default
  with this change has 112 pictures on the monitor and 115 frames handed over.
- **`uploads` tells nothing here.** Its runs go from 52 to 92 frames a second and follow the time the page's script
  took, 9.5 to 17.6 ms, which the PC's other work decided.
- **`pacing`** (in the rounds of the scenes above) hands over 200 frames a second every way, and 129 to 194 pictures
  were counted, with no way clearly ahead: 139 before this change, 156 with it, 160 with swap chains, on average.
  Chrome drew 147 to 178 and put up 144 to 152 in the three rounds that have its count.
- **Swap chains put more pictures on the monitor in `postfx` too**: 140 to 181 in their four runs, 156 on average,
  against 138 to 140.

### The 60 Hz monitor

Four ways, four runs each (labels `paths2-*-60hz`: one round of all six ways, then three of these four). The count
on screen is of no use on this monitor (see the benchmark's README), which leaves the frames handed over and the
page's own frames.

| `instanced`, 60 Hz | handed over | page's fps | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| the default before this change | 60, 60, 60, 60 | 66, 67, 66, 73 | 40, 40, 40, 39 ms | 44, 46, 44, 55 |
| **the default with this change** | 60, 60, 60, 60 | 66, 66, 66, 71 | 29, 31, 29, 29 ms | 49, 51, 39, 53 |
| this change without the wait before a WebGL frame goes to the GPU | 60, 60, 60, 60 | 60, 60, 60, 60 | 31, 32, 19, 18 ms | 60, 37, 60, 60 |
| swap chains | 60, 60, 60, 60 | 66, 64, 72, 73 | 29, 29, 27, 27 ms | 54, 52, 56, 58 |

| `fillrate`, 60 Hz | handed over | page's fps | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| the default before this change | 60, 60, 60, 60 | 60, 60, 60, 60 | 19, 19, 21, 18 ms | 60, 60, 60, 60 |
| **the default with this change** | 58, 58, 60, 60 | 58, 58, 60, 60 | 20, 20, 19, 18 ms | 30, 45, 60, 60 |
| this change without the wait before a WebGL frame goes to the GPU | 58, 58, 60, 60 | 58, 57, 60, 60 | 34, 34, 33, 32 ms | 30, 27, 60, 60 |
| swap chains | 59, 59, 60, 60 | 59, 59, 64, 60 | 19, 20, 30, 18 ms | 49, 48, 55, 60 |

- **`instanced`, which this GPU draws 66 times a second, is handed over 60 times a second every way.** With this
  change the hand-overs are more even: 99% within 29 to 31 ms of the one before instead of 39 to 40 ms. The page
  still draws 66 to 71 frames for the 60, as change 7's section describes. Without the wait it draws the 60, and
  its frames were the steadiest in three runs of four.
- **`fillrate`, which this GPU draws just 60 times a second, lost its 60 in two runs of four with this change.**
  Before this change it kept 60 in all four. With it, two runs came to 58 a second, with the slowest hundredth of
  the page's frames at 30 and 45 a second. Every way in which a frame has finished only once the GPU has drawn it
  fell short in those two rounds, swap chains too, so the PC took part. The way before this change, in which such
  a frame had finished at once, did not. A scene that the GPU can just draw 60 times a second has nothing to
  spare, and this change takes a little: about two frames in a hundred on the 200 Hz monitor.
- **`postfx` and `pacing`** are handed over 60 times a second every way, the page's slowest frames included.

### Tests

The 41 page tests for WebGL and the 22 unit tests of the GPU process's WebGL code pass. All of the browser's page
tests were run with the change: 20869 pass and 142 are skipped, as before it, and none fails. No test looks at what
a monitor shows, so none of them covers what this change is about: that is in the rounds above.

### What this leaves

- **The default still loses a fifth of its frames where the GPU is the limit, and swap chains lose none.** What the
  rounds point to is handing a page's WebGL canvas over as a swap chain is, in the GPU's queue behind its drawing,
  while the rest of the page stays textures. That is not built. Making swap chains the default for everything is
  the other way, and what that costs pages without WebGL (a copy of what changed, every frame) is not measured.
- **This change costs frames in two places**: `postfx` on the 200 Hz monitor draws a tenth fewer (and shows as
  many), and `fillrate` on the 60 Hz monitor lost its 60 in two runs of four. Swap chains, with the same wait, lose
  nothing in `postfx`.
- **`pacing` puts 130 to 195 pictures on the monitor of the 200 it hands over, every way.** Chrome does no better
  (144 to 152). The window manager itself made 169 to 197 passes a second while the PC was in use. Frame ticks
  still come from a timer and not from the monitor's refresh. Whether that is part of the loss is not known.
- **Whether a picture was ever on the monitor half drawn before this change is not known.** Nothing here looks at
  the picture.
- **Several pages at once were not measured.** A frame of another page that is submitted while the queue waits for
  a WebGL page's drawing now also has finished only once the queue is past it.
- **The count on screen works on one monitor of this PC, and gave Chrome a range.** Windows' own trace of frames
  shown (PresentMon reads it, with administrator rights) would count each browser's frames apart from the rest.

These results were measured before the change was committed. Their conditions files name the commit before it,
`94954edb64f`, as modified.

## Change 9: a frame that waits only for WebGL drawing is handed over at once, 4 December 2026

Change 8 left the default losing a fifth of its frames between the hand-over and the monitor where the GPU is the
limit, and pointed at handing a WebGL canvas over the way a swap chain is. Reading the code for that showed that a
canvas already goes to Windows through a swap chain, and that only the moment of its hand-over was late. With this
change the moment is the early one for a frame that changes nothing but WebGL canvases, and every such frame reaches
the monitor: 68 pictures a second of 68 frames in `instanced` and 62 of 62 in `fillrate`, where the hand-over of
change 8 put up 50 to 54 of 70 and 45 to 47 of 63.

### How a WebGL canvas reaches Windows

Change 8's section has this wrong (see the correction at its top). What the code does:

1. On Direct3D, the buffers that a page's WebGL canvas draws into are made to be copied into a swap chain
   (`OpenGLContext::allocate_d3d_color_buffer`). A canvas that is a layer of its own has a swap chain of its own.
   When a frame is handed over, the canvas's newest buffer is copied into that swap chain and the swap chain is
   presented (`update_placed_content` and `show_changes` in `window_server/direct_composition/remote_layer.rs`). The
   buffer is not a texture that Windows reads as it is.
   [Change 2](#change-2-tried-and-not-kept-showing-webgl-buffers-without-a-copy-1-december-2026) tried that and was
   not kept.
2. The copy and the present are calls into the queue of the device that paints pages, and the fence of change 1
   holds that queue until the page's WebGL frame is drawn. So whenever the hand-over is made, Windows gets the
   picture only after the GPU has drawn it.
3. Where Windows can show the browser's textures as they are, the GPU process hands every frame over only once the
   GPU has finished it: the page's own tiles are such textures, and Windows reads them whenever it makes a picture.
   Change 8 made a frame that shows WebGL drawing finish when that drawing is done, and so moved the hand-over of
   the canvas to that later moment along with it. By 2, a canvas does not need that.

The later moment is the one that loses frames. Change 8 measured that for swap chains (`paths2-swapchains-late`), and
its "Why swap chains handed over early reach the monitor one for one" says why.

### The change

- **The GPU process notes which frames wait for nothing but a page's WebGL drawing.** A frame is one if it is
  submitted while the queue is held back by such drawing, gives the queue no work of its own, and nothing given to
  the queue before it is unfinished. All that such a frame shows new is WebGL canvases.
- **Such a frame is handed over as soon as it is submitted.** Its copies and presents go into the queue behind the
  drawing that they show.
- **It has finished once those copies are made.** The queue is marked again behind them. The wait before a page's
  next WebGL frame is given to the GPU (changes 7 and 8) so takes in the copy, and that frame cannot get to the GPU
  ahead of it. That order is what ended the pairs of change 8.
- **The buffers that such a frame shows stay taken until the GPU has finished the frame.** With the early hand-over
  they would otherwise be free as soon as the next frame is handed over, which can be before the copy from them is
  made, and the page could be given one to draw into.
- **Every other frame is handed over as before**, once the GPU has finished it. A frame of a page that repaints
  something of its own along with its canvas is one of those.
- `LADYBIRD_WEBGL_FRAME_HAND_OFF=finished` brings the hand-over of change 8 back.

With `LADYBIRD_COMPOSITION_TEXTURES=off`, a frame behind WebGL drawing now likewise has finished only once its copy
into the window's swap chain is made.

### What reaches the monitor

Two batches on the 200 Hz monitor, both on the build with this change, the hand-over of change 8 through the switch.

- **First batch** (labels `handoff-*-200hz`): the new hand-over, the previous one, swap chains for everything
  (`LADYBIRD_COMPOSITION_TEXTURES=off`) and Chrome, in that order, four rounds of one run each. The PC was in use:
  63 to 90% CPU before the runs, and the window manager made 155 to 196 passes a second. **Two of the four runs of
  the new hand-over were measured with another window covering the browser's**: the monitor's picture did not change
  while their scenes ran, so they have no count, and `run-suite.ps1` noted another window in front for those two and
  one more. What a page draws while nobody can see it says little, so this batch alone did not settle anything.
- **Second batch** (labels `handoff2-*-200hz`): the new and the previous hand-over, five rounds of one run each, the
  order turned round from one round to the next. A run with another window in front, or without the count, was to
  be set aside and repeated. None was. The PC was quieter: 38 to 76% CPU before the runs, and 194 to 200 passes a
  second in nine runs of ten (172 in the other).

Where Windows told of several pictures at once, the count is a range, as in change 8.

| `instanced`, 200 Hz | on screen, a second | handed over | 99% of pictures within | page's 1% low |
|---|---:|---:|---:|---:|
| **the new hand-over**, second batch (`handoff2-early`) | 67, 68-72, 68-71, 68, 67-68 | 67, 69, 69, 68, 69 | 24, 22, 23, 24, 26 ms | 55, 58, 57, 54, 58 |
| the previous hand-over, second batch (`handoff2-late`) | 49, 49-50, 49-57, 53-60, 50-52 | 70, 71, 70, 69, 70 | 33, 34, 33, 33, 34 ms | 59, 59, 59, 57, 56 |
| **the new hand-over**, first batch (`handoff-early`) | none, 67-75, none, 68 | 68, 67, 69, 68 | 23, 23 ms | 55, 57, 57, 55 |
| the previous hand-over, first batch (`handoff-late`) | 52-53, 54-57, 61-62, 60-63 | 70, 69, 68, 67 | 33, 34, 34, 36 ms | 60, 56, 54, 50 |
| swap chains, first batch (`handoff-swapchains`) | 68, 68-71, 68-69, 68 | 68, 69, 69, 68 | 22, 22, 26, 20 ms | 50, 58, 48, 57 |
| Chrome, first batch (`handoff-chrome`), which drew 73, 72, 73, 72 | 56-92, 56-89, 57-89, 57-94 | | 31, 32, 38, 32 ms | 34, 34, 36, 35 |

| `fillrate`, 200 Hz | on screen, a second | handed over | 99% of pictures within | page's 1% low |
|---|---:|---:|---:|---:|
| **the new hand-over**, second batch | 61-63, 62, 61-62, 61, 62 | 61, 62, 62, 62, 62 | 28, 23, 24, 28, 24 ms | 52, 53, 53, 53, 51 |
| the previous hand-over, second batch | 43-50, 45-46, 47-52, 45, 44 | 63, 63, 63, 63, 63 | 39, 37, 37, 36, 37 ms | 50, 55, 52, 54, 51 |
| **the new hand-over**, first batch | none, 61, none, 62 | 62, 61, 64, 62 | 23, 24 ms | 52, 42, 51, 51 |
| the previous hand-over, first batch | 46-47, 49, 53-55, 53 | 64, 63, 62, 62 | 37, 36, 37, 38 ms | 53, 54, 51, 50 |
| swap chains, first batch | 62-64, 62-66, 62-64, 62-67 | 62, 62, 62, 62 | 24, 23, 27, 28 ms | 52, 54, 52, 53 |
| Chrome, first batch, which drew 66, 66, 66, 66 | 56-63, 47-63, 55-64, 51-67 | | 38, 44, 42, 45 ms | 30, 32, 30, 30 |

- **Every frame that is handed over reaches the monitor.** In the second batch that is on average 68 to 69 pictures
  a second of 68 frames in `instanced`, and 61 to 62 of 62 in `fillrate`. The previous hand-over put up 50 to 54 of
  70, and 45 to 47 of 63. That is 26 to 38% more pictures on the monitor, and more in each of the five rounds. The
  two runs of the first batch that have a count say the same.
- **Pictures follow one another more evenly**: 99% of them within 22 to 28 ms of the one before, instead of 33 to
  39 ms.
- **It is level with swap chains for everything**, which put up 68 to 69 of 68, and 62 to 65 of 62, in the first
  batch.
- **The page draws about two frames in a hundred fewer**: 68.3 a second instead of 70.0, and 61.7 instead of 63.0,
  fewer in each of the five rounds. The wait before its next WebGL frame now takes in the copy.
- **Chrome's count is a range again**, too wide to place it: between 56 and all of the 72 to 73 frames it drew in
  `instanced`, and between 47 and all of the 66 in `fillrate`.

The log of frames handed over ("shown 99% ms" in the summary) has, for the new hand-over, the moments at which frames
were painted, as that is when they are now handed over: 99% within 28 to 32 ms of the one before, against 16 to 18 ms
for the previous hand-over, whose moments are those at which the GPU had finished. On the monitor it is the other
way round, as the tables show, so those are the times given there.

### The other scenes

The second batch, five runs each, the mean of the five:

| on screen / handed over / page's fps | `postfx` | `pacing` | `drawcalls` | `uploads` |
|---|---:|---:|---:|---:|
| **the new hand-over** | 176 / 200 / 205 | 175 / 200 / 200 | 127 / 135 / 136 | 92 / 92 / 92 |
| the previous hand-over | 177 / 198 / 198 | 175 / 200 / 200 | 133 / 136 / 137 | 90 / 90 / 90 |

- **`postfx` and `pacing` show no difference on the monitor.** `postfx` is handed over 196 to 200 times a second in
  every run of both batches with the new hand-over. With the previous one it is 198 to 199 in the second batch and
  187 to 190 in the first.
- **The tenth of `postfx`'s frames that change 8 cost is not seen here, with either hand-over.** Change 8's rounds
  had 157 to 170 frames handed over a second for what is "the previous hand-over" here. Its code differs from
  change 8's in one call (finished work is collected before a frame is submitted behind WebGL drawing), and the PC
  was not as busy. Which of the two it was is not known.
- **`drawcalls` loses about four in a hundred of its frames on the way to the monitor that it did not lose before.**
  The new hand-over put up 91 to 98% of what it handed over (94% on average), the previous one 97 to 100% (98%). The
  share was the lower one in each of the five rounds: by less than a point in one, and by six to nine points in
  two. In pictures that is 127 a second against 133, with runs of 119 to 137 and 126 to 137, so the counts alone
  would not show it. Why was not looked into. This page hands a frame over every 7 ms, and its script, not the GPU,
  sets that pace.
- **`uploads` shows no difference**: 92 against 90.
- **`pacing` still puts 175 pictures on the monitor of the 200 handed over**, either way.

In the first batch `drawcalls` and `uploads` came out lower with the new hand-over (107 and 70 frames handed over a
second against 111 and 77). Three of those four runs had another window in front, which is why the second batch was
made. The two runs of the first batch that have a count put up 147 and 159 pictures a second in `postfx` (the
previous hand-over: 127 to 155), 144 and 138 in `pacing` (107 to 166), 113 and 103 in `drawcalls` (87 to 120), and
76 and 70 in `uploads` (62 to 83).

### The 60 Hz monitor

Three ways, four rounds of one run each (labels `handoff-*-60hz`, the first batch). No run had another window in
front. The count on screen is of no use on this monitor: it came to 79 pictures a second in `postfx`. What reaches
this monitor was not counted.

| `instanced`, 60 Hz | handed over | page's fps | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| **the new hand-over** | 60, 60, 60, 60 | 69, 69, 70, 71 | 29, 29, 29, 40 ms | 57, 55, 56, 58 |
| the previous hand-over | 60, 60, 60, 60 | 70, 72, 72, 72 | 28, 28, 29, 28 ms | 52, 58, 58, 55 |
| swap chains | 60, 60, 60, 60 | 71, 72, 72, 72 | 27, 27, 27, 27 ms | 57, 58, 58, 58 |

| `fillrate`, 60 Hz | handed over | page's fps | 99% of hand-overs within | page's 1% low |
|---|---:|---:|---:|---:|
| **the new hand-over** | 60, 60, 60, 60 | 60, 62, 62, 63 | 18, 32, 32, 32 ms | 60, 52, 53, 54 |
| the previous hand-over | 60, 60, 60, 60 | 60, 65, 60, 60 | 18, 31, 18, 18 ms | 60, 55, 60, 60 |
| swap chains | 60, 60, 60, 60 | 60, 64, 60, 60 | 17, 30, 17, 17 ms | 60, 55, 60, 60 |

- **Every way hands over 60 frames a second in every run**, in `postfx` too. Change 8 had `fillrate` at 58 a second
  in two runs of four. No run of any way fell below 60 here.
- **`fillrate`, which this GPU draws just over 60 times a second, kept to the monitor's steps in one run of four
  with the new hand-over, and in three of four with the others.** In the other runs the page drew 62 to 65 frames
  for the 60, the slowest hundredth of its frames ran at 52 to 55 a second, and 1% of the hand-overs came two
  refreshes after the one before.

### The check that frames are shown whole

`check-sync.ps1 -Captures 100 -From screen -Monitor DISPLAY2` passes with 512, 192 and 32 steps, and with 512 steps
and `dom=1`: 77 to 99 different frames in 100 pictures of the monitor, and none unfinished.

**A pass says less than it did.** The run that is meant to fail, with `LADYBIRD_WEBGL_SYNC=none`, passes on this build
too, with either hand-over (see [the benchmark's README](../README.md#checking-that-frames-are-shown-whole)). So that
no frame is shown before it is drawn rests on reading the code and not on a test: the fence holds the queue, the copy
and the present are in that queue in order, a frame is handed over early only if it has nothing else for the queue,
and the buffers stay taken until the copy is made.

### Tests

The 41 page tests for WebGL and the 92 unit tests of the GPU process's core pass. All of the browser's page tests
were run with the change: 20869 pass and 142 are skipped, as before it, and none fails. No test looks at what a
monitor shows.

### What this leaves

- **A page that repaints something of its own every frame keeps the later hand-over**, and with it the loss of
  change 8: a frame counter in the page's text, or a 2D canvas over the WebGL one. The scenes here change their text
  twice a second. No scene that does it every frame was measured (`dom=1` of the sync check is one, and only says
  that such frames are whole).
- **`drawcalls` puts about four in a hundred fewer of its frames on the monitor**, for a reason not looked into.
- **`fillrate` on the 60 Hz monitor kept to the monitor's steps less often.**
- **The page draws two frames in a hundred fewer where the GPU is the limit.**
- **`pacing` puts 175 pictures on the monitor of the 200 handed over.** Frame ticks still come from a timer and not
  from the monitor's refresh.
- **Several pages at once were not measured**, nor a canvas that is not a layer of its own, whose frames keep the
  later hand-over.
- **The sync check no longer fails when it should.** Until it does, nothing here tests that a frame is whole when
  it is shown.
- **Chrome's count is still a range**, and the count works on one monitor of this PC.

These results were measured before the change was committed. Their conditions files name the commit before it,
`8cd6637c403`, as modified.

## Change 10: the copies that show a frame are made before the next WebGL frame, 4 December 2026

Change 9 left out a page that repaints something of its own every frame, and no scene here was one. This change
adds such pages to the benchmark, measures what they got, and takes up what it found.

**It did less than was hoped.** The early hand-over of change 9 cannot be given to such a page. What its frames
lost turned out to depend on whether something else uses the GPU as well. When a second WebGL page did, a page that
repaints a line of its text every frame put every frame it handed over on the monitor with this change, 99% of the
pictures within 27 to 30 ms of the one before, where it put up 58 to 60 of 62 before, 99% within 34 to 39 ms. It
drew four frames in a hundred fewer for that. With the GPU to itself, such a page lost nothing before this change
either, and the change costs it less than one frame in a hundred. No page draws more frames with it. A second half
of the change, which did draw more, was measured and taken out again: it made every picture reach the monitor a
frame later.

### A page that repaints something of its own

A frame-rate meter such as stats.js draws a small 2D canvas every frame. Other pages write a number into their text.
The scenes here did neither: they change a line of text twice a second. `repaint=` now has a scene do it every
frame (see [the benchmark's README](../README.md#getting-numbers-that-mean-something)): `text` changes a line of the
page's text, `canvas` draws a small 2D canvas with a graph, and `hidden` draws that canvas without showing it, as a
meter draws the graphs that it does not show.

Before this change, on the 200 Hz monitor, one run each (labels `repaintprobe-*-200hz`, on the build of change 9):

| repainted every frame | `instanced` on screen | handed over | 99% of pictures within | `fillrate` on screen | handed over | 99% of pictures within |
|---|---:|---:|---:|---:|---:|---:|
| nothing | 67-70 | 67 | 26 ms | 61-63 | 61 | 28 ms |
| a line of text | 60-65 | 64 | 33 ms | 53-54 | 58 | 37 ms |
| a 2D canvas | 60-62 | 64 | 32 ms | 54-55 | 58 | 36 ms |
| a 2D canvas that is not shown | 59-62 | 64 | 33 ms | 53-54 | 58 | 37 ms |

- **Such a page drew about one frame in twenty fewer**: 64 a second instead of 67, and 58 instead of 61. The repaint
  itself is not what takes the time: the scene's script takes 0.1 ms a frame either way, and these scenes wait for
  the GPU.
- **Some of what it drew did not reach the monitor**, about 3 to 8 frames in a hundred.
- **Its pictures were spaced unevenly**: 99% within 32 to 37 ms of the one before, instead of 26 to 28 ms.
- **The three kinds came out alike**, the canvas that is not shown too. Its drawing is work for the queue that
  paints pages, and by the rules of change 9 a frame behind such work is not one that waits for nothing but WebGL
  drawing. That reading was not checked further.

### Why such a frame cannot be handed over early

The question that led here was whether the early hand-over of change 9 could be given to these frames too. It
cannot. A frame that repaints a part of the page paints a tile, and a tile is a texture that Windows reads as it is,
whenever it makes a picture. Handed over before the GPU has painted it, a tile could be shown half painted. A WebGL
canvas is different only because it reaches Windows through a copy that waits in the GPU's queue behind the drawing.

So these frames keep the later hand-over. What could be changed is what that hand-over cost.

### What the later hand-over does

The frame of such a page is handed over once the GPU has finished it. Where the GPU is the limit, that moment is
nearly always inside the wait of change 7: the GPU process waits for the frame in flight just before it gives the GPU
the page's next WebGL frame. So the order there was: the GPU finishes the frame; the GPU process hands it over (it
has the canvas copied into its swap chain, presents the swap chain, and commits the change of the tiles); then it
gives the GPU the next WebGL frame. Timers that were built in for this and taken out again showed two things
(their runs were not kept):

1. **The copy ran in no order with the next WebGL frame.** The copy goes into the queue of the device that paints
   pages, and the WebGL frame is given to the device that draws WebGL a moment later. Nothing made the GPU do the
   copy first. When it drew the WebGL frame first, the picture came a whole WebGL frame late, about 15 ms, next to
   the one after it, and Windows showed one of the two. Change 9 had put the same two in order for the frames that
   it hands over early. The frames handed over late had no such order.
2. **The GPU has nothing of the browser's to do while the frame is handed over.** The hand-over took the GPU
   process 1.25 to 1.4 ms a frame: 0.05 ms to have the copy drawn, 0.27 ms to give that to the GPU, 0.33 ms to
   present the swap chain, 0.42 ms to commit, and 0.2 ms for the rest. All of it lay between the moment the GPU had
   finished and the moment it was given the next WebGL frame. A frame takes this GPU about 15 ms in these scenes,
   so that is the frame in twenty. A page that repaints nothing has its frames handed over early, which takes
   0.9 ms as well, and that is done while the GPU draws.

The first is what this change puts right. The second looked like time to win back, and is not: see
[below](#tried-and-not-kept-showing-the-frame-once-the-gpu-has-the-next-webgl-frame).

### The change

- **The queue is marked behind what a later hand-over gave it, and the next WebGL frame waits for that mark.** That
  puts the copy ahead of the WebGL frame, as change 9 did for its frames. The copies take 0.1 to 0.5 ms.
- **Nothing else changes.** The frame is shown where it was, before the GPU is given the next WebGL frame.
- `LADYBIRD_WEBGL_FRAME_COPIES=unordered` leaves the wait out, as before.

### What reaches the monitor

What the frames of such a page lost before this change was not the same from one hour to the next. In the runs
above, and in the first three rounds of the next section, `instanced` ran at 61 to 64 frames a second with a line of
text repainted, and lost frames. From the fourth of those rounds on it ran at 67 to 72, with the same code, and lost
none. Something else on the PC had used the GPU until then. What it was is not known, so one batch here has the GPU
shared on purpose.

**With the GPU shared** (labels `shared-text-*-200hz`). A second copy of the browser showed `postfx` on the 60 Hz
monitor for as long as the rounds ran. Three rounds of one run each on the 200 Hz monitor, the order of the two ways
turned round from one round to the next, a line of text repainted every frame. With the second page on its
monitor, the window manager made 153 to 179 passes a second:

| the GPU shared, 200 Hz | on screen, a second | handed over | 99% of pictures within | page's 1% low |
|---|---:|---:|---:|---:|
| `instanced`, **copies waited for** | 61-63, 60-61, 59-60 | 61, 60, 59 | 27, 28, 28 ms | 46, 44, 41 |
| `instanced`, the behaviour before | 59-60, 59-61, 57-60 | 63, 63, 61 | 35, 34, 35 ms | 47, 47, 45 |
| `fillrate`, **copies waited for** | 55, 54, 54 | 55, 54, 54 | 29, 29, 30 ms | 43, 41, 24 |
| `fillrate`, the behaviour before | 53-58, 53-59, 53-54 | 56, 57, 56 | 35, 37, 39 ms | 42, 45, 42 |

- **Every frame handed over reaches the monitor**: 60 to 61 pictures a second of 60 frames in `instanced` on
  average, where the behaviour before put up 58 to 60 of 62.
- **Pictures follow one another more evenly**: 99% of them within 27 to 30 ms of the one before, instead of 34 to
  39 ms, in each of the three rounds.
- **The page draws about four frames in a hundred fewer**: 59.9 a second instead of 62.3, and 54.1 instead of 56.3.
  Those were frames that mostly did not reach the monitor: the pictures on it are as many as before in `fillrate`,
  and one or two a second more in `instanced`.

The first three rounds of the next section say the same for the time when the GPU was shared with something
unknown: what was kept (`showing-textgpu-atonce`) put up 62-67, 62-64 and 67-70 pictures a second of 62, 62 and 68
frames in `instanced`, 99% within 27, 23 and 24 ms, and the behaviour before (`showing-text-unordered`) 59-64, 58-61
and 60-69 of 64, 62 and 61, within 32, 33 and 32 ms.

**With the GPU to itself** (labels `copies-*-200hz`). Four rounds of one run each for a line of text and for a page
that repaints nothing, three for the two kinds of 2D canvas, the order turned round from one round to the next. One
run of 29 had another window in front and was set aside and repeated. The window manager made 194 to 200 passes a
second before 27 of the 28 runs, and 168 before the other. The PC was at 31 to 86% CPU.

| the GPU to itself, 200 Hz | on screen, a second | handed over | 99% of pictures within |
|---|---:|---:|---:|
| `instanced`, text, **copies waited for** | 71-76, 71-76, 71-83, 72-79 | 71, 72, 72, 72 | 22, 20, 22, 21 ms |
| `instanced`, text, the behaviour before | 72-76, 71-76, 71-75, 72-80 | 72, 72, 72, 72 | 20, 20, 20, 24 ms |
| `fillrate`, text, **copies waited for** | 63, 63-64, 64-67, 64-67 | 63, 63, 64, 64 | 25, 25, 25, 25 ms |
| `fillrate`, text, the behaviour before | 64-67, 64, 65-71, 64-65 | 64, 64, 65, 65 | 25, 21, 26, 22 ms |
| `instanced`, 2D canvas, **copies waited for** | 72-76, 72-79, 71-80 | 72, 72, 72 | 20, 22, 21 ms |
| `instanced`, 2D canvas, the behaviour before | 70-75, 72-78, 72-79 | 71, 72, 72 | 23, 21, 21 ms |
| `instanced`, canvas not shown, **copies waited for** | 71-77, 72-75, 72-75 | 72, 72, 73 | 23, 21, 21 ms |
| `instanced`, canvas not shown, the behaviour before | 72-78, 73, 73-74 | 72, 73, 73 | 23, 20, 20 ms |
| `instanced`, nothing repainted, **copies waited for** | 76-81, 77, 77, 75 | 77, 77, 77, 75 | 21, 19, 18, 21 ms |
| `instanced`, nothing repainted, the behaviour before | 75-82, 75-79, 75-79, 76-79 | 76, 75, 76, 76 | 22, 24, 21, 19 ms |

- **Nothing is lost either way.** Every frame handed over reaches the monitor, as evenly with the wait as without.
  `fillrate` with a 2D canvas, and without anything repainted, says the same.
- **The wait costs less than one frame in a hundred**: 71.6 frames a second against 71.9 with a line of text in
  `instanced`, and 63.7 against 64.3 in `fillrate`.
- **A page that repaints something still draws fewer frames than one that does not**: 72 a second against 76 to 77
  in `instanced`, and 64 against 68 in `fillrate`. That is the millisecond of the hand-over, which this change
  leaves where it was.

The scenes that the GPU does not limit, with a line of text repainted (the four rounds above and, for `postfx` and
`pacing`, five more, labels `pace-text-*-200hz`), the means:

| on screen / handed over | `postfx` (9 runs) | `pacing` (9 runs) | `drawcalls` (4 runs) | `uploads` (4 runs) |
|---|---:|---:|---:|---:|
| **copies waited for** | 177 / 194 | 174 / 200 | 98 / 102 | 73 / 73 |
| the behaviour before | 174 / 194 | 178 / 200 | 94 / 99 | 72 / 72 |

- **No difference shows.** The runs of one way differ from each other by far more than the two ways do: `pacing`
  put up 162 to 194 pictures a second with the wait and 149 to 197 without.
- The first four rounds alone had `pacing` at 172 against 188, which is why five more were made: those had 176
  against 170.

A page that repaints nothing came out the same in `postfx` (186 pictures a second against 192), `pacing` (195
against 196) and `drawcalls` (150 against 145). `uploads` was lower with the wait in those four rounds, 98 pictures
a second against 104, so five more were made (labels `uploads-plain-*-200hz`): those had 86 against 79. The scene
waits for its own script, which took 8 to 16 ms a frame from one run to the next, and nothing sets the two ways
apart.

### The 60 Hz monitor

Three rounds of one run each with a line of text repainted, the GPU to itself (labels `copies-text-*-60hz`). The
count on screen is of no use on this monitor, as before.

| 60 Hz, a line of text repainted | `instanced` handed over / page's fps | `fillrate` | `postfx` |
|---|---:|---:|---:|
| **copies waited for** | 60, 60, 60 / 73, 75, 74 | 60, 60, 60 / 65, 66, 66 | 60, 60, 60 / 60, 60, 60 |
| the behaviour before | 60, 60, 60 / 73, 75, 75 | 60, 60, 60 / 65, 65, 66 | 60, 60, 60 / 60, 60, 60 |

Both ways hand over 60 frames a second in every run, 99% of them within 26 to 30 ms of the one before in the two
scenes that the GPU limits and within 18 ms in `postfx`. Nothing sets the two apart. The GPU was not shared for
these.

### The check that frames are shown whole

`check-sync.ps1 -Captures 100 -From screen -Monitor DISPLAY2` passes with 512, 192 and 32 steps and `dom=1`, which
has the page change a line of its text every frame, so that every frame takes the later hand-over, and with 512
steps without it: 77 to 100 different frames in 100 pictures of the monitor, and none unfinished or mixed.

A pass says no more than it did for change 9: the run that is meant to fail passes too. This change gives the GPU
nothing sooner than before. It only has the next WebGL frame wait longer.

### Tests

The 41 page tests for WebGL and the 92 unit tests of the GPU process's core pass. All of the browser's page tests
were run with the change: 20869 pass and 142 are skipped, as before it, and none fails. No test looks at what a
monitor shows.

### What this leaves

- **A page that repaints something of its own every frame still draws about one frame in twenty fewer** than one
  that does not, where the GPU is the limit. That is the millisecond in which its frame is handed over, and the
  window manager composes in it. To get it back, the hand-over would have to be made while the GPU draws, which a
  tile does not allow. Whether swap chains for everything (`LADYBIRD_COMPOSITION_TEXTURES=off`) serve such a page
  better was not measured.
- **Nothing in the benchmark measures how long a frame takes to reach the monitor.** The half of this change that
  was taken out passed every count here and was a frame late with every picture. It was found by leaving a present
  out now and then, which the benchmark cannot do.
- **With the GPU shared, the page draws four frames in a hundred fewer** than without the wait.
- **What shared the GPU in the earlier runs is not known**, and the batch with the GPU shared has one kind of
  sharing: a second page of this browser. Another program's use of the GPU was not measured.
- **The sync check no longer fails when it should**, as before.
- As before: `drawcalls` puts about four in a hundred fewer of its frames on the monitor since change 9, `pacing`
  puts 175 to 195 pictures on the monitor of the 200 handed over, and Chrome was not measured with a repaint.

These results were measured before the change was committed. Their conditions files name the commit before it,
`3c7e574f404`, as modified. The runs of `showing-*`, `plaincheck-*`, `cand-*` and `late-*` are of builds that had
the half in them that was taken out.

### Tried and not kept: showing the frame once the GPU has the next WebGL frame

The millisecond of the second point above can be taken off the GPU's idle time: give the GPU the copies at once,
and put the calls that show the frame (the presents and the commit) off until the GPU has been given the next WebGL
frame. That was built, behind a switch, and measured in five rounds against the behaviour before this change (labels
`showing-*-200hz`: `later` is this, `unordered` is the behaviour before, and `textgpu-atonce` is what this change
kept; the switch was named `LADYBIRD_WEBGL_FRAME_SHOWING` then). Ten runs that had another window in front were set
aside, in the files named `-disturbed`, and repeated. The patch is in
[`notes/webgl-show-after-next-frame.patch`](../../notes/webgl-show-after-next-frame.patch).

**It drew more frames.** With a line of text repainted every frame, the page drew 66, 65, 65, 70 and 73 frames a
second in `instanced` where the behaviour before drew 64, 62, 61, 67 and 71, and 60, 58, 58, 64 and 66 in `fillrate`
against 57, 56, 56, 61 and 64: about four in a hundred more, in every round, and every one of them reached the
monitor.

**Every picture came about 13 ms later.** Nothing in the benchmark measures how long a frame takes to reach the
monitor, so this did not show in those rounds. It showed in a run in which every twentieth present was left out
(built in for this and taken out again; one run each, 26 presents left out in each, and the runs were not kept). The gap
that the missing picture leaves on the monitor tells when it would have come:

| `instanced` with a line of text repainted, 200 Hz | the picture would have come, after the GPU finished the frame | the frame's text came |
|---|---:|---:|
| shown before the GPU is given the next WebGL frame (kept) | 8 ms (4 to 33) | 8 ms (4 to 15) |
| shown once the GPU has the next WebGL frame | 21 ms (17 to 28) | 22 ms (12 to 26) |

The median, with the least and the most in brackets. The calls themselves were made only 1 to 2 ms later. The
window manager composes a picture on the GPU, and it gets to do that in the millisecond in which the browser has
nothing for the GPU. Given the next WebGL frame first, this GPU draws that frame before it composes: the picture
waits for a whole WebGL frame.

**In a page that repaints nothing, it lost pictures.** Such a page has its frames handed over early, except for the
two a second in which the scenes change their line of text. Each of those was shown once the GPU had the next WebGL
frame, so its picture was due a frame late, at the moment of the picture after it, and Windows showed one of the two.
An event log (built in and taken out again, its runs not kept) had no picture within 16 ms of the GPU finishing
the frame for 15 of the 16 such frames of one run, and had one 4 to 15 ms after it for each of the 18 of a run that
showed them before.
In the rounds (`showing-plain-*`, and `plaincheck-*`, which has all three ways):

| a page that repaints nothing, 200 Hz | `instanced` on screen of handed over | 99% of pictures within | `fillrate` on screen of handed over | 99% of pictures within |
|---|---:|---:|---:|---:|
| shown once the GPU has the next WebGL frame | 65-66 of 67, 65-69 of 67, 71 of 73, 73 of 75, 74 of 76, 72-73 of 75 | 30, 30, 27, 27, 26, 26 ms | 58-61 of 60, 58-63 of 60, 64-71 of 66, 66-67 of 68, 65 of 67, 65-69 of 67 | 35, 35, 31, 30, 31, 31 ms |
| shown before, copies waited for (kept) | 75-79 of 76, 75 of 75 | 23, 23 ms | 67-68 of 67, 67-75 of 67 | 23, 25 ms |
| the behaviour before | 75-79 of 76, 66-67 of 67, 67-70 of 67, 73-74 of 73, 75-76 of 76, 74-78 of 76, 75-78 of 76 | 22, 24, 23, 20, 21, 25, 22 ms | 67-71 of 68, 60 of 60, 60 of 60, 65-72 of 66, 67-76 of 68, 67-68 of 67, 67 of 67 | 22, 26, 24, 26, 22, 23, 23 ms |

Four frames in a hundred do not make up for a frame's delay on every picture, so this was not kept.

### Tried on the way, and dropped

One or two runs each, on builds between change 9 and this one. The switches named in their conditions files were
taken out again.

- **A higher GPU priority for the copies, in place of waiting for them** (labels `cand-text-*-200hz`). The queue
  that paints pages was made with `D3D12_COMMAND_QUEUE_PRIORITY_HIGH`, or the device that draws WebGL was given a
  lower GPU thread priority, or both. None of it changed what reached the monitor: 60-62, 60-70 and 58-64 pictures
  a second of 65 frames in `instanced`, against 59-62 of 64 without, and 64-66 of 65 with the wait. With priority in
  place of the wait before a WebGL frame as well (`LADYBIRD_WEBGL_FRAME_TICKS=drawingfirst`), the slowest hundredth
  of the page's frames ran at 30 to 32 a second instead of 50.
- **Presenting at once and committing later** (label `late-text-commitlater-200hz`). The monitor's picture then
  changed between 64 and 94 times a second for 65 frames handed over, and between 55 and 74 for 59. Windows told of
  more pictures than there were frames, so parts of a frame went up at different times. The same runs have the
  other ways: `late-text-nowait` is the behaviour before, `late-text-inline` is what was kept, and
  `late-text-later` is the showing put off.

## A canvas without alpha is opaque, 6 December 2026

Not a change to speed. A three.js game (r128) had its trees, houses, people and much of its ground in white or a
pale blue, the colour of the page behind the canvas, where Chrome draws them in their own colours. The game creates
its WebGL canvas the way that version of three.js does unless told otherwise, with `alpha: false`, and its meshes
write 0 into alpha, which keeps other data for them. The browser never told the GPU process what a page asked for:
every drawing buffer had alpha, and the canvas showed the page through those pixels. `getContextAttributes()` said
`alpha: false` all the while, and `ALPHA_BITS` said 8.

`scenes/alphacheck.html` draws three bands of one green, (41, 120, 61), over a page of (169, 223, 240), in a context
that it creates with `alpha: false`. What the page read back, and what a picture of the window had:

| | `ALPHA_BITS` | Wrote alpha 1 | Wrote alpha 0 | Wrote alpha 0.5 | In the window |
|---|---|---|---|---|---|
| Before (`alphacheck-before`) | 8 | 41, 120, 61, 255 | 41, 120, 61, 0 | 41, 120, 61, 127 | (41, 120, 61), (210, 255, 255), (126, 232, 181) |
| With the change (`alphacheck-after`) | 0 | 41, 120, 61, 255 | 41, 120, 61, 255 | 41, 120, 61, 255 | (41, 120, 61) three times |
| Chromium 156 (`alphacheck-chromium`) | 0 | 41, 120, 61, 255 | 41, 120, 61, 255 | 41, 120, 61, 255 | not pictured |

The window's colours before are the band's colour added to the page's, as for a premultiplied pixel that covers
nothing or half. With `LADYBIRD_WEBGL_CONTEXT_ALPHA=ignore` the build with the change gave the first row again. The
Chromium is the one inside the Claude desktop app, on the same PC and GPU. With a drawing buffer that the page asked
to keep (`alphacheck-preserve`), the two bands that were drawn once and kept from then on read the same as the row
with the change.

The game then had its models in their colours. Held at its highest quality level and at its daytime in both browsers,
and with a window of one size, the picture of the build and Chromium's agreed to within 9 in 255 at twelve
points that do not move (a tree's crown (118, 171, 99) and (118, 172, 98), a crate (239, 192, 126) and
(237, 190, 124)). Left to itself, the game lowers its quality where frames are slow, and looks paler in this browser
for that. With `LADYBIRD_WEBGL_ERROR_LOG=1`, which came two commits later, GL raised no error while the game loaded and
drew its first frames.

### The change

The page's `alpha` and `premultipliedAlpha` now reach the GPU process with the rest of what it asks of a context.
For a context without alpha, the Direct3D texture that the page draws into, and that the window server reads, is
given to ANGLE as an RGB texture (`EGL_TEXTURE_INTERNAL_FORMAT_ANGLE`). ANGLE then keeps the texture's alpha
channel at 1 through every clear, draw and copy, and tells the page that the buffer has no alpha bits, so nothing
that reads the texture needs to know. A new buffer is cleared once, since its memory starts with an alpha of 0 that
the page can never change. The drawing buffer that page tests use, a texture read back into memory, is made
without alpha in the same way.

### Tests

`Text/input/WebGL/context-alpha-false.html` reads a drawing buffer without alpha after a clear to alpha 0, after a
shader wrote 0, after a blit from a framebuffer with alpha 0, after a resize, and through `drawImage()` into a 2D
canvas, for WebGL 1 and 2, next to a buffer with alpha. `Ref/input/webgl-context-without-alpha-is-opaque.html`
puts such a canvas, cleared to a green with alpha 0, over magenta. Both run on the buffer in memory: no test here
runs on Direct3D, which is what the scene above and the game were for. The 44 page tests for WebGL and the WebGL
tests of the GPU process's core pass.

### What this leaves

- **`premultipliedAlpha: false` is not acted on.** The GPU process is told, and still composites the canvas as
  premultiplied.
- **Only Direct3D.** With IOSurface (macOS) and with Vulkan images (Linux with a GPU), a context that asked for no
  alpha still gets a buffer with it.
- **`antialias: true` still draws without multisampling**, so edges are more jagged than Chrome's.

## Web Audio that keeps up, 6 December 2026

A three.js game with synthesised sound (wind, surf, insects and music, all from oscillators, noise and filters)
played its sound in pieces, with silence between them, where Chrome plays it whole. `scenes/audiograph.html` builds
a graph of that kind and measures two things: what one second of it costs to render (`offline`), and how far the
clock of a playing context falls behind the wall clock in 8 seconds (`behind`), which is the sound that was not
rendered in time and was played as silence. All runs on DISPLAY1 with the PC at about 80% CPU, the browser started
with `--enable-autoplay`:

| | One second of the graph costs | Behind after 8 s | Longest stand of the clock |
|---|---:|---:|---:|
| Before (`audiograph-before`) | 14.85 s | 7474 ms | 50 ms |
| Before, every oscillator a sine (`audiograph-before-sine`) | 0.37 s | 442 ms | 17 ms |
| Oscillators from wavetables (`audiograph-after`) | 0.32 s | 224 ms | 17 ms |
| Chromium 156 (`audiograph-chromium`) | 0.09 s | 7 ms | 11 ms |

Before, the context rendered 0.5 of the 8 seconds. The run of Chromium is of the one inside the Claude desktop app,
whose page was hidden for part of it: its frame rates mean nothing, its audio numbers do.

### Oscillators from wavetables

An oscillator of the type square, sawtooth or triangle, or with a wave of the page's, made every sample by adding
up one sine for each partial below half the sample rate, up to 5,000 of them: 2,500 for a square of a few hertz,
such as gates the insects of the game, 44,100 times a second. Fourteen slow oscillators are what made one second of
the graph cost fifteen.

Each wave is now turned into tables once, by an inverse Fourier transform: 36 tables of 4,096 samples at 44,100 Hz
(2,048 at up to 24,000 Hz, 16,384 above 88,200 Hz), three to an octave, each with the partials that fit below half
the sample rate for the highest frequency it serves. A sample is read from the two tables nearest to the
oscillator's frequency, with a straight line between neighbouring samples and between the tables. That is how
Chromium does it, with the same sizes, and the samples now agree with Chromium's to five places (a square of 440 Hz
at a sample rate of 8,192 Hz: 0, 0.94853, 0.84723, 0.82336 in both). Before, a square reached 1.18 where
Chromium's reaches 0.99: the sum was not scaled the way the specification has it, so every such oscillator was a
fifth louder than in other browsers. The tables of the four types are shared by all oscillators of a process, and a
`PeriodicWave` keeps its own.

With `LADYBIRD_AUDIO_OSCILLATOR=additive` the build with the change measured 14.45 s and 7466 ms again.

Tests: `Text/input/WebAudio/OscillatorNode-waveforms.html` renders each type, a low and a high frequency, three
sample rates and two waves of its own, and compares peak, loudness and single samples with what Chromium 156 gave.
Three imported tests of the convolver print samples of square oscillators, and have the new ones. Seven tests in
Rust build tables and compare them with the sums they stand for. The 116 page tests for Web Audio pass.

What is left of `behind`, 224 ms, is not the cost of the graph: with sines only it was there before as well.

### The thread that makes the sound comes round in time

The sound of a page is made by one thread of its process, the pump, which tops up a ring of 60 ms that the audio
process plays from, and is meant to come round every 15 ms. `LADYBIRD_AUDIO_LOG=1` has it print once a second what it
did, and the audio process counts the silence it played for want of sound in the ring. Three seconds of the scene,
before:

```
Audio pump: 1007 ms, 30 rounds at most 46.2 ms apart, waits 14.9 ms late at most, 990 ms of sound made in 398 ms (22.7 ms at most), ring down to 10.0 ms, 20.0 ms played as silence
Audio pump: 1030 ms, 29 rounds at most 46.3 ms apart, waits 14.3 ms late at most, 990 ms of sound made in 425 ms (22.7 ms at most), ring down to 10.0 ms, 50.0 ms played as silence
Audio pump: 1036 ms, 21 rounds at most 76.5 ms apart, waits 15.0 ms late at most, 840 ms of sound made in 565 ms (60.0 ms at most), ring down to 10.0 ms, 190.0 ms played as silence
```

The pump waited for 15 ms after each round, with a timeout. Windows ends a timeout on the next tick of its timer,
and the ticks of a process that asked for nothing else are 15.6 ms apart: the waits lasted up to 30 ms. With the 12
to 25 ms that a round took to make the sound for the time since the last one, the rounds were 30 to 45 ms apart, the
ring was down to 10 ms when the pump came round, and it ran out while the pump made the sound to refill it.

Rounds are now due 15 ms apart however long each took, and the process asks Windows for ticks of 1 ms
(`timeBeginPeriod`) while one of its streams wants sound, as the thread that plays the sound in the audio process
already did. After:

```
Audio pump: 1004 ms, 67 rounds at most 16.3 ms apart, waits 1.6 ms late at most, 1000 ms of sound made in 505 ms (13.8 ms at most), ring down to 40.0 ms, 0.0 ms played as silence
Audio pump: 1006 ms, 67 rounds at most 16.2 ms apart, waits 1.9 ms late at most, 1010 ms of sound made in 480 ms (15.0 ms at most), ring down to 40.0 ms, 0.0 ms played as silence
Audio pump: 1002 ms, 63 rounds at most 24.8 ms apart, waits 1.2 ms late at most, 1010 ms of sound made in 722 ms (23.3 ms at most), ring down to 40.0 ms, 0.0 ms played as silence
```

| | One second of the graph costs | Behind after 8 s | Longest stand of the clock | Silence played |
|---|---:|---:|---:|---:|
| Oscillators from wavetables (`audiograph-after`) | 0.32 s | 224 ms | 17 ms | 10 to 190 ms a second |
| Rounds in time (`audiograph-paced`) | 0.29 s | 4 ms | 0 ms | none in 10 s |
| Chromium 156 (`audiograph-chromium`) | 0.09 s | 7 ms | 11 ms | |

With `LADYBIRD_AUDIO_PUMP_WAIT=coarse` the build with the change was 160 ms behind after 8 s and played 10 to 30 ms
of silence in most seconds.

The sound of a second takes the pump about half a second to make, on a PC whose other programs keep it at 80%:
more than the 0.3 s that the same graph takes offline.

Tests: `TestLibAudio` has when rounds are due (after a short round, a long one, and one that something woke the pump
for), the lines of the log, and the count of silence as the page's side of a ring sees it; `TestAudioServer` has that
the mixer counts what a playing stream lacks.

### The thread that makes the sound runs ahead of ordinary threads

The pump ran at the priority of every other thread. On a PC whose processors all have work, it waited its turn like
the rest. `load.py` keeps every logical processor busy (32 here) at normal priority; with it running, 15 seconds of
the scene:

| | Silence played | Rounds at most apart | A wait at most late | A second of sound made in | Behind after 12 s |
|---|---:|---:|---:|---:|---:|
| At normal priority (`audiograph-load-noprio`) | 1230 ms | 108.6 ms | 27.4 ms | 757 ms (at most 864) | 959 ms |
| As a "Pro Audio" task (`audiograph-load-prio`) | none | 20.9 ms | 1.9 ms | 492 ms (at most 573) | -2 ms |

The pump now joins the "Pro Audio" task of Windows' Multimedia Class Scheduler Service, as the thread that plays the
sound in the audio process does. The service runs such a thread ahead of ordinary ones, and takes the priority away
for a while from one that uses a processor without pause, so a page whose sound costs more to make than it lasts
cannot hold a processor with it. Where the service refuses the thread, it gets the highest priority of its process
instead. `LADYBIRD_THREAD_PRIORITIES=off` is the first row. Without `load.py` the two measured alike, with no
silence either way.

### Filters that have nothing to do

Over 90 seconds the scene got worse. The time that the pump needed for a second of sound, as the mean and the most
of each ten seconds in turn, and the silence played in all:

| | 0 to 10 s | 10 to 20 | 20 to 30 | 30 to 40 | 40 to 50 | 50 to 60 | 60 to 70 | 70 to 80 | 80 to 90 | Silence | Behind at the end |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Before (`audiograph-90s-run`) | 421, 481 | 525, 580 | 652, 740 | 849, 969 | 967, 996 | 545, 983 | 561, 631 | 494, 564 | 516, 632 | 830 ms | 832 ms |
| Filters at rest skipped (`audiograph-90s-rest`) | 388, 417 | 417, 507 | 531, 574 | 529, 618 | 575, 655 | 454, 624 | 454, 485 | 422, 454 | 499, 612 | none | 2 ms |

The scene plays eight notes a second, each through a low-pass filter, a gain and a panner of its own, and leaves
those connected when the note is over, as pages do. The graph works out every node in every block of 128 samples.
A gain or a panner with silence coming in puts out silence at once, but a filter worked out its four parameters,
its coefficients and 128 samples each time, on and on: after 50 seconds, 400 such filters cost as much as everything
that was sounding, until the garbage collector took the nodes away and it began again.

A `BiquadFilterNode` whose input is silent and which has nothing left in it (less than 1e-60 in either of the two
outputs it remembers, where the smallest sample there is is 1.4e-45) now puts out silence without being worked
out. What is left of the rise is the gains, the panners, and the adding up of hundreds of silent inputs.

Tests: `Text/input/WebAudio/BiquadFilterNode-after-silence.html` has a filter answer a burst after two seconds of
silence as one that never had any, also when its frequency changed in the silence, and add a burst that comes at
once to what is left in it; the test passes with `LADYBIRD_AUDIO_FILTERS_AT_REST=run` as well, which is the point. A
test in Rust renders two bursts through a filter that rests and one that does not, and has the same samples from
both, with 200 to 400 blocks not worked out. The 117 page tests for Web Audio pass.

### The game

The three.js game that this began with was then played for 99 seconds in the build, its output turned down by a
script: after the first second, which has the 32 ms before the first sound is made, the log has no silence, rounds
at most 16 to 22 ms apart, and a second of sound made in 430 to 580 ms; the clock of its context was never behind
the wall clock, and never stood still for more than 10 ms. In 50 seconds the game made 1,626 oscillators, 2,056
gains, 408 buffer sources, 284 filters and one convolver.

### What this leaves

- **A second of sound still takes about half a second to make** for such a graph, which leaves less than half of
  one processor to spare. Most of it is the convolver: with `ir=0` the scene's second takes 0.09 s offline and 110
  to 150 ms played. The convolver multiplies every block of 128 samples with each of the 965 blocks of a 2.8 second
  impulse; Chromium's works in blocks that grow along the impulse.
- **The context's sample rate is 44,100 Hz whatever the device plays**, and its sound is stretched to the device's
  rate with a straight line between samples.
- **`baseLatency` and `outputLatency` are 0.**

## A video's frames in step with the display, 6 December 2026

A video of 60 frames a second on a display of 60 Hz has one frame for each tick of the display. Played in the
browser it was smooth at one time and choppy at another, and which of the two was settled when it began to play.
`scenes/videocadence.html` plays a clip of which every frame is different and has the browser tell it of each frame
that goes on show (`requestVideoFrameCallback`): where the callbacks pass a frame over, that frame was never shown
and the one before it stayed for two ticks. With `sweep=9` the scene starts the clip nine times in a run, each time
2 ms later after a tick than the time before, so that one run has starts all over the 16.7 ms between two ticks.
`LADYBIRD_VIDEO_LOG=1` has the Compositor print once a second what it did with each video.

The clips are 1280x720 in VP9: one without sound, where the browser's own clock sets the pace, and the same with a
tone, where the clock of the sound device does. DISPLAY1 has 60 Hz and DISPLAY2 200 Hz; the PC was at 70 to 85% CPU
with other work, and the browser was started with `--enable-autoplay`.

Each start of a sweep shows about 104 frames (`videocadence-*-60hz-sweep`, `-sweep-sound`):

| 60 Hz, nine starts a run | Starts | Starts that left frames out | Frames left out at those |
|---|---:|---:|---|
| Before, no sound | 36 | 9 | 1, 1, 2, 10, 15, 16, 32, 34, 34 |
| Before, with sound | 36 | 4 | 1, 13, 16, 28 |
| After, no sound | 36 | 0 | |
| After, with sound | 36 | 0 | |
| After, `LADYBIRD_VIDEO_FRAME_SELECTION=now`, no sound | 18 | 1 | 34 |
| After, `LADYBIRD_VIDEO_FRAME_SELECTION=now`, with sound | 18 | 1 | 31 |

Runs of one start and 15 seconds, which is 900 frames (`videocadence-*-60hz`, `-200hz`, and `-sound`):

| One start a run | Runs | Runs that left frames out | Frames left out in those |
|---|---:|---:|---|
| Before, 60 Hz, no sound | 12 | 1 | 3 |
| Before, 60 Hz, with sound | 12 | 3 | 2, 47, 154 |
| After, 60 Hz, no sound | 4 | 0 | |
| After, 60 Hz, with sound | 4 | 0 | |
| Before, 200 Hz, both clips | 8 | 0 | |
| After, 200 Hz, both clips | 8 | 0 | |

About one start in six went wrong before, and a start that went wrong stayed wrong: the run that left out 154 of 900
frames showed 50 pictures a second for all of its 15 seconds. `getVideoPlaybackQuality()` reported no dropped frame
in any run.

### A frame a hair short of its time

The Compositor shows a video through a sink that is asked, at every update, which frame is due, and the answer was
the newest frame whose time had come at the moment of asking. A second of a start that went wrong, in the log:

```
Video 1: 1001 ms, 121 updates at most 17.1 ms apart, 60 of them ticks of its display that came at most 0.6 ms late, 41 frames shown 3.1 to 33.6 ms apart and 0.0 to 16.6 ms after they were due, 19 never shown, 0 updates in want of a frame, the video's time went 1001 ms on, by 0.0 to 0.0 ms more than the clock between updates
```

The ticks came on time and the decoder had every frame ready. The frames went on show anything from 0.0 to 16.6 ms
after their time: their times fell right on the moments of the updates. The times of the frames in a WebM file are
whole milliseconds (16, 33, 50 where the frames are 16.67 ms apart), the updates come where the timer of the ticks
puts them, and the clock of a sound device, which a video with sound goes by, jumps by a millisecond or two from one
update to the next. So one update found a frame a fraction of a millisecond short of its time and kept the one
before it, which then stayed for two ticks; the update at the next tick found two frames due, took the later and
never showed the other. Where the frames' times fell a few milliseconds away from the updates, nothing of the kind
happened, and that is most starts.

There were also twice as many updates as ticks of the video's display: every tick that the Compositor gets, for
whichever display, updates every sink, and each update chose a frame for the moment it ran at.

### The change

Only a tick of the display that shows the video chooses frames now, and it chooses them for the time at which what
it paints reaches the screen: the time of the tick plus one interval, which does not move when the tick itself comes
a millisecond late. Updates between two ticks choose for the same time as the tick before them, so they can bring a
frame that the decoder had not ready, and no other.

A frame is then due when it is late by a certain time, and that time is not always zero (`VideoFramePace`). Every
frame that is taken says how late it was, and from that its phase: its lateness counted from the tick before. Once
twelve frames were taken, the time is put where the phases of the last 48 frames leave the most room, anywhere from
half a tick before a frame's time to half a tick after it. Frames whose times fall on the ticks are then due half a
tick away from their times, where a millisecond either way changes nothing. The time is chosen anew only when the
phases come within an eighth of a tick of it and another place has an eighth of a tick more room, and then the place
that changes the tick of the fewest frames is taken. A video that pauses, seeks, changes its speed or moves to a
display with other ticks begins anew, with frames due at their own times.

The same second of a start whose frames fall on the ticks, after:

```
Video 1: 1015 ms, 121 updates at most 15.4 ms apart, 61 of them ticks of its display that came at most 0.8 ms late, 61 frames shown 16.1 to 17.2 ms apart and -0.2 to 0.5 ms after they were due, 0 never shown, 0 updates in want of a frame, the video's time went 1017 ms on, by -2.8 to 3.0 ms more than the clock between updates
```

### Other frame rates

Runs of 20 seconds on the 60 Hz monitor, with every callback's time kept (`series=1`):

| Clip | Frames | How long they stayed |
|---|---:|---|
| 30 frames a second (`videocadence-after-60hz-30fps`) | 601 | every one for two ticks |
| 59.94 frames a second (`-5994fps`) | 1201 | 1200 for one tick and one for two: the display has 60 ticks for 59.94 frames |
| 24 frames a second, with sound (`-24fps`) | 480 | 240 for three ticks and 240 for two, in turn all the way |

A film has two phases half a tick apart, and its frames are due between the two. Over 27 starts of the film clip
(`videocadence-*-60hz-sweep-24fps`, 24 frames measured after each), the page saw the turns of three and two ticks
broken in 6 starts with the old choice and in 1 with the new. In that one, the first of a run, the log has every
frame taken 1.2 to 11.6 ms after its time, which is the film's two phases and no frame a tick off: the frames went
on show in turns, and it was the page's callbacks that came unevenly while the browser was starting.

A model of the choice (a script, not in the repository), with a clock that jumps by a millisecond, has the same:
rates that fit the display (60, 30 and 24 on 60 Hz, 60 and 30 on 180 Hz, 60 on 240 Hz, 24 on 144 Hz) show every
frame for its number of ticks at every start, where the old choice had up to a third of them a tick off, and 59.94
on 60 Hz repeats one frame every 16.7 seconds and no more. Rates that do not fit (25 or 50 on 60 Hz, 60 or 30 on
144 Hz) have phases all over the tick and no room anywhere: their frames stay due at their own times, and come as
unevenly as before.

### What reaches the monitor

With `-OnScreen` a run also records when the picture on the monitor changed, to within one pass of the window
manager, which is 5 ms. On the 60 Hz monitor it changed 59.9 to 60.1 times a second in every run that left no frame
out, before and after. Four runs of the old choice and four of the new, taken in turn so that the PC was as busy for
the one as for the other (`videocadence-ab-now-60hz`, `videocadence-ab-new-60hz`), have 99% of the changes at most
23.4 to 25.1 ms apart with the old choice and 23.2 to 24.5 ms with the new, and the longest 27 to 33 ms and 27 to 31
ms: the new choice changes which frame a tick shows, not when a tick's picture gets to the screen. The old choice
left one frame out in one of its four runs.

### Frames that were never shown count as dropped

A page asks `getVideoPlaybackQuality()` how many frames a video dropped, and a video site goes by the answer when it
chooses a size and a frame rate. The sink counted the frames that an update passed over as presented, wherever the
update ended at a frame that was on time: the runs above that left out a sixth of their frames reported none
dropped. Now, of the frames that one update takes, the one it ends at is presented and the others are dropped, as
long as a display shows the video. A video that nothing shows passes over most of its frames and loses none that
anyone would have seen: there, and at the first tick after such a time, the count is as it was.

The clip at twice its speed (`rate=2`) has two frames for each tick of the 60 Hz monitor, so every other frame can
never be shown. Two runs of 12 seconds each way:

| | Frames the page saw passed over | `droppedVideoFrames` | `totalVideoFrames` | `presentedFrames` went up by |
|---|---:|---:|---:|---:|
| Counted as before (`videocadence-dropped-upstream-60hz-rate2`) | 719, 720 | 0, 0 | 1440, 1445 | 1438, 1445 |
| After (`videocadence-dropped-60hz-rate2`) | 720, 720 | 721, 721 | 1444, 1445 | 723, 724 |

With the old choice of frames switched back on, three sweeps left out 23, 38 and 28 frames, and the page was told
of 5, 27 and 17 (`videocadence-dropped-now-60hz-sweep`): the old choice also shows frames between two ticks, and a
frame that went on show 2 ms before the tick that replaced it counts as presented, though no screen had it. The
choice for the ticks takes a frame between two ticks only where the decoder had it too late for its tick.
`LADYBIRD_VIDEO_DROPPED_COUNT=upstream` counts as before.

### Heavier clips, and a video site

Whether the decoder keeps up is another question than which frame a tick takes, so the scene also played clips
that cost as much to decode as a video site's: test patterns with noise all over the picture, with sound, two runs
of 15 seconds each on the 60 Hz monitor with the PC at 65 to 90% CPU.

| Clip | Frames | Left out | Reported dropped | Updates in want of a frame |
|---|---:|---:|---:|---:|
| 1920x1080 at 60, VP9 at 6 Mbit/s (`videocadence-detail-1080p60-vp9`) | 902, 902 | 0 | 0 | 0 |
| 1920x1080 at 60, H.264 (`videocadence-detail-1080p60-h264`) | 902, 902 | 0 | 0 | 0 |
| 2560x1440 at 60, VP9 at 12 Mbit/s (`videocadence-detail-1440p60-vp9`) | 900, 902 | 0 | 0 | 0 |

Decoding on the processor keeps up at these sizes on this PC: the frames that were lost were lost in the choice,
not in the decoder.

A film of 60 frames a second, embedded from YouTube and muted, then played for 68 seconds in a window of 1920x1040
on the 60 Hz monitor, not signed in. The log has 4,099 frames shown and one never shown, in the first second. In
every second after it, 60 or 61 frames went on show 15.3 to 18.1 ms apart, each 13.9 to 16.1 ms after its time,
with no update in want of a frame, while the clock of the sound device jumped by up to 10 ms from one update to the
next.

A run of 90 seconds (`videocadence-long-60hz`) has the same in every second but three: the clip is 30 seconds long
and plays in a loop, and each time it begins again the time of three frames passes without a new one.

### Tests

`TestVideoFramePace` (12 tests) gives the pace frames at phases on, before, after and between the ticks, a film, a
clock that is slower or faster than the display, frames all over the tick, and a single frame at an odd time.
`TestDisplayingVideoSink` has 12 new tests that play a video on a display through the sink, with a clock that jumps
and ticks that come late: 60 frames a second on 60 Hz at offsets all over the tick, and the old choice with the
same input, which shows frames twice and leaves frames out; a video at half and at a third of the display's rate;
60 on 200 Hz; a video a little slower and a little faster than the display; ticks that do not come; an update
between two ticks; a frame that the decoder has too late; and a seek. The 34 tests that the sink had pass unchanged:
a sink chooses at each update unless it is told otherwise, and the Compositor tells it.
Seven more tests are of the count: a video at twice the rate of its display, the same counted as before, a video in
step with its display, the old choice, ticks that do not come, a video that nothing shows, and one that comes back
into sight.

### What this leaves

- **The ticks are a timer's, not the display's.** Which frame a tick takes is settled against the timer, and that is
  what the change makes even. Where the timer's tick falls against the display's own refresh is not known, and
  wanders. In the run of 90 seconds, away from the clip's loops, the picture on the monitor changed more than 27 ms
  after the change before it six times, and twice within 8 ms seven times: now and then a frame is on the screen for
  two refreshes, or for none.
- **A tick that comes more than a frame late still loses a frame.** Under load the log has seconds with updates 40
  ms apart and one frame never shown.
- **Rates that do not fit the display** are as before.
- **A video that plays in a loop** stands for 50 ms where it begins again.

## A wait for the GPU that goes on until its own frame is done, 6 December 2026

Changes 7, 8 and 10 have the GPU process wait for the GPU before it gives the GPU a page's next WebGL frame: for the
frame that is on its way to the window, and for the copies that show it. Each wait asks the GPU's queue to set an
event once the queue has reached a mark, and waits for the event for 100 ms at most. All waits share the one event.

A wait that gives up leaves its request behind. The event is set when the queue reaches that mark after all, and it
ended whichever wait went on by then, although that wait was for a later mark. That wait left its own request behind
in turn, for the wait after it. So from the first wait that gave up, a wait ended as soon as the frame before its
own was done, which was before the wait began as a rule: the GPU process waited for nothing, for every page it
showed from then on. It came right again only where the queue reached two marks at once.

A wait gives up where the GPU takes more than 100 ms over one frame, and the first frame of a heavy WebGL page can
take that long.

### How it was found

`instanced` (2,000,000 boxes) on the 60 Hz monitor ran at one of two rates, with nothing between them. These are
runs of several scenes in one start of the browser, on a quiet PC (the window manager at 185 passes a second or
more, the browser's window in front), with the build of the next section's change and without this one:

| Runs | Frames shown a second |
|---|---|
| the suite, two rounds, run twice | 60.06, **48.52**, 60.12, **48.36** |
| four scenes, 6 runs | **49.10**, 59.91, 60.02, **48.83**, 59.96, 59.99 |
| four scenes with every step written down (below), 3 runs | 60.01, **46.92**, 59.91 |
| four scenes with the browser's log kept, 11 runs | 59.81 to 60.07 |
| the suite with the old timer (`LADYBIRD_VSYNC_SOURCE=timer`), 4 runs | 60.01, 59.99, 59.90, 59.87 |

A slow run was slow from the scene's first frame to its last, at 20.3 to 21.1 ms a frame against 14.9 to 15.8, and
the next start of the browser was as likely to be fast as any other.

Ten starts were then run with every step of the GPU process written down with its time. Seven of them had another
window in front for part of the time (all but the third to fifth), so their rates count for less. The first wait
of a start is for the scene's first frame:

| Start | The first wait | The wait that gave up | Waits after it that ended within 0.5 ms | Frames shown a second | A frame of the page |
|---|---|---|---|---|---|
| 1 | 79.5 ms | the second | 0 of 666 | 57.91 | 16.5 ms |
| 2 | 85.6 ms | none | | 59.67 | 16.1 ms |
| 3 | 89.3 ms | none | | 60.01 | 15.4 ms |
| 4 | 101.5 ms | the first | 550 of 550 | **46.92** | 21.1 ms |
| 5 | 80.0 ms | none | | 59.91 | 15.6 ms |
| 6 | 94.7 ms | none | | 57.82 | 17.2 ms |
| 7 | 66.2 ms | none | | 55.32 | 17.9 ms |
| 8 | 52.6 ms | none | | 56.03 | 17.9 ms |
| 9 | 94.3 ms | the second | 711 of 714 | 58.91 | 16.6 ms |
| 10 | 101.9 ms | the first | 528 of 528 | **45.70** | 21.8 ms |

- **The two starts whose first wait gave up are the two slow ones.** Every wait after it ended at once. Each frame
  was then given to the GPU with the frame before it still in flight, the page's next WebGL frame reached the GPU
  while the one before was being drawn, and a frame took a third longer for all of the scene's ten seconds. The GPU
  did the same drawing as in the other starts. In start 10, 1 frame of 529 could be handed over early as change 10
  has it, against 622 to 660 of 644 to 684 in starts 6 to 8.
- **Waits that end at once do not always cost frames.** In start 9 the second wait gave up, 711 of the 714 after it
  ended at once, 6 frames of 716 could be handed over early, and the scene still ran at 59 frames a second. What
  made the difference between that start and the two slow ones is not known. In start 1 the waits were right again
  from the next one on: the queue had reached both marks at once.
- **No start without a wait that gave up fell to the slow rate**: the six ran at 55 to 60 frames a second, the
  lowest of them with another window in front.
- **Whether the first wait gives up is a matter of a few milliseconds.** The scene's first frame took the GPU 53 to
  102 ms in the ten starts.

Two things about the first table are not explained. None of the 11 runs that kept the browser's log was slow,
against 5 of the 13 that did not keep it. And the four runs with the old timer were all fast: that is too few to
say that the timer kept the first wait under its 100 ms more often than the new ticks do, and the waits are older
than the ticks. Change 8's section has `fillrate` lose its 60 in two runs of four, with the timer; `fillrate` comes
after `instanced` in the same start of the browser, so that may have been this. It was not looked into.

### The change

A wait now goes on until its own mark is reached or its time is up: an event that was set for another mark is
passed over. `LADYBIRD_GPU_MARK_WAIT=first` has the first setting of the event end the wait again.

`TestWaitForMark.cpp` (9 tests) has a queue that reaches each mark at a time the test names, with the shared event
and a clock that only the waits move: a wait ends at its own mark with one request of a wait before it still to
come, with the event already set, and with both marks reached together; requests for other marks do not make a
wait longer than its time; and with the first setting ending the wait, every wait after one that gave up ends at
the mark before its own, which is how it was. `TestDirect3DContext.cpp` (2 tests, Windows) does the same with a
queue of the graphics processor of this PC, held back by a fence that the test signals: a wait of 20 ms gives up,
and each of the four waits after it ends 60 ms later, when its own mark is reached. With
`LADYBIRD_GPU_MARK_WAIT=first` all four end at once with their marks not reached, and the test fails. On a PC
with no adapter that Direct3D 12 takes, that test has nothing to wait for and passes.

### What the waits do now

`instanced` with 4,000,000 boxes has a first frame that takes the GPU more than 100 ms in about every other start.
Six starts of it were run with every step written down, three with the change and three with
`LADYBIRD_GPU_MARK_WAIT=first`, in turns. The first wait gave up in three of the six:

| | The first wait | Waits after it | Reached their marks | Ended within 0.5 ms, mark not reached | Frames that could be handed over early |
|---|---|---|---|---|---|
| `LADYBIRD_GPU_MARK_WAIT=first`, second start | gave up at 110.2 ms | 303 | 0 | 292 | 4 of 305 |
| **the change**, first start | gave up at 101.6 ms | 275 | 275 | 0 | 258 of 278 |
| **the change**, second start | gave up at 109.9 ms | 306 | 306 | 0 | 298 of 320 |

With the change, the waits after the one that gave up took 31 and 29 ms at the median, most of the 35 and 33 ms
that a frame of that scene took. The three starts in which no wait gave up (the first wait took 61 to 97 ms) had
298 to 334 frames that could be handed over early, with either setting.

The PC was in use during these six starts (the window manager made 17 to 24 passes a second), so their rates say
nothing: a frame of the page took 32 to 36 ms in all six.

### A scene whose every frame takes more than 100 ms

`fillrate` with 256 steps a pixel takes this GPU 130 ms a frame, so every wait for a frame of it gives up, with
either setting. Three runs of ten seconds with each, in turns. The PC was in use (the window manager made 63 to 85
passes a second), but the GPU is what bounds this scene, and the three runs of each agree:

| | Frames drawn a second | Frames handed to Windows a second | 99% of hand-overs within | Slowest hundredth of the page's frames |
|---|---|---|---|---|
| `LADYBIRD_GPU_MARK_WAIT=first` | 7.58, 7.57, 7.58 | 7.38, 7.47, 7.38 | 231, 233, 233 ms | 6.06, 5.93, 6.12 a second |
| **the change** | 7.54, 7.51, 7.51 | 7.54, 7.51, 7.51 | 135, 136, 136 ms | 7.38, 7.27, 7.29 a second |

With the change every frame that the page draws is handed over, 133 ms after the one before it. The old way, one
or two of the 77 frames of a run were never handed over, and the frame before stayed for 232 ms. The page draws
under a hundredth fewer frames with the change.

### What this leaves

- **The rates are still owed.** That `instanced` no longer falls to 47 frames a second with the change has to be
  counted on a quiet PC, in runs that take turns with `LADYBIRD_GPU_MARK_WAIT=first`. The PC has been in use since
  the hour the cause was found, and no rate of a scene that depends on the window manager can be trusted since
  then. What is shown until then: the waits wait, in the tests and in the starts above; both slow starts that were
  looked at step by step had their waits ending at once from the scene's first frame; and a scene of 130 ms a
  frame has all its frames shown.
- **A frame of more than 100 ms is still not waited for to its end.** The wait gives up as before, and the next
  frame goes to the GPU with that one in flight. The frames after it wait again.
- **Why two WebGL frames on the GPU at a time took a third longer in two starts and nothing longer in a third** is
  not known.

## The ticks of a display follow its refreshes, 6 December 2026

The section on a video's frames in step with the display ends with what it left: the ticks were a timer's, and where
they fell against the monitor's own refreshes was not known. This one measures what that cost, and what the change
does about it. The monitor is the one of 60 Hz (1920x1080; 60.0017 refreshes a second by its vertical blanks), beside
monitors of 200, 180 and 144 Hz; the PC was at 65 to 99% of its processors throughout.

### What each refresh showed

The times at which the picture on the monitor changes (`-OnScreen`) cannot tell whether a refresh showed one frame,
two or none: they are the times at which Windows' window manager put the picture together, not the refreshes. Windows
11 tells what its window manager did with every frame it made (`DCompositionGetStatistics`): when the frame began,
and at which refresh of each monitor it was shown. `refreshes.py` logs that beside the monitor's blanks and the
changes of its picture, and counts for every refresh how many changes it showed (see the bench README). On this PC:

- The window manager makes a frame every 5.000 ms, by the clock of the monitor of 200 Hz, for all four monitors.
- Each refresh of the monitor of 60 Hz is handed one of those frames: the one that began 8.0, 9.7 or 11.4 ms before
  it, the three in turn (16.67 ms is three and a third of its frames, so the three are 1.67 ms apart). From one run
  to the next the three move together by some tenths of a millisecond: 7.7, 9.3 and 11.0 ms in another run.
- A picture of a window that is ready before that frame begins is shown by that refresh, and one that is ready after
  by the next. So a window whose pictures are ready about then, every 16.67 ms, is in time with one of the three and
  late with another: the monitor shows two of its pictures in one refresh and none in the next.
- Now and then the window manager hands the monitor no frame for a refresh at all (4 to 71 times in 50 seconds, more
  when the PC is busier). The refreshes around those show none or two pictures of any window, whatever the window
  does. The counts below leave them out: a refresh counts as the browser's own when no refresh within two of it was
  left out.

### What the timer's ticks did

The clip of 60 frames a second (`cadence-720p60-sound`) played for eleven minutes with the timer's ticks
(`LADYBIRD_VSYNC_SOURCE=timer`, which is how the build before was). The timer counts 60.000 ticks a second and the
monitor refreshes 60.0017 times, so the ticks pass through every place between two refreshes once in ten minutes. Of
39,602 refreshes the window manager left out 483, and 770 beside those showed none or two frames. Of the others, 389
showed none or two frames, and all but 9 of those came in one stretch of some 200 seconds, 14 to 68 in every 20
seconds of it (up to 3.4 a second): the stretch in which the pictures were put together at 0.67 to 0.95 of the time
between two blanks. For the rest of the ten minutes every refresh showed one frame. That is the video that is smooth
at one time and uneven at another, with nothing else changed.

### The change

A thread for each monitor that shows a page waits for its vertical blanks (`IDXGIOutput::WaitForVBlank`), ahead of
ordinary threads, and a line is drawn through the last 64 of them, without those that the thread heard late: that
gives the time of a refresh and the time between two. The UI tells the compositor which monitor a window is on. The
ticks are still a timer's, which the WebGL pacing relies on, but every tick is moved to its place against the
refreshes.

That place is not the refresh itself. Ticks at the refreshes (`LADYBIRD_VSYNC_SOURCE=refresh`) were tried first: a
frame of the clip is drawn in full 3 to 5 ms after its tick, and on this PC that is close to when the window manager
begins its frames. In the morning it stood just clear of them (4 refreshes of the browser's own with none or two
frames in 300 seconds), and in the afternoon it did not (the table below): the stretch that goes wrong lay at 0.67
to 0.95 of the time between two blanks in the morning and at about 0.5 to 0.9 in the afternoon.

So the compositor reads the window manager's account itself, every 30 ms: how long before each refresh the frame
that it showed began. Of the last 128 it takes the shortest and the longest of the middle half (the quarter at either
end is left out: frames that the window manager made late, and refreshes that it left out). A frame is to be drawn in
full half way between the latest that the frame of one refresh begins and the earliest that the frame of the next one
does, and the ticks come before that by as long as frames took of late from their tick until the GPU had drawn them
(the middle one of the last 32, and no more than half the time between two refreshes: a page that takes longer than
that has no place that is right, and is not to pull the ticks about). From a log:

```
Display 0x000000000001007b: 60.0032 refreshes a second, and its ticks follow them
Display 0x000000000001007b: the window manager begins the frame of a refresh 7.62 to 10.33 ms before it
Ticks of a display come -0.65 ms after its refreshes: a frame is to be done -0.65 ms after a refresh, and takes 0.00 ms from its tick
Ticks of a display come -4.52 ms after its refreshes: a frame is to be done -0.62 ms after a refresh, and takes 3.90 ms from its tick
```

The ticks stay where they are until their place is more than 1.5 ms away (a quarter of the time between two
refreshes where that is less), and then move no more often than once a second. A first build of the change had
neither bound: it took the shortest and longest of the last 64 frames without the tenth at either end, and moved the
ticks whenever their place was a sixteenth of a refresh away. On the monitor of 60 Hz that did what the second table
below shows of it. On the one of 200 Hz the place it worked out wandered by 2 ms and more, and the times between a
page's animation frames were less even for it (the 1% low of the pacing scene 191 and 171 frames a second in two
runs, against 200 and 199 with the timer); a scene that the GPU takes 15 ms for had its ticks moved every second or
two. The bounds alone still had the ticks move six to nine times in a run of 18 seconds on that monitor, since the
place went on wandering (1% low 182 to 191 in three runs); the middle half of 128 frames holds it. Now the ticks are
placed once when the display is first heard of and once more when it is known how long frames take, and then mostly
stay: two placements in each run of a clip but one, which had three, and two to four in a run on the monitor of
200 Hz.

Where Windows gives no such account (Windows 10), the ticks come at the refreshes. A monitor whose blanks are not
heard keeps the timer's ticks as they were, and so does Linux.

### Before and after

Runs of 62 seconds, of which 50 are logged, taken in turn so that the PC and the window manager were the same for
each: the refreshes with none or two frames that were the browser's own, of 3000 in each run.

| Clip | Ticks | Run 1 | Run 2 | Run 3 | In 150 s |
|---|---|---:|---:|---:|---:|
| `cadence-720p60-sound` | The timer's | 111 | 25 | 4 | 140 |
| | Following the display | 0 | 0 | 0 | 0 |
| `detail-1080p60` | At the refreshes | 7 | 10 | 6 | 23 |
| | Following the display | 0 | 1 | 0 | 1 |

The timer's runs are as its ticks happened to lie: few in a run that lay in the good stretch, 111 in one that lay
in the bad one. In the six runs with the ticks following the display the pictures were put together at 0.21 to
0.29 of the time between two blanks, as far from the stretch that goes wrong as they can be, and one refresh of
18,002 showed none or two frames. In the same six runs the window manager left out 74 refreshes, and 124 beside
those showed none or two frames: what is left of the unevenness on this monitor is the window manager's.

The first build of the change, measured the same way in four runs of each a few hours before:

| Clip | Ticks | Run 1 | Run 2 | Run 3 | Run 4 | In 200 s |
|---|---|---:|---:|---:|---:|---:|
| `cadence-720p60-sound` | The timer's | 59 | 0 | 35 | 91 | 185 |
| | At the refreshes | 27 | 34 | 27 | 15 | 103 |
| | Following the display, first build | 2 | 0 | 2 | 0 | 4 |
| `detail-1080p60` | At the refreshes | 22 | 9 | 9 | 31 | 71 |
| | Following the display, first build | 1 | 0 | 1 | 0 | 2 |

Twelve more runs of the timer earlier in the day had 1, 24, 87, 56, 0, 0, 53 and 148 with the smaller clip and 0,
58, 110 and 0 with the larger. Ticks at the refreshes are steady, and steadily a little wrong on this PC.

### WebGL

The pacing of WebGL frames (changes 7 to 10) goes by the ticks, so the suite was run with the timer's ticks and
with the ticks following the display, on the monitors of 60 and 200 Hz, two rounds of each taken in turn
(`ticks-timer-60hz`, `ticks-follow-60hz`, `ticks-timer-200hz`, `ticks-follow-200hz`; the processors at 55 to 88%,
the window manager at 197 to 200 passes a second). Frames handed to Windows a second, both rounds:

| Scene | 60 Hz, the timer's | 60 Hz, following | 200 Hz, the timer's | 200 Hz, following |
|---|---|---|---|---|
| `pacing` | 60.00, 60.00 | 60.00, 60.00 | 199.80, 199.90 | 199.91, 199.81 |
| `drawcalls` | 60.00, 60.00 | 60.00, 60.00 | 128.03, 139.83 | 139.72, 136.15 |
| `batched` | 60.00, 60.00 | 60.00, 60.00 | 191.20, 191.79 | 190.17, 193.88 |
| `instanced` | 59.90, 59.87 | 60.12, **48.36** | 63.83, 62.85 | 64.03, 64.05 |
| `fillrate` | 54.44, 54.40 | 53.96, 54.46 | 53.67, 54.01 | 54.02, 53.97 |
| `postfx` | 60.00, 60.00 | 60.00, 60.00 | 199.70, 199.90 | 199.81, 199.81 |
| `uploads` | 59.80, 60.00 | 59.98, 59.99 | 95.40, 98.80 | 95.34, 94.17 |

- **The one round of `instanced` at 48 is the wait of the section before this one.** The build that was measured
  had this change and not that one. Runs of `instanced` alone, in turn, had 59.94 and 60.01 with the timer and
  59.88 and 60.01 following the display. The suite has not been run again with both changes, since the PC has been
  in use: that is owed with the rates of the section before.
- **The other scenes are handed over as often either way.** Three more rounds on the monitor of 200 Hz: `pacing`
  199.92, 200.00 and 199.84 with the timer and 199.84, 199.93 and 199.95 following; `batched` 192.77, 195.38 and
  187.42 with the timer and 183.26, 191.75 and 194.86 following.
- **On the monitor of 200 Hz a page's animation frames are a little less even.** The 1% low of `pacing` was 189.75
  and 197.43 with the timer and 196.85 and 172.86 following, and in the three more rounds 200.00, 199.34 and
  192.00 against 196.08 three times. 196.08 is a frame of 5.1 ms: the monitor refreshes every 5.005 ms, a page is
  told the time of its animation frames in tenths of a millisecond, and so one frame in twenty reads 5.1 where the
  timer's 5.000 always reads 5.0. Beyond that the ticks moved two to four times in a run, and each move makes one
  frame longer or shorter. With the older settings of `LADYBIRD_WEBGL_FRAME_TICKS` (`drawingfirst`, `nowait`,
  `timer`) `pacing` was handed over 199.8 to 200.0 times a second either way, with a 1% low of 199.8 to 200 with
  the timer and 185.5 to 189.6 following. On the monitor of 60 Hz it was 60.00 with every setting.
- **What the monitor of 200 Hz showed of `pacing`** (pictures counted on the screen) varied as much from run to run
  as between the two: 172.81, 194.90, 195.09, 193.09 and 196.75 with the timer, 196.21, 170.14, 194.26, 190.35
  and 179.55 following.
- **Two rounds had a longer gap following the display, once each**: `drawcalls` on the monitor of 60 Hz (99% of
  hand-overs within 26.4 ms of the one before in one round, against 18.1 to 18.4 ms in the other three), and
  `uploads` there (28.3 and 24.9 ms against 23.4 and 23.2 ms). Two rounds do not tell whether that is the change.
- `check-sync.ps1` found every frame whole on both monitors (40 pictures on the one of 60 Hz, none unfinished and
  none mixed), and `check-uploads.ps1` the same 224 textures in two runs with the timer and two following.

### Tests

`Tests/Compositor/TestDisplayRefreshGrid.cpp` (19 tests) is of the line through the blanks and of the frames: blanks
that come exactly, a little late, one very late, blanks that were slept through, waits that end at once, blanks that
stop and come again, a display that refreshes at other times than before, a display in another mode than it was told,
and of the frames the shortest and longest time, frames that all begin alike, a few that begin at other times, too
few, old ones, and none any more. `Tests/Compositor/TestVSyncScheduler.cpp` has fourteen more of the ticks, with a
display whose refreshes the test tells: ticks at the refreshes; a frame that takes no time painted half way between
the window manager's frames; ticks that come sooner by the time that frames take, and stay where they are while
that time changes little; a frame that takes longer than half a refresh; ticks that move no more often than once a
second; ticks no closer than half a refresh when the place moves; frames that begin at any time; the place kept
when the frames are no longer known; the timer until blanks are heard and again once they stop; refreshes that turn
out to come later or sooner; and a tick that is fired at once. The compositor's Rust tests (98) and the page tests
of video, media, WebGL and animation frames pass as before.

### What this leaves

- **The refreshes that the window manager leaves out.** On this PC, with four monitors and the processors mostly
  busy, it hands the monitor of 60 Hz no frame for one refresh in 40 to 750. No browser's timing changes that.
- **A monitor nearly as fast as the fastest one.** The window manager makes its frames by the fastest monitor. For
  one of 180 Hz beside one of 200 Hz its frames begin at every place between two refreshes within nine refreshes,
  and half a millisecond is left clear: there a frame is shown a refresh sooner or later whatever the ticks do. That
  monitor is the one in use on this PC and was not measured, since nothing is tested on it.
- **Windows 10** gives no account of the window manager's frames, and the ticks come at the refreshes there. On a PC
  whose window manager makes one frame for each refresh that is where they belong; beside a faster monitor it is
  what the rows "At the refreshes" show.
- **The WebGL suite with this change and the one before it together** is owed, as that section says.
- **A page's animation frames on a monitor of 200 Hz** are a little less even than with the timer, as above.
- **Rates that do not fit the display**, and the 50 ms for which a video stands where it begins again, are as before.
