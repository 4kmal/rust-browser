# Checks that "Restart to update" survives a quit that the user calls off: the card comes back after a page's "Leave
# this page?" prompt is answered with Stay, and after the downloads prompt is answered with Cancel, and the browser
# stays on its build each time. Then it lets the restart through and checks that it lands on the new build.
#
# The real browser runs from a temporary root, on -Monitor. Buttons are pressed through UI Automation. Browsers ask
# before a page is left only once the page has been clicked, so the script clicks the page once with the mouse, after
# checking that the point it clicks is in the test's window; the pointer is put back where it was. It reads window
# metadata only, never what is on screen. Downloads go to a Downloads folder inside the temporary root.
#
#   .\Fork\stable\tests\cancelled-quit.ps1                          packs Build\release first
#   .\Fork\stable\tests\cancelled-quit.ps1 -Package C:\x\oxide.zip  uses a package made already
#
# Needs the release tools: cargo build --release --manifest-path Fork\stable\Cargo.toml

[CmdletBinding()]
param(
    [string] $Package = '',
    [string] $Monitor = 'DISPLAY2',
    [switch] $KeepRoot
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
$tools = Join-Path $repo 'Build\stable-tools\release'
$releaseTool = Join-Path $tools 'oxide-release.exe'
$root = Join-Path $env:TEMP "oxide-quit-test-$(Get-Random)"
$work = Join-Path $root 'test'
$testHome = Join-Path $root 'home'
$downloads = Join-Path $testHome 'Downloads'
New-Item -ItemType Directory -Force $work, $downloads | Out-Null
$failures = [System.Collections.Generic.List[string]]::new()
# NB: On Windows the browser keeps a profile's sockets in %TEMP%\Oxide-profile-<hash>; the test's go with its root.
$runtimeFoldersBefore = @(Get-ChildItem $env:TEMP -Directory -Filter 'Oxide-profile-*' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })

function Test-That([bool] $condition, [string] $what) {
    if ($condition) { Write-Host "ok    $what" } else { Write-Host "FAIL  $what" -ForegroundColor Red; $failures.Add($what) }
}

# NB: The block runs in this function's scope, so its own variables must not be called $probe, $seconds or $what.
function Wait-For([int] $seconds, [string] $what, [scriptblock] $probe) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) {
        $value = & $probe
        if ($value) { return $value }
        Start-Sleep -Milliseconds 250
    }
    throw "timed out after $seconds s waiting for $what"
}

function Invoke-Tool([string[]] $arguments) {
    $output = & $releaseTool @arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw "oxide-release $($arguments[0]) failed: $output" }
    return ($output | Out-String | ConvertFrom-Json)
}

Add-Type -AssemblyName System.Windows.Forms, UIAutomationClient, UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class OxideQuitTestWindows {
    delegate bool EnumWindowsProc(IntPtr window, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowsProc callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int capacity);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr window, uint message, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("user32.dll")] static extern uint SendInput(uint count, Input[] inputs, int size);

    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] struct MouseInput { public int X, Y; public uint Data, Flags, Time; public IntPtr ExtraInfo; }
    // NB: The mouse member is the largest of INPUT's union on x64, so this is INPUT's size there, 40 bytes.
    [StructLayout(LayoutKind.Sequential)] struct Input { public uint Type; public MouseInput Mouse; }

    public class Window { public IntPtr Handle; public uint ProcessId; public string Title; }

    public static void BePerMonitorDpiAware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); }

    public static List<Window> Visible() {
        var windows = new List<Window>();
        EnumWindows((window, parameter) => {
            if (!IsWindowVisible(window)) return true;
            uint processId; GetWindowThreadProcessId(window, out processId);
            var title = new StringBuilder(512); GetWindowTextW(window, title, 512);
            windows.Add(new Window { Handle = window, ProcessId = processId, Title = title.ToString() });
            return true;
        }, IntPtr.Zero);
        return windows;
    }

    // Clicks the point at the given fractions of the window's width and height, only if that point shows the window
    // itself. Returns what it did.
    public static string ClickInside(IntPtr window, double across, double down) {
        Rect rect;
        if (!GetWindowRect(window, out rect)) return "no window rectangle";
        var point = new Point { X = rect.Left + (int)((rect.Right - rect.Left) * across), Y = rect.Top + (int)((rect.Bottom - rect.Top) * down) };
        var shown = GetAncestor(WindowFromPoint(point), 2);
        if (shown != window) return "another window covers the point " + point.X + "," + point.Y;
        Point before;
        GetCursorPos(out before);
        // NB: The window has to see the pointer arrive before the button goes down, or the press goes nowhere.
        SetCursorPos(point.X, point.Y);
        System.Threading.Thread.Sleep(150);
        var press = new Input[1]; press[0].Type = 0; press[0].Mouse.Flags = 0x0002;
        var release = new Input[1]; release[0].Type = 0; release[0].Mouse.Flags = 0x0004;
        var sent = SendInput(1, press, Marshal.SizeOf(typeof(Input)));
        System.Threading.Thread.Sleep(80);
        sent += SendInput(1, release, Marshal.SizeOf(typeof(Input)));
        System.Threading.Thread.Sleep(150);
        SetCursorPos(before.X, before.Y);
        return sent == 2 ? "clicked" : "SendInput sent " + sent + " of 2";
    }
}
'@
[OxideQuitTestWindows]::BePerMonitorDpiAware()

$automation = [System.Windows.Automation.AutomationElement]
$scope = [System.Windows.Automation.TreeScope]

function Get-BrowserWindow([int] $processId) {
    Wait-For 30 'the browser window' { [OxideQuitTestWindows]::Visible() | Where-Object { $_.ProcessId -eq $processId -and $_.Title } | Select-Object -First 1 }
}

function Move-ToMonitor($window) {
    $screen = [System.Windows.Forms.Screen]::AllScreens | Where-Object { $_.DeviceName.EndsWith($Monitor, [StringComparison]::OrdinalIgnoreCase) } | Select-Object -First 1
    if (-not $screen) { Write-Warning "no monitor $Monitor; the window stays where it opened"; return }
    $area = $screen.WorkingArea
    [OxideQuitTestWindows]::ShowWindow($window.Handle, 9) | Out-Null
    [OxideQuitTestWindows]::SetWindowPos($window.Handle, [IntPtr]::Zero, $area.X + 40, $area.Y + 40, [Math]::Min(1400, $area.Width - 80), [Math]::Min(900, $area.Height - 80), 0x0014) | Out-Null
}

# The first element with this name, among the descendants of the browser's windows (its dialogs are windows of their own).
function Find-Named([int] $processId, [string] $name) {
    $byProcess = [System.Windows.Automation.PropertyCondition]::new($automation::ProcessIdProperty, $processId)
    $byName = [System.Windows.Automation.PropertyCondition]::new($automation::NameProperty, $name)
    foreach ($top in $automation::RootElement.FindAll($scope::Children, $byProcess)) {
        if ($top.Current.Name -eq $name) { return $top }
        $found = $top.FindFirst($scope::Descendants, $byName)
        if ($found) { return $found }
    }
    return $null
}

# Presses the button with this name that is nearest the element named by $near: in the same dialog, where another
# button may have the same name elsewhere (the downloads list has Cancel buttons of its own).
function Invoke-NamedNear([int] $processId, [string] $near, [string] $name, [int] $seconds = 30) {
    $anchor = Wait-Named $processId $near $seconds
    $byName = [System.Windows.Automation.PropertyCondition]::new($automation::NameProperty, $name)
    $walker = [System.Windows.Automation.TreeWalker]::RawViewWalker
    $level = $walker.GetParent($anchor)
    for ($i = 0; $i -lt 4 -and $level; $i++) {
        $found = $level.FindFirst($scope::Descendants, $byName)
        if ($found) {
            $found.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
            return
        }
        $level = $walker.GetParent($level)
    }
    throw "no '$name' near '$near'"
}

function Wait-Named([int] $processId, [string] $name, [int] $seconds = 30) {
    Wait-For $seconds "'$name'" { Find-Named $processId $name }
}

function Invoke-Named([int] $processId, [string] $name, [int] $seconds = 30) {
    $element = Wait-Named $processId $name $seconds
    $element.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
}

function Test-Absent([int] $processId, [string] $name, [int] $seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) {
        if (-not (Find-Named $processId $name)) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

function Get-Requests([string] $path) {
    if (-not (Test-Path $requestLog)) { return 0 }
    @(Get-Content $requestLog | Where-Object { $_.EndsWith(" $path") }).Count
}

function Get-Status { Get-Content (Join-Path $root 'stable\status.json') -Raw | ConvertFrom-Json }
# NB: The launcher removes browser.json while it starts the browser again, so it may be missing for a moment.
function Get-BrowserPid {
    try { (Get-Content (Join-Path $root 'stable\browser.json') -Raw -ErrorAction Stop | ConvertFrom-Json).pid } catch { $null }
}

# Presses "Restart to update" and waits until the card is gone, which it is while the quit asks the pages.
function Press-RestartToUpdate([int] $processId) {
    Invoke-Named $processId 'Restart to update'
    Test-That (Test-Absent $processId 'Restart to update' 10) 'the card goes while the quit asks'
}

$server = $null
$launcher = $null
$completed = $false
$savedProfile = $env:USERPROFILE
try {
    if (-not $Package) {
        $Package = Join-Path $work 'oxide.zip'
        $packed = Invoke-Tool @('pack', '--build', (Join-Path $repo 'Build\release'), '--launcher', (Join-Path $tools 'Oxide.exe'),
            '--ca-bundle', (Join-Path $repo 'Fork\stable\certs\cacert.pem'), '--icon', (Join-Path $repo 'Fork\stable\assets\oxide.png'),
            '--icon', (Join-Path $repo 'Fork\stable\assets\oxide-private.png'), '--out', $Package)
        Write-Host "packed $($packed.files) files, $([Math]::Round($packed.size / 1MB)) MB"
    }
    $commit = (git -C $repo rev-parse HEAD).Trim()
    Set-Content -Path (Join-Path $work 'notes.txt') -Value @('Test release A') -Encoding utf8
    $publish = @('publish-local', '--root', $root, '--package', $Package, '--commit', $commit, '--branch', 'test', '--notes-file', (Join-Path $work 'notes.txt'), '--version-file', (Join-Path $repo 'Fork\stable\VERSION'))
    $a = (Invoke-Tool $publish).id
    $installed = Invoke-Tool @('install', '--root', $root, '--no-shortcuts', '--no-launch')
    Test-That ($installed.id -eq $a) "installed release $a"

    $portFile = Join-Path $work 'port.txt'; $requestLog = Join-Path $work 'requests.log'
    $server = Start-Process -FilePath python -ArgumentList '-I', (Join-Path $PSScriptRoot 'page-server.py'), $portFile, $requestLog -PassThru -WindowStyle Hidden
    $port = Wait-For 15 'the page server' { if (Test-Path $portFile) { (Get-Content $portFile -Raw).Trim() } }

    # The browser saves downloads in the Downloads folder of USERPROFILE, which is the test's own.
    $env:USERPROFILE = $testHome
    $launcherPath = Join-Path $root 'stable\app\Oxide.exe'
    $launcher = Start-Process -FilePath $launcherPath -ArgumentList "http://127.0.0.1:$port/leave" -PassThru
    $browserFile = Join-Path $root 'stable\browser.json'
    $browserPid = Wait-For 90 'the browser to be up' { if (Test-Path $browserFile) { Get-BrowserPid } }
    $env:USERPROFILE = $savedProfile
    $window = Get-BrowserWindow $browserPid
    Move-ToMonitor $window
    Wait-For 30 'the page that asks before it is left' { (Get-Requests '/leave') -ge 1 } | Out-Null
    Start-Sleep -Seconds 2

    # A new profile opens its welcome page in front of the page the browser was started with.
    $byTabName = [System.Windows.Automation.AndCondition]::new(
        [System.Windows.Automation.PropertyCondition]::new($automation::NameProperty, 'Oxide test /leave'),
        [System.Windows.Automation.PropertyCondition]::new($automation::ControlTypeProperty, [System.Windows.Automation.ControlType]::TabItem))
    $tab = Wait-For 15 'the page''s tab' { $automation::FromHandle($window.Handle).FindFirst($scope::Descendants, $byTabName) }
    $tab.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Wait-For 10 'the page''s tab to be in front' { $tab.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Current.IsSelected } | Out-Null
    Start-Sleep -Seconds 1

    # Browsers ask before a page is left only once the page has been clicked. The click also starts the download.
    [OxideQuitTestWindows]::SetWindowPos($window.Handle, [IntPtr]::new(-1), 0, 0, 0, 0, 0x0003) | Out-Null
    $clicked = [OxideQuitTestWindows]::ClickInside($window.Handle, 0.5, 0.7)
    [OxideQuitTestWindows]::SetWindowPos($window.Handle, [IntPtr]::new(-2), 0, 0, 0, 0, 0x0013) | Out-Null
    Test-That ($clicked -eq 'clicked') "the page was clicked ($clicked)"
    Wait-For 15 'the page to see the click' { (Get-Requests '/clicked') -ge 1 } | Out-Null
    Wait-For 30 'the download to start' { (Get-Requests '/download') -ge 1 } | Out-Null
    Wait-For 30 'the download''s file' { Get-ChildItem $downloads -File -ErrorAction SilentlyContinue | Select-Object -First 1 } | Out-Null
    Test-That $true 'a download that cannot be resumed is running'

    Set-Content -Path (Join-Path $work 'notes.txt') -Value @('Test release B') -Encoding utf8
    $b = (Invoke-Tool $publish).id
    Wait-For 120 "release $b to be ready" { (Get-Status).ready.id -eq $b } | Out-Null
    Wait-Named $browserPid 'Restart to update' | Out-Null
    Test-That $true 'the update card shows'

    # 1. The page asks, and the user stays.
    Press-RestartToUpdate $browserPid
    Invoke-Named $browserPid 'Stay' 15
    Test-That ($null -ne (Wait-Named $browserPid 'Restart to update' 15)) 'the card is back after Stay'
    Test-That ((Get-BrowserPid) -eq $browserPid -and -not $launcher.HasExited) 'the browser stayed on its build after Stay'

    # 2. The page agrees to be left, and the user cancels at the downloads prompt.
    Press-RestartToUpdate $browserPid
    Invoke-Named $browserPid 'Leave' 15
    Invoke-NamedNear $browserPid 'Quit and Cancel Downloads' 'Cancel' 15
    Test-That ($null -ne (Wait-Named $browserPid 'Restart to update' 15)) 'the card is back after the downloads prompt is cancelled'
    Test-That ((Get-BrowserPid) -eq $browserPid -and -not $launcher.HasExited) 'the browser stayed on its build after Cancel'
    Test-That ((Get-Status).current.id -eq $a) "status.json still names release $a"

    # 3. The page agrees, the download is given up, and the restart goes through.
    Press-RestartToUpdate $browserPid
    Invoke-Named $browserPid 'Leave' 15
    Invoke-Named $browserPid 'Quit and Cancel Downloads' 15
    $newPid = Wait-For 120 'the browser on the new build' { $id = Get-BrowserPid; if ($id -and $id -ne $browserPid) { $id } }
    $newBrowser = Get-CimInstance Win32_Process -Filter "ProcessId = $newPid"
    Test-That ($newBrowser.ExecutablePath -eq (Join-Path $root "stable\app\versions\$b\bin\ladybird.exe")) 'the browser restarted on the new build'
    Test-That ($newBrowser.ParentProcessId -eq $launcher.Id) 'the same launcher started it'
    $window = Get-BrowserWindow $newPid
    Test-That ($null -ne (Wait-Named $newPid 'Oxide restarted on a new build' 30)) 'the new build says it restarted on a new build'

    # The restored page has not been clicked in this process, so it closes without asking.
    [OxideQuitTestWindows]::PostMessageW($window.Handle, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    $ended = $launcher.WaitForExit(60000)
    Test-That $ended 'closing the window ends the launcher'
    if ($ended) { Test-That ($launcher.ExitCode -eq 0) "the launcher ended with 0 ($($launcher.ExitCode))" }
    Start-Sleep -Seconds 2
    $left = @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) })
    Test-That ($left.Count -eq 0) "no process of the install is left ($(@($left | ForEach-Object { $_.Name }) -join ', '))"
    $completed = $true
}
finally {
    $env:USERPROFILE = $savedProfile
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
    if ($launcher -and -not $launcher.HasExited) {
        Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) } |
            ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    }
    Write-Host "logs: $(Join-Path $root 'stable\logs')"
    if (-not $KeepRoot -and $completed -and $failures.Count -eq 0) {
        Start-Sleep -Seconds 1
        Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
        Get-ChildItem $env:TEMP -Directory -Filter 'Oxide-profile-*' -ErrorAction SilentlyContinue | Where-Object { $runtimeFoldersBefore -notcontains $_.FullName -and -not (Get-ChildItem -Force $_.FullName | Where-Object Name -ne 'startup.lock') } |
            Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    } else {
        Write-Host "the install is kept at $root"
    }
}

if ($failures.Count -gt 0) { Write-Host "$($failures.Count) check(s) failed" -ForegroundColor Red; exit 1 }
Write-Host 'all checks passed'
