# Creates the videos that scenes play: the optional texture of the uploads scene (uploads.html?video=1) and the clips
# of the videocadence scene. They are generated test patterns, made locally with FFmpeg; nothing is downloaded.
#
#   .\Fork\bench\make-assets.ps1               all of them (a few minutes)
#   .\Fork\bench\make-assets.ps1 -Only cadence  only the files whose names begin so
#
# What the clips are for:
#   testsrc.webm                 10 s, 1280x720 at 60, VP9: the texture of the uploads scene
#   cadence-720p60.webm          30 s, 1280x720 at 60, VP9, no sound: the browser's own clock sets the pace
#   cadence-720p60-sound.webm    the same with a quiet tone: the sound device's clock sets the pace
#   cadence-720p30.webm          at 30 frames a second: every frame is on screen for two refreshes of a 60 Hz monitor
#   cadence-720p5994.webm        at 59.94: a frame must be shown twice every 16.7 seconds on a 60 Hz monitor
#   cadence-720p24-sound.webm    at 24, as a film, with the tone: three refreshes of a 60 Hz monitor, then two
#   detail-1080p60.webm          30 s, 1920x1080 at 60, VP9 at 6 Mbit/s with noise all over, and sound: as much work
#                                to decode as a video of that size from a video site
#   detail-1080p60.mp4           the same as H.264 with AAC
#   detail-1440p60.webm          2560x1440 at 60, VP9 at 12 Mbit/s

param(
    [string] $Only = '',
    [string] $Assets = (Join-Path $PSScriptRoot 'assets'),
    [int] $Threads = 8
)

$ErrorActionPreference = 'Continue'

if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw 'ffmpeg was not found on PATH' }

New-Item -ItemType Directory -Force $Assets | Out-Null

function New-Clip([string] $name, [string[]] $arguments) {
    if ($Only -and -not $name.StartsWith($Only)) { return }
    $path = Join-Path $Assets $name
    & ffmpeg -hide_banner -loglevel error -y @arguments $path
    if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed with exit code $LASTEXITCODE on $name" }
    Get-Item $path | ForEach-Object { '{0,-28} {1,7:N0} KB' -f $_.Name, ($_.Length / 1KB) }
}

$vp9 = @('-c:v', 'libvpx-vp9', '-pix_fmt', 'yuv420p', '-deadline', 'good', '-cpu-used', '5', '-row-mt', '1', '-tile-columns', '2', '-threads', "$Threads", '-g', '120')
# A tone that can hardly be heard: the scene turns the volume down as well, since it is run while people sleep.
$tone = @('-f', 'lavfi', '-i', 'sine=frequency=220:sample_rate=48000')
$quiet = @('-af', 'volume=0.05')
# Noise that changes with every frame, all over the picture: what makes a video of this size cost what real ones do.
$detail = 'noise=alls=14:allf=t+u'

New-Clip 'testsrc.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=60', '-t', '10') + $vp9 + @('-b:v', '2M', '-an'))

New-Clip 'cadence-720p60.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=60', '-t', '30') + $vp9 + @('-b:v', '2M', '-an'))
New-Clip 'cadence-720p60-sound.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=60') + $tone + @('-t', '30') + $vp9 + @('-b:v', '2M', '-c:a', 'libopus', '-b:a', '64k') + $quiet)
New-Clip 'cadence-720p30.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=30', '-t', '30') + $vp9 + @('-b:v', '1500k', '-an'))
New-Clip 'cadence-720p5994.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=60000/1001', '-t', '30') + $vp9 + @('-b:v', '2M', '-an'))
New-Clip 'cadence-720p24-sound.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=24') + $tone + @('-t', '30') + $vp9 + @('-b:v', '1500k', '-c:a', 'libopus', '-b:a', '64k') + $quiet)

New-Clip 'detail-1080p60.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=1920x1080:rate=60') + $tone + @('-t', '30', '-vf', $detail) + $vp9 + @('-b:v', '6M', '-c:a', 'libopus', '-b:a', '64k') + $quiet)
New-Clip 'detail-1080p60.mp4' (@('-f', 'lavfi', '-i', 'testsrc2=size=1920x1080:rate=60') + $tone + @('-t', '30', '-vf', $detail, '-c:v', 'libx264', '-preset', 'veryfast', '-profile:v', 'high', '-pix_fmt', 'yuv420p', '-b:v', '6M', '-g', '120', '-threads', "$Threads", '-c:a', 'aac', '-b:a', '96k', '-movflags', '+faststart') + $quiet)
New-Clip 'detail-1440p60.webm' (@('-f', 'lavfi', '-i', 'testsrc2=size=2560x1440:rate=60') + $tone + @('-t', '30', '-vf', $detail) + $vp9 + @('-b:v', '12M', '-c:a', 'libopus', '-b:a', '64k') + $quiet)
