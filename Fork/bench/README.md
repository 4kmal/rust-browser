# WebGL benchmark

Six three.js scenes that each stress a different part of the browser, so that a change to the WebGL path can be judged
by numbers: measure, change one thing, measure again.

| Scene | What it does | What limits it |
|---|---|---|
| `pacing` | One spinning cube | Nothing: shows the frame rate ceiling and how evenly frames are spaced |
| `drawcalls` | Thousands of separately drawn, separately rotated meshes | Page script and forwarding WebGL calls to the GPU process |
| `instanced` | One draw call, millions of triangles | GPU vertex work, presentation |
| `fillrate` | One heavy full-screen shader | GPU pixel work, waiting for the GPU, presentation |
| `postfx` | A scene drawn off-screen, then many blur passes | GPU fill rate, switching render targets |
| `uploads` | New canvas and typed-array textures every frame | Moving pixels from the page to the GPU |

## Running it

1. Start the local server. It only listens on this computer:

   ```powershell
   python Fork\bench\collect.py
   ```

2. Open `http://127.0.0.1:8377/` in the browser under test, type a label that says what is being measured (for
   example `baseline-180hz`), and press the button. The scenes run one after another and the page returns to the
   table of results.

3. Compare labels:

   ```powershell
   python Fork\bench\summarize.py baseline-180hz fence-180hz
   ```

Results are appended to `results\<label>.jsonl`, one line per scene run.

## Getting numbers that mean something

- **Keep the tab in front for the whole run.** Browsers stop animation frames for hidden pages. Such runs are marked
  invalid and left out of the summary.
- **Compare like with like:** the same monitor, the same canvas size (1920 x 1080 unless changed), the same scene
  load, and a PC that is about as busy as it was for the other run. Put the monitor in the label.
- **A scene must run below the monitor's refresh rate to show an improvement.** If a scene already reaches the
  refresh rate, raise its load with `n=` (see the comment at the top of each scene) until it does not.
- **Run each label at least three times.** The summary shows the median of the runs.
- The frame rate reported is the rate of the page's animation frames. It follows what is shown on screen closely, but
  is not a measurement of the screen itself.

## What the numbers are

| Number | Meaning |
|---|---|
| Average fps | Frames per second over the measured period |
| Slowest 1% fps | The frame rate of the slowest 1% of frames: what stutter feels like |
| Median / 95% / 99% ms | Time between frames: typical, and near-worst |
| Long frames | Frames that took over 1.5 times the median |
| Script ms | Time the page's own JavaScript took per frame, including three.js issuing WebGL calls |
| Idle tick Hz | How often the browser gives an idle page a frame: its idea of the monitor's refresh rate |

## Files

| File | Purpose |
|---|---|
| `collect.py` | Serves these pages on `127.0.0.1:8377` and stores posted results |
| `summarize.py` | Prints results as a Markdown table |
| `harness.js` | Shared timing, statistics and reporting |
| `scenes/` | The scenes |
| `make-assets.ps1` | Generates the optional test video for `uploads.html?video=1` |
| `vendor/three-0.187.0/` | three.js r187, unmodified, under its MIT licence |
