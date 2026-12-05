# Installs a release of the real browser into a temporary root and checks the stable app end to end: the launcher
# starts the browser hidden-console and as its child, the windows carry the app's taskbar identity, a second launch is
# handed over, and "Restart to update" (pressed through UI Automation) restarts it on a newer release with its tabs.
# It reads window metadata only, never what is on screen, and moves the browser's window to -Monitor.
#
#   .\Fork\stable\tests\real-browser.ps1                          packs Build\release first
#   .\Fork\stable\tests\real-browser.ps1 -Package C:\x\oxide.zip  uses a package made already
#
# Needs the release tools: cargo build --release --manifest-path Fork\stable\Cargo.toml

[CmdletBinding()]
param(
    [string] $Package = '',
    [string] $Monitor = 'DISPLAY2',
    [switch] $SkipUpdate,
    [switch] $KeepRoot
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
$tools = Join-Path $repo 'Build\stable-tools\release'
$releaseTool = Join-Path $tools 'oxide-release.exe'
$root = Join-Path $env:TEMP "oxide-real-test-$(Get-Random)"
$work = Join-Path $root 'test'
New-Item -ItemType Directory -Force $work | Out-Null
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

public static class OxideTestWindows {
    delegate bool EnumWindowsProc(IntPtr window, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowsProc callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder name, int capacity);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int capacity);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr window, uint message, IntPtr w, IntPtr l);

    [ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPropertyStore {
        int GetCount(out uint count);
        int GetAt(uint index, out PropertyKey key);
        int GetValue(ref PropertyKey key, out PropVariant value);
        int SetValue(ref PropertyKey key, ref PropVariant value);
        int Commit();
    }
    [StructLayout(LayoutKind.Sequential)] struct PropertyKey { public Guid FormatId; public uint PropertyId; }
    [StructLayout(LayoutKind.Explicit)] struct PropVariant { [FieldOffset(0)] public ushort Type; [FieldOffset(8)] public IntPtr Pointer; [FieldOffset(16)] public IntPtr Padding; }
    [DllImport("shell32.dll")] static extern int SHGetPropertyStoreForWindow(IntPtr window, ref Guid interfaceId, [MarshalAs(UnmanagedType.Interface)] out IPropertyStore store);
    [DllImport("ole32.dll")] static extern int PropVariantClear(ref PropVariant value);

    public class Window { public IntPtr Handle; public uint ProcessId; public string Class; public string Title; }

    public static List<Window> Visible() {
        var windows = new List<Window>();
        EnumWindows((window, parameter) => {
            if (!IsWindowVisible(window)) return true;
            uint processId; GetWindowThreadProcessId(window, out processId);
            var name = new StringBuilder(256); GetClassNameW(window, name, 256);
            var title = new StringBuilder(512); GetWindowTextW(window, title, 512);
            windows.Add(new Window { Handle = window, ProcessId = processId, Class = name.ToString(), Title = title.ToString() });
            return true;
        }, IntPtr.Zero);
        return windows;
    }

    public static string AppUserModelId(IntPtr window) {
        var interfaceId = new Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99");
        IPropertyStore store;
        if (SHGetPropertyStoreForWindow(window, ref interfaceId, out store) != 0) return null;
        var key = new PropertyKey { FormatId = new Guid("9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3"), PropertyId = 5 };
        PropVariant value;
        if (store.GetValue(ref key, out value) != 0) return null;
        string id = value.Type == 31 ? Marshal.PtrToStringUni(value.Pointer) : null;
        PropVariantClear(ref value);
        return id;
    }
}
'@

function Get-Tree([int] $processId) {
    $all = Get-CimInstance Win32_Process | Select-Object ProcessId, ParentProcessId, Name, ExecutablePath
    $ids = [System.Collections.Generic.HashSet[int]]::new(); [void]$ids.Add($processId)
    do {
        $added = $false
        foreach ($process in $all) { if ($ids.Contains([int]$process.ParentProcessId) -and $ids.Add([int]$process.ProcessId)) { $added = $true } }
    } while ($added)
    return $all | Where-Object { $ids.Contains([int]$_.ProcessId) }
}

function Get-BrowserWindow([int] $processId) {
    Wait-For 30 'the browser window' { [OxideTestWindows]::Visible() | Where-Object { $_.ProcessId -eq $processId -and $_.Title } | Select-Object -First 1 }
}

function Move-ToMonitor($window) {
    $screen = [System.Windows.Forms.Screen]::AllScreens | Where-Object { $_.DeviceName.EndsWith($Monitor, [StringComparison]::OrdinalIgnoreCase) } | Select-Object -First 1
    if (-not $screen) { Write-Warning "no monitor $Monitor; the window stays where it opened"; return }
    $area = $screen.WorkingArea
    [OxideTestWindows]::ShowWindow($window.Handle, 9) | Out-Null
    [OxideTestWindows]::SetWindowPos($window.Handle, [IntPtr]::Zero, $area.X + 40, $area.Y + 40, [Math]::Min(1400, $area.Width - 80), [Math]::Min(900, $area.Height - 80), 0x0014) | Out-Null
}

function Find-Element($window, [string] $name, [int] $seconds = 20) {
    $element = [System.Windows.Automation.AutomationElement]::FromHandle($window.Handle)
    $byName = [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty, $name)
    Wait-For $seconds "'$name' in the window" { $element.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $byName) }
}

function Test-Element($window, [string] $name, [int] $seconds = 20) {
    try { return $null -ne (Find-Element $window $name $seconds) } catch { return $false }
}

# The names of the window's tabs, as UI Automation sees them.
function Get-TabNames($window) {
    $element = [System.Windows.Automation.AutomationElement]::FromHandle($window.Handle)
    $tabs = [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::TabItem)
    @($element.FindAll([System.Windows.Automation.TreeScope]::Descendants, $tabs) | ForEach-Object { $_.Current.Name })
}

function Get-Requests([string] $path) {
    if (-not (Test-Path $requestLog)) { return 0 }
    @(Get-Content $requestLog | Where-Object { $_.EndsWith(" $path") }).Count
}

function Get-Status { Get-Content (Join-Path $root 'stable\status.json') -Raw | ConvertFrom-Json }

function Get-ExpectedAppUserModelId {
    $text = $root.ToLowerInvariant().TrimEnd('\', '/')
    $hash = [System.Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($text))
    'Oxide.Browser.' + (($hash[0..3] | ForEach-Object { $_.ToString('x2') }) -join '')
}

$server = $null
$launcher = $null
$completed = $false
try {
    if (-not $Package) {
        $Package = Join-Path $work 'oxide.zip'
        $packed = Invoke-Tool @('pack', '--build', (Join-Path $repo 'Build\release'), '--launcher', (Join-Path $tools 'Oxide.exe'),
            '--ca-bundle', (Join-Path $repo 'Fork\stable\certs\cacert.pem'), '--icon', (Join-Path $repo 'Fork\stable\assets\oxide.png'),
            '--icon', (Join-Path $repo 'Fork\stable\assets\oxide-private.png'), '--out', $Package)
        Write-Host "packed $($packed.files) files, $([Math]::Round($packed.size / 1MB)) MB"
    }
    $commit = (git -C $repo rev-parse HEAD).Trim()
    Set-Content -Path (Join-Path $work 'notes.txt') -Value @('Test release A', 'Second note') -Encoding utf8
    $publish = @('publish-local', '--root', $root, '--package', $Package, '--commit', $commit, '--branch', 'test', '--notes-file', (Join-Path $work 'notes.txt'), '--version-file', (Join-Path $repo 'Fork\stable\VERSION'))
    $a = (Invoke-Tool $publish).id
    $installed = Invoke-Tool @('install', '--root', $root, '--no-shortcuts', '--no-launch')
    Test-That ($installed.id -eq $a) "installed release $a"

    $portFile = Join-Path $work 'port.txt'; $requestLog = Join-Path $work 'requests.log'
    $server = Start-Process -FilePath python -ArgumentList '-I', (Join-Path $PSScriptRoot 'page-server.py'), $portFile, $requestLog -PassThru -WindowStyle Hidden
    $port = Wait-For 15 'the page server' { if (Test-Path $portFile) { (Get-Content $portFile -Raw).Trim() } }

    $before = [System.Collections.Generic.HashSet[long]]::new()
    foreach ($window in [OxideTestWindows]::Visible()) { [void]$before.Add($window.Handle.ToInt64()) }
    $launcherPath = Join-Path $root 'stable\app\Oxide.exe'
    $launcher = Start-Process -FilePath $launcherPath -ArgumentList "http://127.0.0.1:$port/first" -PassThru
    $browserFile = Join-Path $root 'stable\browser.json'
    $browserPid = Wait-For 90 'the browser to be up' { if (Test-Path $browserFile) { (Get-Content $browserFile -Raw | ConvertFrom-Json).pid } }
    $window = Get-BrowserWindow $browserPid
    Move-ToMonitor $window

    # Phase 1: how the browser runs under the launcher.
    $browser = Get-CimInstance Win32_Process -Filter "ProcessId = $browserPid"
    Test-That ($browser.ParentProcessId -eq $launcher.Id) 'the browser is the launcher''s child'
    Test-That ($browser.ExecutablePath -eq (Join-Path $root "stable\app\versions\$a\bin\ladybird.exe")) 'the browser runs from its release''s folder'
    Wait-For 30 'the first page' { (Get-Requests '/first') -ge 1 } | Out-Null
    Test-That ($window.Title -like '*Oxide*') "the window title names Oxide ($($window.Title))"
    $tree = Get-Tree $launcher.Id
    $treeIds = @($tree | ForEach-Object { [int]$_.ProcessId })
    Test-That (@($tree | Where-Object Name -like 'ladybird-*').Count -ge 3) "the browser started its helpers ($(@($tree).Count) processes in the tree)"
    $newWindows = @([OxideTestWindows]::Visible() | Where-Object { -not $before.Contains($_.Handle.ToInt64()) })
    $consoles = @($newWindows | Where-Object { ($_.Class -in 'ConsoleWindowClass', 'CASCADIA_HOSTING_WINDOW_CLASS') -or (($treeIds -contains [int]$_.ProcessId) -and $_.ProcessId -ne $browserPid) })
    Test-That ($consoles.Count -eq 0) "no console or other window opened beside the browser's ($(@($consoles | ForEach-Object { $_.Class }) -join ', '))"
    # The process's own id, as the browser read it back; a window may override it, which none of them should.
    $expectedId = Get-ExpectedAppUserModelId
    $processId = (Get-Content $browserFile -Raw | ConvertFrom-Json).appUserModelId
    Test-That ($processId -eq $expectedId) "the browser's AppUserModelID is the install's ($processId)"
    $windowId = [OxideTestWindows]::AppUserModelId($window.Handle)
    Test-That (-not $windowId -or $windowId -eq $expectedId) "the window does not override it ($windowId)"
    Test-That ((Get-Status).current.id -eq $a) 'status.json names the current release'

    # A second launch is handed to the running browser.
    $second = Start-Process -FilePath $launcherPath -ArgumentList "http://127.0.0.1:$port/second" -PassThru -Wait
    Test-That ($second.ExitCode -eq 0) "a second launch ends at once ($($second.ExitCode))"
    Wait-For 30 'the second page' { (Get-Requests '/second') -ge 1 } | Out-Null
    Test-That ((Get-Content $browserFile -Raw | ConvertFrom-Json).pid -eq $browserPid) 'the same browser opened the second page'
    # The hand-over is a short-lived ladybird.exe of its own; once it has ended, one browser is left.
    $count = Wait-For 30 'the hand-over to end' {
        $browsers = @(Get-CimInstance Win32_Process -Filter "Name = 'ladybird.exe'" | Where-Object { $_.ParentProcessId -eq $launcher.Id })
        if ($browsers.Count -le 1) { "$($browsers.Count)" }
    }
    Test-That ($count -eq '1') 'one browser runs under the launcher once the hand-over ended'

    if (-not $SkipUpdate) {
        # Phase 3: a newer release is installed beside the running one, and "Restart to update" moves to it.
        Start-Sleep -Seconds 1
        Set-Content -Path (Join-Path $work 'notes.txt') -Value @('Test release B', 'It restarts with the same tabs') -Encoding utf8
        $b = (Invoke-Tool $publish).id
        Wait-For 120 "release $b to be ready" { (Get-Status).ready.id -eq $b } | Out-Null
        Test-That (Test-Path (Join-Path $root "stable\app\versions\$b\bin\ladybird.exe")) 'the update is installed beside the running build'
        $button = Find-Element $window 'Restart to update'
        Test-That ($null -ne (Find-Element $window 'A new Oxide build is ready to install' 5)) 'the update card shows'
        $firstBefore = Get-Requests '/first'; $secondBefore = Get-Requests '/second'
        $button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()

        $newPid = Wait-For 120 'the browser on the new build' {
            if (Test-Path $browserFile) { $record = Get-Content $browserFile -Raw | ConvertFrom-Json; if ($record.pid -ne $browserPid) { $record.pid } }
        }
        $newBrowser = Get-CimInstance Win32_Process -Filter "ProcessId = $newPid"
        Test-That ($newBrowser.ExecutablePath -eq (Join-Path $root "stable\app\versions\$b\bin\ladybird.exe")) 'the browser restarted on the new build'
        Test-That ($newBrowser.ParentProcessId -eq $launcher.Id) 'the same launcher started it'
        $current = Get-Content (Join-Path $root 'stable\current.json') -Raw | ConvertFrom-Json
        $previous = Get-Content (Join-Path $root 'stable\previous.json') -Raw | ConvertFrom-Json
        Test-That ($current.id -eq $b -and $previous.id -eq $a) 'current.json and previous.json follow the update'
        # The active tab loads at once; the others come back as tabs that load when they are first shown.
        Wait-For 60 'the active tab to load again' { (Get-Requests '/first') -gt $firstBefore -or (Get-Requests '/second') -gt $secondBefore } | Out-Null
        Test-That $true 'the active tab loaded again on the new build'
        $window = Get-BrowserWindow $newPid
        $bothBack = (Test-Element $window 'Oxide test /first') -and (Test-Element $window 'Oxide test /second' 5)
        Test-That $bothBack "both tabs are back (tabs seen: $((Get-TabNames $window) -join ' | '))"
        Test-That (Test-Element $window 'Oxide restarted on a new build') 'the new build says it restarted on a new build'
        $browserPid = $newPid
    }

    # Closing the window ends the browser, its helpers and the launcher.
    [OxideTestWindows]::PostMessageW($window.Handle, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    $ended = $launcher.WaitForExit(60000)
    Test-That $ended 'closing the window ends the launcher'
    if ($ended) { Test-That ($launcher.ExitCode -eq 0) "the launcher ended with 0 ($($launcher.ExitCode))" }
    Start-Sleep -Seconds 2
    $left = @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) })
    Test-That ($left.Count -eq 0) "no process of the install is left ($(@($left | ForEach-Object { $_.Name }) -join ', '))"
    $completed = $true
}
finally {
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
