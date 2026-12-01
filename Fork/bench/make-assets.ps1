# Creates the optional video that the uploads scene can use as a texture (uploads.html?video=1).
# The video is a generated test pattern, made locally with FFmpeg; nothing is downloaded.
#
#   .\Fork\bench\make-assets.ps1

$ErrorActionPreference = 'Continue'

if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw 'ffmpeg was not found on PATH' }

$assets = Join-Path $PSScriptRoot 'assets'
New-Item -ItemType Directory -Force $assets | Out-Null
$video = Join-Path $assets 'testsrc.webm'

# 10 seconds of a moving test pattern, 1280x720 at 60 frames per second, VP9 in WebM.
& ffmpeg -hide_banner -loglevel error -y -f lavfi -i 'testsrc2=size=1280x720:rate=60' -t 10 `
    -c:v libvpx-vp9 -b:v 2M -pix_fmt yuv420p -an $video
if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed with exit code $LASTEXITCODE" }

Get-Item $video | Select-Object FullName, @{ n = 'SizeKB'; e = { [math]::Round($_.Length / 1KB) } } | Format-List
