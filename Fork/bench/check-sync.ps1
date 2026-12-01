# Looks at what is on screen while scenes\synccheck.html runs, and counts pictures that show an unfinished frame.
#
#   .\Fork\bench\check-sync.ps1
#   .\Fork\bench\check-sync.ps1 -Environment 'LADYBIRD_WEBGL_SYNC=none'      # must fail: nothing orders the devices
#   .\Fork\bench\check-sync.ps1 -Environment 'LADYBIRD_WEBGL_SYNC=finish'    # the old way, must pass
#
# collect.py must be running. The scene clears every frame to red and paints over it, strip by strip, with a slow
# shader in a colour without red, whose green says which frame it is. So in a picture of the window, red means a frame
# was shown before the GPU had finished it, and two different greens mean it was shown with part of an older frame.
#
# The pictures are taken of the browser's own window, on the primary monitor.

param(
    [int] $Captures = 40,
    [int] $Steps = 32,
    [string[]] $Environment = @(),
    [string] $ProfilePath = 'C:\lb-profile-bench',
    [int] $Port = 8377,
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

$url = "http://127.0.0.1:$Port/scenes/synccheck.html?probe=0&n=$Steps&warmup=1&seconds=3600&label=synccheck-screen"
$started = Get-Date
$previous = @{}
foreach ($pair in $Environment) {
    $name, $value = $pair -split '=', 2
    $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $value, 'Process')
}
try {
    $process = & (Join-Path $root 'Fork\run.ps1') -ProfilePath $ProfilePath -PassThru $url
} finally {
    foreach ($name in $previous.Keys) { [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process') }
}

$unfinished = 0
$mixed = 0
$notTheScene = 0
try {
    $deadline = (Get-Date).AddSeconds(60)
    while ($process.MainWindowHandle -eq [IntPtr]::Zero -and -not $process.HasExited -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $process.Refresh()
    }
    if ($process.HasExited -or $process.MainWindowHandle -eq [IntPtr]::Zero) { throw 'The browser did not open a window.' }
    $window = $process.MainWindowHandle

    $area = ([System.Windows.Forms.Screen]::PrimaryScreen).WorkingArea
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
    if ($width -lt 1500 -or $height -lt 1150) { throw "The window is $width x $height; it has to show the 1920 x 1080 canvas down to its last strip." }

    # Points well inside the canvas, which starts under the toolbar at the window's left edge. The top left corner
    # of the canvas holds the scene's text, so the columns start to the right of it.
    $columns = 0..11 | ForEach-Object { 480 + $_ * 75 }
    $rows = 0..9 | ForEach-Object { 180 + $_ * 95 }

    for ($capture = 1; $capture -le $Captures; ++$capture) {
        $bitmap = New-Object System.Drawing.Bitmap $width, $height
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $deviceContext = $graphics.GetHdc()
        # 2 = PW_RENDERFULLCONTENT: the window as the window manager composes it, GPU-drawn content included.
        [LadybirdSyncCheck]::PrintWindow($window, $deviceContext, 2) | Out-Null
        $graphics.ReleaseHdc($deviceContext)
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
        if ($problem) {
            Write-Host "   picture ${capture}: $problem"
            if ($KeepBadCaptures) {
                New-Item -ItemType Directory -Force $KeepBadCaptures | Out-Null
                $bitmap.Save((Join-Path $KeepBadCaptures "synccheck-$capture.png"), [System.Drawing.Imaging.ImageFormat]::Png)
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

Write-Host "== $Captures pictures: $unfinished showed an unfinished frame, $mixed showed two frames mixed, $notTheScene did not show the scene."
if ($unfinished -gt 0 -or $mixed -gt 0) { Write-Host '== FAILED'; exit 1 }
if ($notTheScene -eq $Captures) { Write-Host '== NOTHING CHECKED: the scene was not on screen'; exit 2 }
Write-Host '== ok'
exit 0
