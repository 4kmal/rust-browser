# Runs the benchmark scenes in a real window of the browser built by build.ps1, on one monitor, several times.
#
#   .\Fork\bench\run-suite.ps1 -Label baseline-180hz
#   .\Fork\bench\run-suite.ps1 -Label baseline-60hz -Monitor DISPLAY2
#   .\Fork\bench\run-suite.ps1 -Label tune -Runs 1 -Seconds 4 -Loads 'n.drawcalls=8000', 'n.fillrate=64'
#   .\Fork\bench\run-suite.ps1 -Label cpu-painting -BrowserArgs '--force-cpu-painting'
#   .\Fork\bench\run-suite.ps1 -Label chrome-180hz -ChromeExe 'C:\Program Files\Google\Chrome\Application\chrome.exe'
#
# collect.py must be running. Each run starts the browser afresh, puts its window on the chosen monitor, maximizes it,
# waits for every scene to report, and closes the browser again. Leave the window in front until the script is done:
# browsers stop drawing pages that cannot be seen.
#
# -ChromeExe measures Chrome (or another Chromium browser) instead, as a reference for what this PC can do. It runs
# with a profile folder of its own, as a separate copy next to any Chrome that is already open: that Chrome's windows,
# tabs and profile are not touched.
#
# Next to the results, results\conditions\<label>.jsonl records what each run was measured under: the monitor and
# its refresh rate, how busy the PC was, how many passes a second Windows' window manager was making (the most frames
# a second that anything can show: see window-manager.py), and the commit that was built.
#
# A scene reports the rate of its page's animation frames. The browser is started with a log of its own
# (--stats-log-dir, in results\logs\stats\<label>) that has every frame its GPU process hands to Windows to show in
# the window, and collect.py adds how many there were while the scene was measured to the scene's result. With
# -OnScreen it also adds how often the monitor's picture changed meanwhile, which is counted past the browser and so
# means the same for Chrome, and for every way this browser has of handing its frames to Windows.

param(
    [Parameter(Mandatory = $true)] [string] $Label,
    [string] $Monitor = 'primary',
    [int] $Runs = 3,
    [int] $Seconds = 12,
    [int] $Warmup = 3,
    [string[]] $Scenes = @('pacing', 'drawcalls', 'batched', 'instanced', 'fillrate', 'postfx', 'uploads'),
    # Per-scene parameters, such as 'n.drawcalls=8000' (see harness.js).
    [string[]] $Loads = @(),
    [string[]] $BrowserArgs = @(),
    # Environment variables for the browser, such as 'LADYBIRD_WEBGL_SYNC=finish'. They are recorded with the run.
    [string[]] $Environment = @(),
    # Also count how often the monitor's picture changes while each scene is measured (see on-screen.py). The
    # monitor should show nothing but the browser's window, as every window on it counts.
    [switch] $OnScreen,
    # Keep what the browser prints in results\logs\<label>-run<N>.log (not for -ChromeExe).
    [switch] $KeepLog,
    [string] $ChromeExe = '',
    # Default: C:\lb-profile-bench, or C:\lb-profile-bench-chrome with -ChromeExe.
    [string] $ProfilePath = '',
    [int] $Port = 8377
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'Build\release\bin'
$useChrome = $ChromeExe -ne ''
if ($useChrome -and -not (Test-Path $ChromeExe)) { throw "$ChromeExe does not exist." }
if (-not $ProfilePath) { $ProfilePath = if ($useChrome) { 'C:\lb-profile-bench-chrome' } else { 'C:\lb-profile-bench' } }
$results = Join-Path $PSScriptRoot 'results'
$resultFile = Join-Path $results "$Label.jsonl"
$conditionsFile = Join-Path $results "conditions\$Label.jsonl"
$statsDirectory = Join-Path $results "logs\stats\$Label"

if ($Label -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]*$') { throw 'Use only letters, digits, dots, dashes and underscores in the label.' }

try {
    Invoke-WebRequest -Uri "http://127.0.0.1:$Port/index.html" -UseBasicParsing -TimeoutSec 5 | Out-Null
} catch {
    throw "collect.py does not answer on port $Port. Start it first: python Fork\bench\collect.py"
}

Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class LadybirdBenchWindow {
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DEVMODE {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
        public short dmSpecVersion; public short dmDriverVersion; public short dmSize; public short dmDriverExtra;
        public int dmFields; public int dmPositionX; public int dmPositionY; public int dmDisplayOrientation;
        public int dmDisplayFixedOutput;
        public short dmColor; public short dmDuplex; public short dmYResolution; public short dmTTOption;
        public short dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
        public short dmLogPixels; public int dmBitsPerPel; public int dmPelsWidth; public int dmPelsHeight;
        public int dmDisplayFlags; public int dmDisplayFrequency;
        public int dmICMMethod; public int dmICMIntent; public int dmMediaType; public int dmDitherType;
        public int dmReserved1; public int dmReserved2; public int dmPanningWidth; public int dmPanningHeight;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool EnumDisplaySettingsW(string device, int mode, ref DEVMODE result);

    public static int[] CurrentMode(string device) {
        DEVMODE mode = new DEVMODE();
        mode.dmSize = (short)Marshal.SizeOf(typeof(DEVMODE));
        if (!EnumDisplaySettingsW(device, -1, ref mode))
            return new int[] { 0, 0, 0 };
        return new int[] { mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency };
    }
}
'@

$screens = [System.Windows.Forms.Screen]::AllScreens
if ($Monitor -eq 'primary') {
    $screen = $screens | Where-Object { $_.Primary } | Select-Object -First 1
} else {
    $screen = $screens | Where-Object { $_.DeviceName.EndsWith($Monitor, [StringComparison]::OrdinalIgnoreCase) } | Select-Object -First 1
}
if (-not $screen) { throw "No monitor matches '$Monitor'. There are: $(($screens | ForEach-Object { $_.DeviceName }) -join ', ')" }
$mode = [LadybirdBenchWindow]::CurrentMode($screen.DeviceName)
Write-Host ("== Monitor {0}: {1} x {2} at {3} Hz" -f $screen.DeviceName, $mode[0], $mode[1], $mode[2])

function Get-CpuLoad {
    [math]::Round((Get-CimInstance Win32_Processor | Measure-Object -Property LoadPercentage -Average).Average)
}

# How many passes a second Windows' window manager makes, which no browser can show more frames than (see
# window-manager.py). 0 when it could not be measured.
function Get-WindowManagerPace {
    try {
        $pace = (& python (Join-Path $PSScriptRoot 'window-manager.py') 2 --json) | ConvertFrom-Json
        if ($pace) { return $pace.passesPerSecond }
    } catch { }
    return 0
}

function Get-LineCount([string] $path) {
    if (-not (Test-Path $path)) { return 0 }
    return @(Get-Content $path | Where-Object { $_.Trim() }).Count
}

function Get-Commit {
    $commit = (& git -C $root rev-parse --short=11 HEAD)
    # Changes to this fork's scripts and benchmark do not make the browser a different build.
    $dirty = (& git -C $root status --porcelain --untracked-files=no -- . ':!Fork')
    if ($dirty) { return "$commit-modified" }
    return "$commit"
}

# A profile that has never been used opens a welcome tab in front of the page, and a tab in the background gets no
# animation frames. Mark the first run as done: the same flag the welcome page's button sets.
$settingsFile = Join-Path $ProfilePath 'config\Settings.json'
$noBom = New-Object System.Text.UTF8Encoding($false)
if ($useChrome) {
    # Chrome's own first-run screens are switched off on its command line instead.
} elseif (Test-Path $settingsFile) {
    $settings = [System.IO.File]::ReadAllText($settingsFile)
    if ($settings -match '"firstRunComplete"\s*:\s*false') {
        [System.IO.File]::WriteAllText($settingsFile, ($settings -replace '"firstRunComplete"\s*:\s*false', '"firstRunComplete":true'), $noBom)
    }
} else {
    New-Item -ItemType Directory -Force (Split-Path -Parent $settingsFile) | Out-Null
    [System.IO.File]::WriteAllText($settingsFile, '{"firstRunComplete":true}', $noBom)
}

$query = @("label=$Label", "seconds=$Seconds", "warmup=$Warmup", "suite=$($Scenes -join ',')", 'i=0') + $Loads
$url = "http://127.0.0.1:$Port/scenes/$($Scenes[0]).html?" + ($query -join '&')
# Per scene: the idle tick probe, warm-up, measurement, and the pause before the next scene, with room to spare.
$timeoutSeconds = $Scenes.Count * ($Seconds + $Warmup + 20) + 60
if ($useChrome) {
    $browser = "chrome $((Get-Item $ChromeExe).VersionInfo.ProductVersion)"
    $commit = ''
} else {
    $browser = 'ladybird (this build)'
    $commit = Get-Commit
}
New-Item -ItemType Directory -Force (Split-Path -Parent $conditionsFile) | Out-Null

for ($run = 1; $run -le $Runs; ++$run) {
    $before = Get-LineCount $resultFile
    $loadBefore = Get-CpuLoad
    $windowManagerPace = Get-WindowManagerPace
    $started = Get-Date
    Write-Host "== Run $run of $Runs (PC at $loadBefore% CPU, window manager at $windowManagerPace passes a second)"
    if ($windowManagerPace -gt 0 -and $windowManagerPace -lt $mode[2] / 2) {
        Write-Host "== NOTE: The window manager is slow, so the screen shows about $windowManagerPace frames a second at most, whatever the browser does."
    }

    # With -OnScreen, on-screen.py logs every change of the monitor's picture for as long as the browser runs, and
    # collect.py adds how many there were while a scene was measured to the scene's result.
    $recorder = $null
    if ($OnScreen) {
        New-Item -ItemType Directory -Force $statsDirectory | Out-Null
        $screenLog = Join-Path $statsDirectory 'screen.log'
        if (Test-Path $screenLog) { Remove-Item $screenLog -Confirm:$false }
        $recorderErrors = Join-Path $statsDirectory 'screen-errors.log'
        $recorder = Start-Process -FilePath python -ArgumentList @((Join-Path $PSScriptRoot 'on-screen.py'), $screen.DeviceName, $screenLog, '--log') -PassThru -WindowStyle Hidden -RedirectStandardError $recorderErrors
    }
    $recorderStopped = $false

    try {
        if ($useChrome) {
            # A profile folder of its own makes this a separate Chrome, instead of a new window of one already running.
            # Chrome stops drawing a window that another window covers; the two switches after --new-window keep it
            # drawing, so that a run survives someone using the PC meanwhile.
            $launchArgs = @("--user-data-dir=$ProfilePath", '--no-first-run', '--no-default-browser-check', '--new-window',
                '--disable-features=CalculateNativeWinOcclusion', '--disable-backgrounding-occluded-windows') + @($BrowserArgs) + @($url)
            $process = Start-Process -FilePath $ChromeExe -ArgumentList $launchArgs -PassThru
        } else {
            # NB: Only this run's log, so that collect.py takes the frames of this start of the browser.
            New-Item -ItemType Directory -Force $statsDirectory | Out-Null
            Get-ChildItem $statsDirectory -Filter '*.jsonl' | Remove-Item -Confirm:$false
            $launchArgs = @("--stats-log-dir=$statsDirectory") + @($BrowserArgs) + @($url)
            $logFile = ''
            if ($KeepLog) {
                $logFile = Join-Path $results "logs\$Label-run$run.log"
                New-Item -ItemType Directory -Force (Split-Path -Parent $logFile) | Out-Null
            }
            # The browser inherits this script's environment, so the variables are set here just while it starts.
            $previous = @{}
            foreach ($pair in $Environment) {
                $name, $value = $pair -split '=', 2
                $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
                [Environment]::SetEnvironmentVariable($name, $value, 'Process')
            }
            try {
                $process = & (Join-Path $root 'Fork\run.ps1') -ProfilePath $ProfilePath -PassThru -ErrorLog $logFile @launchArgs
            } finally {
                foreach ($name in $previous.Keys) { [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process') }
            }
        }

        $deadline = (Get-Date).AddSeconds(60)
        while ($process.MainWindowHandle -eq [IntPtr]::Zero -and -not $process.HasExited -and (Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 250
            $process.Refresh()
        }
        if ($process.HasExited) { throw "The browser exited straight away with code $($process.ExitCode)." }
        if ($process.MainWindowHandle -eq [IntPtr]::Zero) { throw 'The browser did not open a window within a minute.' }

        $window = $process.MainWindowHandle
        $area = $screen.WorkingArea
        [LadybirdBenchWindow]::ShowWindow($window, 9) | Out-Null    # restore, so that it can be moved
        [LadybirdBenchWindow]::SetWindowPos($window, [IntPtr]::Zero, $area.X + 40, $area.Y + 40, 1280, 800, 0x0004) | Out-Null
        [LadybirdBenchWindow]::ShowWindow($window, 3) | Out-Null    # maximize on that monitor
        [LadybirdBenchWindow]::SetForegroundWindow($window) | Out-Null

        $deadline = (Get-Date).AddSeconds($timeoutSeconds)
        $lostFront = $false
        while ((Get-LineCount $resultFile) -lt ($before + $Scenes.Count) -and -not $process.HasExited -and (Get-Date) -lt $deadline) {
            Start-Sleep -Seconds 2
            if ([LadybirdBenchWindow]::GetForegroundWindow() -ne $window) { $lostFront = $true }
        }
    } finally {
        # A recorder that stopped by itself counted nothing from then on, and the results lack the count or have it low.
        if ($recorder -and $recorder.HasExited) { $recorderStopped = $true }
        if ($recorder -and -not $recorder.HasExited) { Stop-Process -Id $recorder.Id -Force -ErrorAction SilentlyContinue }
    }
    $received = (Get-LineCount $resultFile) - $before
    $loadAfter = Get-CpuLoad
    $crashed = $process.HasExited

    if (-not $process.HasExited) {
        $process.CloseMainWindow() | Out-Null
        $process.WaitForExit(15000) | Out-Null
    }
    if ($useChrome) {
        # Processes that outlived the window. Only ones started with this run's profile folder: the user's own Chrome
        # is a different set of processes and is never touched.
        Get-CimInstance Win32_Process -Filter "Name = '$(Split-Path -Leaf $ChromeExe)'" |
            Where-Object { $_.CommandLine -and $_.CommandLine.Contains("--user-data-dir=$ProfilePath") } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    } else {
        # Helper processes that outlived the window. Only ones from this build's folder that started during this run:
        # an installed Ladybird, or another copy of this build, is never touched.
        Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($bin, [StringComparison]::OrdinalIgnoreCase) -and $_.StartTime -ge $started } |
            ForEach-Object { try { $_.Kill() } catch { } }
    }

    $conditions = [ordered]@{
        label = $Label; run = $run; when = $started.ToUniversalTime().ToString('o'); browser = $browser; commit = $commit
        monitor = $screen.DeviceName; monitorWidth = $mode[0]; monitorHeight = $mode[1]; monitorHz = $mode[2]
        cpuLoadBefore = $loadBefore; cpuLoadAfter = $loadAfter; windowManagerPassesPerSecond = $windowManagerPace
        scenesExpected = $Scenes.Count; scenesReceived = $received
        anotherWindowWasInFront = $lostFront; browserExitedEarly = $crashed
        browserArgs = @($BrowserArgs); environment = @($Environment); loads = @($Loads); seconds = $Seconds; warmup = $Warmup
        onScreen = [bool] $OnScreen; onScreenRecorderStopped = $recorderStopped
    }
    [System.IO.File]::AppendAllText($conditionsFile, (($conditions | ConvertTo-Json -Compress) + "`n"), $noBom)

    $note = ''
    if ($crashed) { $note += '  THE BROWSER EXITED DURING THE RUN.' }
    if ($lostFront) { $note += '  Another window was in front at some point.' }
    if ($recorderStopped) { $note += "  on-screen.py stopped by itself, so the count on screen is missing or low: see $recorderErrors." }
    Write-Host "== Run ${run}: $received of $($Scenes.Count) scenes reported (PC at $loadAfter% CPU).$note"
}

& python (Join-Path $PSScriptRoot 'summarize.py') $Label
