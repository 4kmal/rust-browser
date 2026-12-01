# Looks at what is on screen while scenes\synccheck.html runs, and counts pictures that show an unfinished frame.
#
#   .\Fork\bench\check-sync.ps1
#   .\Fork\bench\check-sync.ps1 -Environment 'LADYBIRD_WEBGL_SYNC=none'      # must fail: nothing orders the devices
#   .\Fork\bench\check-sync.ps1 -Environment 'LADYBIRD_WEBGL_SYNC=finish'    # the old way, must pass
#
# collect.py must be running. The scene clears every frame to red and paints over it, strip by strip, with a slow
# shader in a colour without red, whose green says which frame it is. So in a picture of the window, red means a frame
# was shown before the GPU had finished it, and two different greens mean it was shown with part of an older frame.
# The same green in picture after picture means the window stopped being updated, which is a failure too: a picture
# that never changes is always whole.
#
# The pictures are taken of the browser's own window. -From screen copies them from the monitor instead, and then only
# while the browser's window is the one on top there: a picture of anything else is neither looked at nor kept. Put the
# window on a monitor nobody is working on with -Monitor, as run-suite.ps1 does.

param(
    [int] $Captures = 40,
    [int] $Steps = 32,
    [string[]] $Environment = @(),
    [string] $ProfilePath = 'C:\lb-profile-bench',
    [int] $Port = 8377,
    # 'primary', or the end of a monitor's device name, such as DISPLAY1.
    [string] $Monitor = 'primary',
    # 'window' asks the window manager to draw the browser's window into a picture. 'screen' copies what the window
    # manager last put on the monitor, which is what the eye gets, and needs the browser's window to stay in front.
    [ValidateSet('window', 'screen')] [string] $From = 'window',
    # More parameters for the scene, such as 'dom=1' (see scenes\synccheck.html).
    [string[]] $SceneParameters = @(),
    # File to keep what the browser and its helper processes print in.
    [string] $KeepLog = '',
    # Folder to keep the pictures that showed a problem in.
    [string] $KeepBadCaptures = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'Build\release\bin'

try {
    Invoke-WebRequest -Uri "http://127.0.0.1:$Port/index.html" -UseBasicParsing -TimeoutSec 5 | Out-Null
} catch {
    throw "collect.py does not answer on port $Port. Start it first: python Fork\bench\collect.py"
}

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class LadybirdSyncCheck {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr deviceContext, uint flags);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(POINT point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint flags);
    // Whether the window, or a part of it, is what is on top at a point of the screen.
    public static bool IsOnTopAt(IntPtr window, int x, int y) {
        POINT point; point.X = x; point.Y = y;
        return GetAncestor(WindowFromPoint(point), 2) == window;
    }
}
'@
[LadybirdSyncCheck]::SetProcessDPIAware() | Out-Null

# The same first-run flag as in run-suite.ps1: a welcome tab would cover the page.
$settingsFile = Join-Path $ProfilePath 'config\Settings.json'
$noBom = New-Object System.Text.UTF8Encoding($false)
if (Test-Path $settingsFile) {
    $settings = [System.IO.File]::ReadAllText($settingsFile)
    if ($settings -match '"firstRunComplete"\s*:\s*false') {
        [System.IO.File]::WriteAllText($settingsFile, ($settings -replace '"firstRunComplete"\s*:\s*false', '"firstRunComplete":true'), $noBom)
    }
} else {
    New-Item -ItemType Directory -Force (Split-Path -Parent $settingsFile) | Out-Null
    [System.IO.File]::WriteAllText($settingsFile, '{"firstRunComplete":true}', $noBom)
}

$screen = if ($Monitor -eq 'primary') { [System.Windows.Forms.Screen]::PrimaryScreen }
    else { [System.Windows.Forms.Screen]::AllScreens | Where-Object { $_.DeviceName -like "*$Monitor" } | Select-Object -First 1 }
if (-not $screen) { throw "No monitor's device name ends in '$Monitor'." }
$area = $screen.WorkingArea
# The canvas has to be on screen down to its last strip, under the browser's toolbar.
$toolbarHeight = 76
$canvasWidth, $canvasHeight = if ($area.Width -ge 1920 -and $area.Height -ge 1080 + $toolbarHeight + 8) { 1920, 1080 } else { 1600, 900 }
if ($area.Width -lt $canvasWidth -or $area.Height -lt $canvasHeight + $toolbarHeight + 8) {
    throw "The monitor's working area is $($area.Width) x $($area.Height), too small for a $canvasWidth x $canvasHeight canvas."
}

$url = "http://127.0.0.1:$Port/scenes/synccheck.html?probe=0&n=$Steps&w=$canvasWidth&h=$canvasHeight&warmup=1&seconds=3600&label=synccheck-screen"
foreach ($parameter in $SceneParameters) { $url += "&$parameter" }
$started = Get-Date
$previous = @{}
foreach ($pair in $Environment) {
    $name, $value = $pair -split '=', 2
    $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $value, 'Process')
}
try {
    $launch = @{ ProfilePath = $ProfilePath; PassThru = $true }
    if ($KeepLog) { $launch.ErrorLog = $KeepLog }
    $process = & (Join-Path $root 'Fork\run.ps1') @launch $url
} finally {
    foreach ($name in $previous.Keys) { [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process') }
}

$unfinished = 0
$mixed = 0
$notTheScene = 0
$notInFront = 0
$framesSeen = @{}
$picturesOfTheScene = 0
$mostPointsNotTheScene = 0
try {
    $deadline = (Get-Date).AddSeconds(60)
    while ($process.MainWindowHandle -eq [IntPtr]::Zero -and -not $process.HasExited -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $process.Refresh()
    }
    if ($process.HasExited -or $process.MainWindowHandle -eq [IntPtr]::Zero) { throw 'The browser did not open a window.' }
    $window = $process.MainWindowHandle

    [LadybirdSyncCheck]::ShowWindow($window, 9) | Out-Null
    [LadybirdSyncCheck]::SetWindowPos($window, [IntPtr]::Zero, $area.X + 40, $area.Y + 40, 1280, 800, 0x0004) | Out-Null
    [LadybirdSyncCheck]::ShowWindow($window, 3) | Out-Null
    [LadybirdSyncCheck]::SetForegroundWindow($window) | Out-Null
    # Loading the page, the harness's idle tick measurement, and the first frames.
    Start-Sleep -Seconds 6

    $rect = New-Object LadybirdSyncCheck+RECT
    [LadybirdSyncCheck]::GetWindowRect($window, [ref] $rect) | Out-Null
    $width = $rect.Right - $rect.Left
    $height = $rect.Bottom - $rect.Top
    if ($width -lt $canvasWidth - 400 -or $height -lt $canvasHeight + $toolbarHeight) {
        throw "The window is $width x $height; it has to show the $canvasWidth x $canvasHeight canvas down to its last strip."
    }

    # Points well inside the canvas, which starts under the toolbar at the window's left edge. The top left corner
    # of the canvas holds the scene's text, so the columns start to the right of it.
    $columns = 0..11 | ForEach-Object { [int] ($canvasWidth * (480 + $_ * 75) / 1920) }
    $rows = 0..9 | ForEach-Object { $toolbarHeight + [int] ($canvasHeight * (104 + $_ * 95) / 1080) }
    $isOnTop = {
        foreach ($y in $rows[0], $rows[4], $rows[-1]) {
            foreach ($x in $columns[0], $columns[5], $columns[-1]) {
                if (-not [LadybirdSyncCheck]::IsOnTopAt($window, $rect.Left + $x, $rect.Top + $y)) { return $false }
            }
        }
        return $true
    }

    for ($capture = 1; $capture -le $Captures; ++$capture) {
        # A picture of the screen shows whatever window is on top. Unless that is the browser under test, before and
        # after the picture is taken, the picture is of somebody's other work: it is neither looked at nor kept.
        if ($From -eq 'screen' -and -not (& $isOnTop)) {
            ++$notInFront
            Start-Sleep -Milliseconds 150
            continue
        }
        $bitmap = New-Object System.Drawing.Bitmap $width, $height
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        if ($From -eq 'screen') {
            $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $bitmap.Size)
            if (-not (& $isOnTop)) {
                $graphics.Dispose()
                $bitmap.Dispose()
                ++$notInFront
                Start-Sleep -Milliseconds 150
                continue
            }
        } else {
            $deviceContext = $graphics.GetHdc()
            # 2 = PW_RENDERFULLCONTENT: the window as the window manager composes it, GPU-drawn content included.
            [LadybirdSyncCheck]::PrintWindow($window, $deviceContext, 2) | Out-Null
            $graphics.ReleaseHdc($deviceContext)
        }
        $graphics.Dispose()

        $red = 0
        $other = 0
        $greens = @{}
        foreach ($y in $rows) {
            foreach ($x in $columns) {
                $pixel = $bitmap.GetPixel($x, $y)
                if ($pixel.R -gt 100 -and $pixel.B -lt 100) { ++$red }
                elseif ($pixel.B -lt 200 -or $pixel.R -gt 30) { ++$other }
                else { $greens[[int] $pixel.G] = $true }
            }
        }
        # Neighbouring values are one frame's colour after rounding, not two frames.
        $values = @($greens.Keys | Sort-Object)
        $isMixed = $values.Count -gt 1 -and ($values[-1] - $values[0]) -gt 1

        $problem = ''
        if ($red -gt 0) { ++$unfinished; $problem = "unfinished ($red of $($columns.Count * $rows.Count) points red)" }
        elseif ($isMixed) { ++$mixed; $problem = "mixed (greens $($values -join ', '))" }
        elseif ($other -gt 0) { ++$notTheScene; $problem = "not the scene at $other points" }
        if ($other -gt $mostPointsNotTheScene) { $mostPointsNotTheScene = $other }
        if ($values.Count -gt 0 -and $other -eq 0) {
            ++$picturesOfTheScene
            $framesSeen[$values[0]] = $true
        }
        if ($problem) {
            Write-Host "   picture ${capture}: $problem"
            if ($KeepBadCaptures) {
                New-Item -ItemType Directory -Force $KeepBadCaptures | Out-Null
                # A maximized window reaches a few pixels onto the monitors next to it. Those are not kept.
                $kept = [System.Drawing.Rectangle]::Intersect(
                    (New-Object System.Drawing.Rectangle 0, 0, $width, $height),
                    (New-Object System.Drawing.Rectangle ($area.X - $rect.Left), ($area.Y - $rect.Top), $area.Width, $area.Height))
                $cropped = $bitmap.Clone($kept, $bitmap.PixelFormat)
                $cropped.Save((Join-Path $KeepBadCaptures "synccheck-$capture.png"), [System.Drawing.Imaging.ImageFormat]::Png)
                $cropped.Dispose()
            }
        }
        $bitmap.Dispose()
        Start-Sleep -Milliseconds 150
    }
} finally {
    if (-not $process.HasExited) {
        $process.CloseMainWindow() | Out-Null
        $process.WaitForExit(15000) | Out-Null
    }
    Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($bin, [StringComparison]::OrdinalIgnoreCase) -and $_.StartTime -ge $started } |
        ForEach-Object { try { $_.Kill() } catch { } }
}

$taken = $Captures - $notInFront
Write-Host "== $taken pictures: $unfinished showed an unfinished frame, $mixed showed two frames mixed, $notTheScene did not show the scene."
if ($notInFront -gt 0) { Write-Host "== $notInFront more were not taken, because another window was on top of the browser's." }
if ($notTheScene -gt 0) {
    # A few points: something of the browser's own covers part of the canvas, such as its offer to restore the tabs of
    # a run that was closed by force. All of them: the page is not there.
    Write-Host "== Where the scene was not shown, that was at up to $mostPointsNotTheScene of $($columns.Count * $rows.Count) points."
}
Write-Host "== The $picturesOfTheScene pictures of the scene showed $($framesSeen.Count) different frames."
if ($unfinished -gt 0 -or $mixed -gt 0) { Write-Host '== FAILED'; exit 1 }
if ($notTheScene -eq $taken) { Write-Host '== NOTHING CHECKED: the scene was not on screen'; exit 2 }
# The frame's number is in the green modulo 256, so pictures of a scene that runs do repeat a value now and then.
if ($picturesOfTheScene -ge 10 -and $framesSeen.Count -lt $picturesOfTheScene / 3) {
    Write-Host '== FAILED: the scene on screen hardly changed from picture to picture'
    exit 1
}
Write-Host '== ok'
exit 0
