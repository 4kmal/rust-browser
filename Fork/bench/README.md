# WebGL benchmark

Seven three.js scenes that each stress a different part of the browser, so that a change to the WebGL path can be judged
by numbers: measure, change one thing, measure again.

| Scene | What it does | What limits it |
|---|---|---|
| `pacing` | One spinning cube | Nothing: shows the frame rate ceiling and how evenly frames are spaced |
| `drawcalls` | Thousands of separately drawn, separately rotated meshes | Page script and forwarding WebGL calls to the GPU process |
| `batched` | Thousands of objects in one `THREE.BatchedMesh` | With the `WEBGL_multi_draw` extension, the GPU process issuing the draws; without it, forwarding two WebGL calls per object |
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

Steps 2 and 3 in one go, for the browser built by `build.ps1`: `run-suite.ps1` starts it, puts its window on one
monitor, runs every scene three times, closes it again, and prints the table. It also notes what each run was measured
under (monitor, refresh rate, how busy the PC was, the pace of Windows' window manager, the commit) in
`results\conditions\<label>.jsonl`.

```powershell
.\Fork\bench\run-suite.ps1 -Label baseline-180hz
```

```powershell
.\Fork\bench\run-suite.ps1 -Label baseline-60hz -Monitor DISPLAY1
```

With `-ChromeExe <path to chrome.exe>` it measures Chrome instead, as a reference. That Chrome runs with a profile
folder of its own, next to any Chrome that is already open, and leaves that one alone.

## Getting numbers that mean something

- **Keep the tab in front for the whole run.** Browsers stop animation frames for hidden pages. Such runs are marked
  invalid and left out of the summary.
- **Compare like with like:** the same monitor, the same canvas size (1920 x 1080 unless changed), the same scene
  load, and a PC that is about as busy as it was for the other run. Put the monitor in the label.
- **A scene must run below the monitor's refresh rate to show an improvement.** If a scene already reaches the
  refresh rate, raise its load with `n=` (see the comment at the top of each scene) until it does not.
- **Run each label at least three times.** The summary shows the median of the runs.
- **Measure a page that repaints something of its own too.** The scenes change nothing but their WebGL canvas, except
  for a line of text twice a second. Many pages change more with every frame: a frame-rate meter such as stats.js
  draws a small 2D canvas, others write a number into their text. Such a frame takes another way to the screen in
  the browser built here (see change 10 in [the results](results/README.md)). `repaint=text` has a scene change a
  line of the page's text every frame, `repaint=canvas` draw a small 2D canvas with a graph, and `repaint=hidden`
  draw that canvas without showing it:

  ```powershell
  .\Fork\bench\run-suite.ps1 -Label repaint-text-200hz -Monitor DISPLAY2 -OnScreen -Loads 'repaint=text'
  ```
- **Look at "on screen fps" first, and run with `-OnScreen` to get it.** A scene reports the rate of its page's
  animation frames ("avg fps"). That can be far more than reaches the window, and what reaches the window can be more
  than reaches the monitor: see [Four frame rates](#four-frame-rates). With `-OnScreen` the summary has how often the
  monitor's picture changed while the scene was measured, which is counted past the browser and so means the same
  for Chrome. For the browser built here, it also has the frames that its GPU process handed to Windows ("shown
  fps").
- **Check the desktop before blaming the browser.** Every window reaches the screen through Windows' window manager,
  and nothing can show more frames a second than it makes passes:

  ```powershell
  python Fork\bench\window-manager.py
  ```

  A healthy desktop makes about as many passes a second as its fastest monitor refreshes: 200 on the PC this was
  written on, which made 15 to 20 on the night the tool was written. `run-suite.ps1` measures this before every
  run, records it, and says so when it is under half the monitor's refresh rate. Results taken then compare browsers
  and builds with one another at best; they say little about what the browser can do.

## Checking that frames are shown whole

Faster is no use if a frame can reach the screen before the GPU has finished drawing it. `scenes/synccheck.html`
makes that visible: every frame is cleared to red and then painted over slowly, so an unfinished frame has red in it.

```powershell
.\Fork\bench\check-sync.ps1
```

starts the browser on that scene, takes pictures of its window, and fails if any of them shows red or two frames
mixed. It also fails if the pictures hardly differ from one another: a window that has stopped being updated shows
nothing but whole frames. To see it fail, run it with nothing ordering the two GPU devices:

```powershell
.\Fork\bench\check-sync.ps1 -Environment 'LADYBIRD_WEBGL_SYNC=none'
```

That run failed when the check was written, with change 1. On the build of 4 December it passes on this PC, with 32
steps from the window and with 512 from the screen, so a pass of the check says less than it did: nothing at hand
shows that it would still catch a frame that is shown too soon. The likely reason is that the GPU process now
gives the GPU what shows a frame before it gives it the page's next frame, and the GPU keeps to that order by itself.
Which change did that was not looked for.

The check without the variable is the easy case: the GPU finishes each frame long before it is shown. The hard case
is a GPU that needs longer than one refresh of the monitor for a frame, looked at as it leaves the monitor's output
and not as the window manager redraws the window on request:

```powershell
.\Fork\bench\check-sync.ps1 -Captures 100 -Steps 512 -From screen -Monitor DISPLAY1
```

| Option | Meaning |
|---|---|
| `-Steps` | How slow the scene's shader is, up to 512. At 1600x900, 32 leaves an RTX 3060 nearly idle, 192 is already more than it draws in one refresh at 60 Hz, and 512 holds it at about 30 frames a second |
| `-From screen` | Copies the pictures from the monitor. Only taken while the browser's window is the one on top there, so that no picture is ever of other work on the PC |
| `-Monitor` | `primary`, or the end of a monitor's device name. Use one nobody is working on |
| `-Environment` | Variables for the browser, such as `LADYBIRD_WEBGL_SYNC=none` |
| `-SceneParameters` | More parameters for the scene. `dom=1` also changes a line of the page's own text every frame, so that the page around the canvas is redrawn as often as the canvas |
| `-KeepLog` | File for what the browser's processes print, for use with `LADYBIRD_WEBGL_SYNC_LOG=1` |
| `-KeepBadCaptures` | Folder for the pictures that showed a problem |

Opened by hand, the scene also reads every frame back through a 2D canvas and counts the wrong ones in its result
(`details.framesWrong`).

## Checking that textures get the same pixels

A faster way of turning a canvas or an image into a texture must give the texture the pixels that the slower way
gave it. `scenes/uploadcheck.html` uploads canvases (opaque, translucent, without alpha), a PNG, a JPEG, image data
and an image bitmap as textures, in every combination of eight formats, flipping and premultiplying, reads each
texture back and reports a hash of its pixels: 224 textures.

```powershell
.\Fork\bench\check-uploads.ps1 -Monitor DISPLAY1
```

runs that page with a setting and without it, twice each in turn, and fails if any hash differs. The default setting
is `LADYBIRD_WEBGL_UPLOAD_CONVERSION=draw`, the old way of converting pixels for an upload; `-Environment` takes
another. If two runs of the same kind disagree, it says that nothing was checked.

## Comparing what WebGL offers

A page can only use what the browser's WebGL offers it. three.js asks for extensions by name and takes a slower path
where one is missing, so a missing extension can cost more than a slow one. `scenes/capabilities.html` records the
extensions, a few limits, and the kinds of texture a page can draw into, for WebGL 1 and WebGL 2. It is not part of
the suite; run it for each browser, then compare:

```powershell
.\Fork\bench\run-suite.ps1 -Label capabilities-ladybird -Scenes capabilities -Runs 1 -Seconds 2 -Warmup 1 -Monitor DISPLAY1
```

```powershell
.\Fork\bench\run-suite.ps1 -Label capabilities-chrome -Scenes capabilities -Runs 1 -Seconds 2 -Warmup 1 -Monitor DISPLAY1 -ChromeExe 'C:\Program Files\Google\Chrome\Application\chrome.exe'
```

```powershell
python Fork\bench\capabilities.py capabilities-ladybird capabilities-chrome
```

To see what one extension is worth to a scene, hide it from pages with `LADYBIRD_WEBGL_HIDDEN_EXTENSIONS` (names
separated by commas) and measure the scene both ways:

```powershell
.\Fork\bench\run-suite.ps1 -Label batched-without-multi-draw -Scenes batched -Environment 'LADYBIRD_WEBGL_HIDDEN_EXTENSIONS=WEBGL_multi_draw'
```

## Checking that a canvas without alpha is opaque

A page that creates its WebGL canvas with `alpha: false` may write anything into the alpha channel: nothing is kept
of it, and the canvas hides what is behind it. `scenes/alphacheck.html` makes such a context itself (three.js r187
always asks for alpha, and keeps its canvas opaque on its own), draws three bands of one green over a pale blue
page, which write an alpha of 1, of 0 and of 0.5, and reads them back. It is not part of the suite:

```powershell
.\Fork\bench\run-suite.ps1 -Label alphacheck -Scenes alphacheck -Runs 1 -Seconds 2 -Warmup 1 -Monitor DISPLAY1
```

In the result, `details.alphaBits` is 0 and `details.opaque` is true where the browser gave the page a drawing
buffer without alpha, and `details.bands` has the pixels read. On the screen the three bands are the same green;
where the buffer has alpha, the middle one is nearly white and the right one pale. `-Loads 'alpha=1'` asks for a
drawing buffer with alpha, where the bands are meant to differ.

## Checking that a copy of a WebGL canvas is the picture it held

Pages that draw glass, or many small charts, keep one WebGL canvas that is not in the document: they draw one
element into its corner, copy that out with `drawImage()` into the element's own 2D canvas, and go on to the next
element, many times within one frame. `scenes/copycheck.html` draws eight canvases that way, each a shape of its own
colour, and reads the middle of each back every fifth frame. It is not part of the suite:

```powershell
.\Fork\bench\run-suite.ps1 -Label copycheck -Scenes copycheck -Runs 1 -Monitor DISPLAY1 -Loads 'frames=600'
```

In the result, `details.right` is true where every canvas held its own picture each time, and `details.wrong` lists
what was not and how often, such as "canvas 2 has the picture of canvas 7". On the screen each shape has its own
colour. With `LADYBIRD_WEBGL_COPY_OUT=unordered` the browser copies as it did before, and one canvas has the picture
of another in every check.

## Checking that Web Audio keeps up

A game with synthesised sound runs a graph of a few dozen nodes all the time. `scenes/audiograph.html` builds one of
its own: looping noise through band-pass filters, slow oscillators that move gains, noise gated by oscillators at a
few hertz, a convolver with 2.8 seconds of impulse, and short notes that a timer schedules every 25 ms, next to a
spinning cube. It first renders one second of the graph in an `OfflineAudioContext`, then plays it. It is not part of
the suite, and it needs the browser to let a page play sound that nobody clicked for:

```powershell
.\Fork\bench\run-suite.ps1 -Label audiograph -Scenes audiograph -Runs 1 -Seconds 8 -Warmup 2 -Monitor DISPLAY1 -BrowserArgs '--enable-autoplay'
```

In the result, `details.offline.ratio` is the time that one second of the graph took to render, in seconds: above 1,
no thread can play it. `details.behindMs` is how far the context's clock fell behind the wall clock while the scene
was measured. A context that renders in time stays within a few milliseconds; one that does not plays silence in
between, and its clock falls behind by what it could not render. `details.longestStallMs` is the longest time the
clock stood still. `-Loads 'wave=sine', 'voice=sine'` takes the cost of the other wave shapes out of the graph, and
`ir=0` the convolver. What reaches the loudspeakers is turned down until it can hardly be heard (`volume=0.002`).

With `-Environment 'LADYBIRD_AUDIO_LOG=1' -KeepLog` the thread that makes the sound prints once a second how it kept
up, into `results/logs/<label>-run1.log`: how often it came round, how late, how long it took to make the sound, and
how much the loudspeakers got as silence. To see how it does on a PC with no processor to spare, start

```powershell
python Fork\bench\load.py 45
```

in another terminal first: it keeps every logical processor busy for 45 seconds.

## Checking that a video's frames come evenly

A video site plays a clip of 60 frames a second in a page that does little else. `scenes/videocadence.html` plays a
clip from `assets/` and has `requestVideoFrameCallback` tell it of every frame that the browser showed. The clips are
moving test patterns that `make-assets.ps1` generates with FFmpeg: nothing is downloaded, and they are not in the
repository. The scene is not part of the suite:

```powershell
.\Fork\bench\make-assets.ps1
.\Fork\bench\run-suite.ps1 -Label videocadence -Scenes videocadence -Runs 4 -Seconds 15 -Monitor DISPLAY1 -OnScreen -BrowserArgs '--enable-autoplay' -Loads 'clip=cadence-720p60-sound', 'fps=60'
```

In the result, `details.steps` has how many callbacks were for the next frame of the clip (`one`) and how many for
the frame after it (`two`), whose frame between was never shown; `details.skippedFrames` counts those. A callback
that came more than one and a half frames after the one before is a frame that stayed for the time of two
(`details.longGaps`). A clip of 60 frames a second on a monitor of 60 Hz is right when every step is one and none is
long. `details.quality` is what `getVideoPlaybackQuality()` says of the same time, and `details.clockAheadMs` how far
the clip's time ran ahead of the wall clock, which a clip that stalls falls behind. With `-OnScreen` the result also
has how often the monitor's picture changed; Windows gives the time of a change to within one pass of its window
manager, which is 5 ms where the fastest monitor has 200 Hz.

Whether frames are left out depends on how the times of the frames fall against the ticks of the display, and that
is different at every start: of twelve runs, nine can be without fault and one can lose a quarter of its frames. With
`sweep=9` the scene therefore starts the clip nine times in one run, each time 2 ms later after an animation frame
than the time before (`step=2`), which covers the 16.7 ms between two ticks of a 60 Hz monitor. It measures each
start apart, without the pauses between them, and ends when the last is over:

```powershell
.\Fork\bench\run-suite.ps1 -Label videocadence-sweep -Scenes videocadence -Runs 4 -Seconds 22 -Monitor DISPLAY1 -OnScreen -BrowserArgs '--enable-autoplay' -Loads 'clip=cadence-720p60-sound', 'fps=60', 'sweep=9'
```

`details.starts` then has, for every start, how late after the animation frame it was (`delayMs`), how many frames
it showed and how many it left out, and `details.worstStart` the most that one start left out. The frame rates of
such a run are of no use: they have the pauses in them.

What the browser did with the frames is in its own log. With `-Environment 'LADYBIRD_VIDEO_LOG=1' -KeepLog` a run
keeps the browser's output in `results/logs/<label>-run<N>.log`, and every video that plays has a line there for
each second:

```
Video 1: 1001 ms, 121 updates at most 17.1 ms apart, 60 of them ticks of its display that came at most 0.6 ms late, 41 frames shown 3.1 to 33.6 ms apart and 0.0 to 16.6 ms after they were due, 19 never shown, 0 updates in want of a frame, the video's time went 1001 ms on, by 0.0 to 0.0 ms more than the clock between updates
```

An update is one look at which frame is due, and a tick of its display is an update that comes with a tick of the
display that shows the video, late by the time given. A frame was never shown when the same update took the one after it
as well. An update was in want of a frame when the time of the frame on show was over and the decoder had none ready,
which is a decoder that does not keep up. The last two numbers are how far the video's clock jumped against the wall
clock from one update to the next; the clock of a video with sound follows the sound device.

| Clip | What it is |
|---|---|
| `cadence-720p60` | 30 s, 1280x720 at 60 frames a second, VP9, no sound: the browser's own clock sets the pace |
| `cadence-720p60-sound` | The same with a tone: the clock of the sound device sets the pace |
| `cadence-720p30`, `cadence-720p5994` | At 30 and at 59.94 frames a second |
| `cadence-720p24-sound` | At 24 frames a second, as a film, with the tone |
| `detail-1080p60` | 1920x1080 at 60, VP9 at 6 Mbit/s with noise all over the picture, and sound: as much work to decode as a video of that size from a video site. `clip=detail-1080p60.mp4` is the same as H.264 |
| `detail-1440p60` | 2560x1440 at 60, VP9 at 12 Mbit/s |

The tone can hardly be heard, and the scene turns it down further (`volume=0.002`).

## Counting what each refresh of a monitor showed

A window that changes its picture as often as its monitor refreshes is right when every refresh shows one change.
The times at which Windows says the picture changed (`-OnScreen`) do not tell that: they are the times at which its
window manager put the picture together, to within one of its passes, and not the refreshes that showed it.
`refreshes.py` goes by the window manager's own account, which Windows 11 gives (`DCompositionGetStatistics`): for
every frame that it made, when the frame began and at which refresh of each monitor it was shown. `record` logs that
for a number of seconds, beside the monitor's vertical blanks and the changes of its picture (when, and how many
pixels; the picture is never read), and `count` reads the logs:

```powershell
.\Fork\bench\run-suite.ps1 -Label refreshes -Scenes videocadence -Runs 1 -Seconds 62 -Monitor DISPLAY1 -KeepLog -Environment 'LADYBIRD_VIDEO_LOG=1' -BrowserArgs '--enable-autoplay' -Loads 'clip=cadence-720p60-sound', 'fps=60'
```

```powershell
python Fork\bench\refreshes.py record DISPLAY1 50 refreshes-run1
```

```powershell
python Fork\bench\refreshes.py count refreshes-run1
```

The second goes in another terminal, some twelve seconds after the first, so that it logs while the clip plays. The
third prints a row for every log it is given:

```
| run | s | refreshes | skipped by the window manager | none or two beside those | none or two of the window's own | changes fall at |
| refreshes-run1 | 50 | 3000 | 6 | 10 | 0 | 0.24 |
```

A change belongs to the frame of the window manager that was under way when it came, and is shown by the first
refresh that was handed that frame or a later one. Here the window manager handed the monitor no frame for 6 of the
3000 refreshes: it leaves refreshes out when the PC is busy, and nothing a browser does helps that. 10 refreshes
within two of such a one showed no change or two, and those are the window manager's as well. Of all the others,
none showed anything but one change: the last count is the browser's own, and it is the one to compare. `changes fall
at` is where in the time between two blanks the window manager put the changes together, as a part of that time.
`--windows 10` gives the counts for every ten seconds as well, and `--pixels` sets how many pixels a change of the
window under test has at least (500,000): the monitor must show nothing else that changes as much.

The window manager leaves out more or fewer refreshes from one minute to the next, so two builds or two settings
are compared by runs taken in turn.

With `LADYBIRD_VIDEO_LOG=1` the browser's log also has what the GPU process hears of each display that shows a page,
and where it has the ticks of the display come:

```
Display 0x000000000001007b: 60.0035 refreshes a second, and its ticks follow them
Display 0x000000000001007b: the window manager begins the frame of a refresh 7.54 to 11.04 ms before it
Ticks of a display come -4.78 ms after its refreshes: a frame is to be done -0.99 ms after a refresh, and takes 3.79 ms from its tick
```

The last line comes again whenever the ticks move. They move when the place they should be at is more than 1.5 ms
from where they are (a quarter of the time between two refreshes where that is less), and no more often than once a
second.

## Scrolling a page with the wheel

`scrollfeed.html` is a page laid out the way the feeds of social sites are: a bar that stays at the top and blurs what
goes under it, columns at the sides that stay, and a long column of posts with pictures between them. It scrolls
nothing itself. `wheel.py` turns the mouse wheel over the browser's window at a steady rate, by posting the messages
that Windows sends a window for its wheel, so the turns take the way a user's do from the window on. The pointer stays
where the user has it, and no window but the first one of the development build is sent anything.

```powershell
.\Fork\bench\run-suite.ps1 -Label scroll -Scenes scrollfeed -Runs 1 -Seconds 40 -Monitor DISPLAY2 -KeepLog -Environment 'LADYBIRD_FRAME_LOG=1' -Loads 'writes.scrollfeed=1'
```

```powershell
python Fork\bench\wheel.py --seconds 20 --wait 30
```

The second goes in another terminal beside the first. `--notches` is how many turns a second (10) and `--delta` how
far each goes (120, one notch of a wheel); `--bounce` turns the other way after that many seconds, so that a page of
any length will do.

The scene reports how its own animation frames saw the scroll go: how far the page went, in how many frames, how
many frames amid the scroll stood still, and the longest standstill. The browser scrolls a page in its GPU process,
ahead of the page's own frames, so what the user sees is told by the frames that process hands to Windows
(`Shown fps`) and by `refreshes.py`, and why frames were lost by the log that `LADYBIRD_FRAME_LOG=1` turns on. Once a
second, for each page that wanted a frame:

```
Compositor: frames of context 3 in 1.00 s: 200 ticks, 200 wanted a frame (200 while animating), 192 painted, 8 held back by the frame before; 23 tiles rastered in 23 frames (6 of them in place of other content), 8 frames with a new plan of layers; painting median 0.9 ms, 99% 2.6, longest 3.1; GPU median 1.4 ms, 99% 2.4, longest 2.9; 8 display lists, 192 trees alone
```

A tick that wanted a frame and painted none was held back because the GPU had not finished the frame before, or came
while the painting of that frame still ran. `display lists` and `trees alone` are what the page sent meanwhile: a
whole display list is the costly one, and a page that is only scrolled should send few. A tile rastered `in place of
other content` is one whose layer held something else at the same place: a scroll alone brings few of them, as it
shows tiles where there were none, and content that changes where it is brings them in every frame. An animation
that got no layer of its own does that. With `pulse=1` the bars move inside the bar that stays at the top: they have
layers of their own, and no tile is rastered while the page rests. With `LADYBIRD_BACKDROP_FILTER_GROUPING=whole` in
the environment they are part of the bar's layer, as they were before, and every frame rasters the tile they are in.

What the page is made to do besides being scrolled is chosen by parameters:

| Parameter | Meaning |
|---|---|
| `posts` | How many posts (400) |
| `blur=0` | Leaves the bar at the top without its blur |
| `every` | A picture in every so-many-th post (3) |
| `pulse=1` | A few small bars in the bar at the top move without end, by a CSS animation of their transform |
| `pulse=2` | The page's script moves those bars instead, in every animation frame |
| `where=feed` | Puts the bars into the first post, where they scroll out of view |
| `writes=1` | The page's script lays the page out again in every animation frame without changing a pixel of it, as the scripts of a site do while it scrolls |
| `timeline=1` | The title of the bar fades in by an animation whose timeline is the scroll of the page |
| `timeline=2` | The edges of the left column fade by animations of custom properties whose timeline is the column's own scroll |

## Animations in a box that stays in the window

`fixedbox.html` is a long page that scrolls under a box with `position: fixed`, as the bar that a social site shows a
visitor who is not signed in, with things in the box that the browser moves by itself. The page measures nothing. It
is for finding out which of those animations get layers of their own: one that gets none stays in the tiles of the
layer around it, and every frame it moves in rasters those tiles again. With `LADYBIRD_FRAME_LOG=1` the log tells
both, the tiles of each second and, whenever a page's plan of layers says something new about it, which animations
got no layers and why:

```
Compositor: the plan of layers of context 1 gives no layers of their own to 1 of the page's animations:
Compositor:     animated s2: nothing bounds where it moves: content inside it moves by itself
Compositor: frames of context 1 in 1.02 s: 61 ticks, 61 wanted a frame (61 while animating), 61 painted, 0 held back by the frame before; 61 tiles rastered in 61 frames (61 of them in place of other content), 0 frames with a new plan of layers; ...
```

That is `fixedbox.html?inside=nested` on a display of 60 Hz. `s2` is a node of the page's visual context tree, as the
window that lists a page's layers names it (Debug > Show Compositor Layers and Tiles), which shows the same lines.

| Parameter | Meaning |
|---|---|
| `inside` | What moves in the box, one or more of these with commas between them (`spin`) |
| | `spin`: a ring that turns. `pulse`: bars that grow and shrink. `slide`: a dot that slides to the side and back |
| | `slide3d`, `turn3d`: the slide written with `translate3d()`, and the ring with `translateZ(0)` after its rotation |
| | `overshoot`: the slide with an easing that goes past its end |
| | `nested`, `wrapped`: a ring that turns inside a block that slides, with and without a word beside it |
| | `fade`: a ring whose opacity changes. `glow`: a square whose blur changes. `none`: nothing |
| `box` | Where the box is: `bottom` (default) and `top` span the window, `corner` is 360 px wide at the bottom right |
| `align=middle` | Puts what the box holds in its middle, over the page's column |
| `clip=1` | Gives the box `overflow: hidden` |
| `media` | What the page holds between its posts: `none` (default), `canvas` or `video` |
| `live=0` | Leaves each canvas as it was first drawn; otherwise it is drawn anew in every animation frame |
| `every` | A canvas or video after every so-many-th post (6) |
| `column=left` | Puts the page's column at the left edge |
| `posts`, `scroll` | How many posts (60), and how far down the page starts, in pixels (0) |
| `file` | The video clip, a file of `assets` that `make-assets.ps1` made (`testsrc.webm`) |

## Looking at stalls

An average hides a page that runs smoothly for a second and then stands still for half of one. With `series=1` a
scene also reports the time of every frame, in order, and `stalls.py` lists the long ones with their distance from one
another. Stalls at even distances have one cause that repeats:

```powershell
.\Fork\bench\run-suite.ps1 -Label stalls -Scenes batched -Runs 1 -Monitor DISPLAY1 -Loads 'n.batched=60000', 'series.batched=1'
```

```powershell
python Fork\bench\stalls.py stalls
```

## Where a frame of a three.js game goes

A three.js game (r128, a canvas of 1064 by 860, about 3,700 WebGL calls and 700 draws a frame, 54 small float
textures uploaded each frame for its skeletons) ran at 40 to 60 frames a second in release `20261206-192911-62cdfe9`.
To see where a frame went, its page was given wrappers around `requestAnimationFrame`, the WebGL functions and the 2D
canvas functions, the same in Chromium, both from a fresh profile and in the same scene (7 December 2026):

| For each frame | This browser | Chromium |
|---|---:|---:|
| The page's script | 17.3 ms | 7.7 ms |
| of it before the first draw: the game's own work | 10.3 ms | 4.8 ms |
| of it from the first draw to the last: three.js | 6.9 ms | 2.8 ms |
| In 2D canvas calls (104 a frame) | 0.24 ms | 0.11 ms |

A WebGL call took about 1 µs here with the 0.6 µs that timing it costs, so all of a frame's calls take under 2 ms.
The compositor painted a frame in 1.1 ms and the GPU finished it 1.5 ms later (`LADYBIRD_FRAME_LOG=1`). Once the game
ran, compiled JavaScript left for the interpreter at most four times a second (`LIBJS_JIT=log-exits`), and with
`LIBJS_JIT=off` a frame took over 35 ms. So the game's JavaScript runs about 2.2 times slower than in Chromium, evenly
over the game's work and three.js, and neither WebGL nor the compositor holds such a page back. The numbers of
Chromium are from a window that was not in front.

## Four frame rates

A WebGL frame passes four places, and each has a rate of its own:

1. **The page draws it.** This is the rate of the page's animation frames, which a scene reports as "avg fps".
2. **The GPU process executes it.** The page only records its WebGL calls and hands them over. Where the page is the
   faster of the two, it reports a rate that nothing behind it keeps up with.
3. **The GPU process hands it to Windows to show in the window.** This can be a fraction of the other two.
4. **Windows' window manager puts it on the monitor.** It makes a new picture at most once per refresh of the fastest
   monitor, from the newest frame it has. Two frames handed over within one refresh make one picture, and a frame
   handed over while the GPU is busy waits for the GPU.

The fourth is "on screen fps" in the summary, and the only one that somebody looking at the monitor sees. It comes
from `on-screen.py`, which `run-suite.ps1 -OnScreen` runs next to the browser:

```powershell
python Fork\bench\on-screen.py DISPLAY2
```

Windows tells a program that asks each time it has made a new picture for a monitor, with the time and the area
that changed (the interface is Desktop Duplication, which screen recorders use). The tool reads only those: it never
copies or looks at the picture. `collect.py` counts the changes of a tenth of the monitor or more that fall into the
time a scene was measured. Five things to know when reading it:

- **Use the fastest monitor, with no other window on it, not even behind the browser's.** The window manager makes
  pictures at the pace of the fastest monitor, so for a slower one it makes more than that monitor refreshes: Chrome
  counted 169 a second on the 60 Hz monitor here. And every window counts. With the browser's window on top of other
  programs' windows, 76 to 82 pictures a second were counted for 60 frames handed over, some of them changing an area
  that was not the page's.
- Where the GPU is kept busy, or the tool gets its turn late, Windows tells of two or more pictures at once. All are
  counted, but only one has a time and an area, so "on screen 99% ms" is then longer than the true time between
  pictures, and the others may have been small changes of something else, such as the taskbar. A result has their
  number as `screenUntimed`: the true count lies between the count without them and the count, which the summary
  has as "on screen fps, at least" and "on screen fps".
- **A count above the frames handed over means the run was disturbed.** In one round of three, with the PC busy, every
  browser counted 20 to 60% more pictures than its page drew, most of them without a time. What Windows counts
  there is not known. Leave such a run out, or read its count as the range that `screenUntimed` gives.
- It counts pictures and does not know what is in them. A browser that showed the same frame twice would count
  twice; none of the browsers measured here does.
- Asking Windows for this costs the window manager a little GPU time per picture, the same for every browser.

A result without the count means one of two things. Either the tool wrote no log for the run: `run-suite.ps1` says
when the tool stopped by itself, and keeps what it printed in `results\logs\stats\<label>\screen-errors.log`. Or the
monitor's picture did not change while the scene was measured, because another window covered the browser's:
`run-suite.ps1` then says that another window was in front. The page drew all the same, so such a run has every other
number, of a page that nobody could see. Leave it out and run it again.

The third is "shown fps" in the summary. It comes from a log that upstream's browser writes when started with
`--stats-log-dir=<folder>`: one line for every frame its GPU process shows. `run-suite.ps1` turns the log on (in
`results\logs\stats\<label>`, which Git ignores), and `collect.py` counts the lines that fall into the time a scene
was measured. Chrome's results, and results from before 2 December 2026, have only the page's rate.

Two more logs tell the first two apart:

- `LADYBIRD_WEBGL_SYNC_LOG=1` has the GPU process print, every two seconds, how many WebGL frames it finished.
- `LADYBIRD_WEBGL_PACING_LOG=1` has each page's process print, for every 120 frames of a WebGL canvas, how many
  frames it had handed over that were not executed yet, and how often and how long it waited for the GPU process.

Keep what the browser prints with `-KeepLog` (it goes to `results\logs`, which Git ignores), and `drawn.py` turns it
into a table:

```powershell
.\Fork\bench\run-suite.ps1 -Label drawn -Scenes batched -Runs 1 -Monitor DISPLAY1 -Loads 'n.batched=60000' -Environment 'LADYBIRD_WEBGL_SYNC_LOG=1', 'LADYBIRD_WEBGL_PACING_LOG=1' -KeepLog
```

```powershell
python Fork\bench\drawn.py drawn
```

## What the numbers are

| Number | Meaning |
|---|---|
| On screen fps | Pictures that Windows' window manager made for the monitor per second, over the measured period (with `-OnScreen`) |
| On screen 99% ms | Time between those pictures: near-worst |
| Shown fps | Frames that the GPU process handed to Windows to show in the window per second, over the measured period |
| Shown 99% ms | Time between those frames: near-worst |
| Average fps | The page's animation frames per second over the measured period |
| Slowest 1% fps | The frame rate of the slowest 1% of the page's frames |
| Median / 95% / 99% ms | Time between the page's frames: typical, and near-worst |
| Long frames | Frames that took over 1.5 times the median |
| Script ms | Time the page's own JavaScript took per frame, including three.js issuing WebGL calls |
| Idle tick Hz | How often the browser gives an idle page a frame: its idea of the monitor's refresh rate |

## Files

| File | Purpose |
|---|---|
| `collect.py` | Serves these pages on `127.0.0.1:8377`, stores posted results, and adds the frames shown to them |
| `summarize.py` | Prints results as a Markdown table |
| `run-suite.ps1` | Runs the scenes in a real browser window on one monitor and records the conditions |
| `check-sync.ps1` | Checks on screen that no WebGL frame is shown unfinished |
| `check-uploads.ps1` | Checks that page content becomes the same textures with a setting as without it |
| `capabilities.py` | Compares what the WebGL of two browsers, or of two builds, offers a page |
| `stalls.py` | Lists the long frames of runs that recorded the time of every frame |
| `drawn.py` | Shows how many WebGL frames the GPU process executed, and how far ahead of it the page was |
| `load.py` | Keeps every logical processor busy for a while, to measure against |
| `window-manager.py` | Times the passes of Windows' window manager, the most frames a second that anything can show |
| `on-screen.py` | Counts how often the picture on one monitor changes, without looking at the picture |
| `refreshes.py` | Counts what each refresh of one monitor showed of a window, by the window manager's own account of its frames |
| `wheel.py` | Turns the mouse wheel over the browser's window at a steady rate, without touching the mouse |
| `results/` | Recorded results; see [results/README.md](results/README.md) |
| `harness.js` | Shared timing, statistics and reporting |
| `scenes/` | The scenes |
| `make-assets.ps1` | Generates the test videos: the optional one for `uploads.html?video=1` and the clips of `videocadence.html` |
| `vendor/three-0.187.0/` | three.js r187, unmodified, under its MIT licence |
