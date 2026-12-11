# "Ship to stable": builds the browser and the launcher, checks them, packs a release, signs it and publishes it to
# the local feed, which the installed Oxide watches, and to the cloud feed once that is set up (README.md, "The cloud
# feed"). Oxide then offers "Restart to update" within seconds.
#
#   .\Fork\stable\ship.ps1                         the usual case
#   .\Fork\stable\ship.ps1 -Notes 'Faster WebGL'   notes of your own (default: the commit subjects since the last ship)
#   .\Fork\stable\ship.ps1 -Force                  ship uncommitted changes too (the release says so)
#   .\Fork\stable\ship.ps1 -Full                   also run the whole page-test suite (about 15 minutes)
#   .\Fork\stable\ship.ps1 -SkipR2                 this PC only
#
# The release is built from Build\release, the same build tree the dev builds use, so no dev browser may run from it.
#
# Start it with the repository's folder as the working directory, as the lines above do. rustup picks the Rust
# toolchain by the folder a command is run in (rust-toolchain.toml here), so from another folder Cargo runs on that
# folder's toolchain, or on the default one, and the launcher's build fails with "requires rustc 1.98".

[CmdletBinding()]
param(
    [switch] $Force,
    [string[]] $Notes = @(),
    [switch] $Full,
    [switch] $SkipR2,
    [switch] $SkipBuild,
    [int] $Jobs = 12,
    # The stable app's folder; tests use one of their own.
    [string] $Root = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$stable = $PSScriptRoot
$build = Join-Path $repo 'Build\release'
$tools = Join-Path $repo 'Build\stable-tools\release'
$releaseTool = Join-Path $tools 'oxide-release.exe'
# NB: Without -Root, the release tool picks the stable app's folder itself, and refuses one that Windows would redirect
#     into the storage of an MSIX package such as the Claude desktop app (Fork/stable/README.md, "Where things live").
$rootArguments = @()
if ($Root) { $rootArguments = @('--root', $Root) } else { $Root = Join-Path $env:LOCALAPPDATA 'Programs\Oxide' }
# Cargo reads Fork\stable\.cargo\config.toml only when run from there; this holds wherever the script runs from.
$env:CARGO_TARGET_DIR = Join-Path $repo 'Build\stable-tools'
$work = Join-Path $repo "Build\stable-ship\$(Get-Date -Format 'yyyyMMdd-HHmmss')"
New-Item -ItemType Directory -Force $work | Out-Null
$started = Get-Date

# Each step is also reported to Oxide Operations, when that is set up (Fork/ops/report.ps1); a failure ends the report.
. (Join-Path $repo 'Fork\ops\report.ps1')
trap {
    Complete-OxideShipReport -Conclusion 'failure' -Message "$($_.Exception.Message)"
    break
}

function Step([string] $what) {
    Write-Host "== $what"
    Write-OxideShipStep ($what -replace ' \(\d+ jobs\)$', '')
}

# Native tools report progress on the error stream; they are judged by their exit code.
function Invoke-Native([string] $what, [scriptblock] $command) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $command 2>&1 | ForEach-Object { "$_" } | Out-File -Append -Encoding utf8 (Join-Path $work 'ship.log') } finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "$what failed with exit code $LASTEXITCODE; see $(Join-Path $work 'ship.log')" }
}

function Invoke-Tool([string[]] $arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $output = & $releaseTool @arguments 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $previous }
    if ($LASTEXITCODE -ne 0) { throw "oxide-release $($arguments[0]) failed: $($output -join ' ')" }
    return ($output -join "`n" | ConvertFrom-Json)
}

# 1. What is shipped: a commit, or a commit with changes that are recorded as such.
Step 'Checking the tree'
$commit = (git -C $repo rev-parse HEAD).Trim()
$branch = (git -C $repo branch --show-current).Trim()
if (-not $branch) { $branch = 'detached' }
$changes = @(git -C $repo status --porcelain --untracked-files=normal)
$dirty = $changes.Count -gt 0
if ($dirty -and -not $Force) {
    throw "The tree has changes that are not committed:`n$($changes -join "`n")`nCommit them, or ship them anyway with -Force (the release then says it has uncommitted changes)."
}

# 2. A dev browser running from the build tree would keep its files from being rebuilt.
$running = @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith("$build\bin\", [StringComparison]::OrdinalIgnoreCase) })
if ($running) {
    throw "A dev browser runs from $build\bin ($(($running | ForEach-Object { "$($_.Name) $($_.ProcessId)" }) -join ', ')). Close it first."
}

# 3. Release notes: given, or the subjects of the commits since the commit the last release was built from.
$notesFile = Join-Path $work 'notes.txt'
if (-not $Notes) {
    $latest = Join-Path $Root 'feed\latest.json'
    $since = $null
    if (Test-Path $latest) {
        $last = (Get-Content $latest -Raw | ConvertFrom-Json).commit
        if ($last -and (git -C $repo cat-file -t $last 2>$null) -eq 'commit') { $since = $last }
    }
    $Notes = if ($since) { @(git -C $repo log --format=%s "$since..HEAD" -- . ':!Fork/bench/results') } else { @(git -C $repo log --format=%s -10 -- . ':!Fork/bench/results') }
    if (-not $Notes) { $Notes = @('A rebuild of the same commit') }
    if ($dirty) { $Notes = @('With changes that were not committed') + $Notes }
}
[IO.File]::WriteAllLines($notesFile, [string[]]($Notes | Select-Object -First 50), (New-Object Text.UTF8Encoding $false))
Start-OxideShipReport -Commit $commit -Branch $branch -Dirty $dirty -Notes $Notes

# 4. Build the browser and the launcher.
if (-not $SkipBuild) {
    Step "Building the browser ($Jobs jobs)"
    Invoke-Native 'Building the browser' { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'Fork\build.ps1') -Jobs $Jobs }
    # The page tests below are run by test-web.exe, which the browser's target does not build. A test-web.exe from
    # before a change to a header it shares with the browser stops with "VERIFICATION FAILED" (exit code
    # -1073741795) and tests nothing.
    Step "Building the page test runner ($Jobs jobs)"
    Invoke-Native 'Building the page test runner' { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'Fork\build.ps1') -Target test-web -Jobs $Jobs }
}
Step 'Building the launcher and the release tool'
Invoke-Native 'Building the launcher' { cargo build --release --locked --manifest-path (Join-Path $stable 'Cargo.toml') -j $Jobs }

# 5. Checks before anything is published.
Step 'Testing the launcher'
Invoke-Native 'The launcher''s tests' { cargo test --locked --manifest-path (Join-Path $stable 'Cargo.toml') -j $Jobs }
Step 'Testing WebGL pages'
$env:LADYBIRD_SOURCE_DIR = $repo.Replace('\', '/')
$filters = @('-f', 'Text/input/WebGL/*', '-f', 'Text/input/canvas/webgl*', '-f', 'Crash/HTML/webgl*', '-f', '*image-bitmap-in-rust*', '-f', '*image-data-in-rust*')
Invoke-Native 'The WebGL page tests' { & (Join-Path $build 'bin\test-web.exe') --per-test-timeout 120 -j 4 @filters --results-dir (Join-Path $work 'webgl-results') }
Step 'Testing the compositor''s Rust code'
Invoke-Native 'The compositor''s Rust tests' { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'Fork\tools\test-rust.ps1') -Crate compositor_core -Jobs $Jobs }
if ($Full) {
    Step 'Testing every page (this takes a while)'
    Invoke-Native 'The page tests' { & (Join-Path $build 'bin\test-web.exe') --per-test-timeout 120 -j 6 --results-dir (Join-Path $work 'all-results') }
}

# 6. Pack, then start the packed copy on its own: from another folder, with nothing on its PATH that it could load
#    instead of what it ships, on a local page and on one over HTTPS (which needs the certificates it ships).
Step 'Packing'
$caBundle = Join-Path $stable 'certs\cacert.pem'
$caDate = Select-String -Path $caBundle -Pattern 'as of: \w{3} (\w{3})\s+(\d+) [\d:]+ (\d{4})' | Select-Object -First 1
if ($caDate) {
    $asOf = [datetime]::ParseExact("$($caDate.Matches[0].Groups[2].Value.PadLeft(2, '0')) $($caDate.Matches[0].Groups[1].Value) $($caDate.Matches[0].Groups[3].Value)", 'dd MMM yyyy', [Globalization.CultureInfo]::InvariantCulture)
    if (((Get-Date) - $asOf).TotalDays -gt 60) { Write-Warning "The certificates in $caBundle are from $($asOf.ToString('d MMMM yyyy')); refresh them (README.md, ""Certificates"")." }
}
$package = Join-Path $work 'oxide.zip'
$packArguments = @('pack', '--build', $build, '--launcher', (Join-Path $tools 'Oxide.exe'), '--ca-bundle', $caBundle,
    '--icon', (Join-Path $stable 'assets\oxide.png'), '--icon', (Join-Path $stable 'assets\oxide-private.png'),
    '--license', "Ladybird.txt=$(Join-Path $repo 'LICENSE')", '--licenses-from', (Join-Path $build 'vcpkg_installed\x64-windows\share'), '--out', $package)
$packed = Invoke-Tool $packArguments
Write-Host ("   {0} files, {1:N0} MB" -f $packed.files, ($packed.size / 1MB))

Step 'Starting the packed copy on its own'
# NB: On Windows the browser keeps a profile's sockets in %TEMP%\Oxide-profile-<hash>. The smoke run's goes once it is
#     done; a folder that still has files besides startup.lock belongs to a browser that runs.
$runtimeFoldersBefore = @(Get-ChildItem $env:TEMP -Directory -Filter 'Oxide-profile-*' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
$smoke = Join-Path $work 'smoke'
New-Item -ItemType Directory $smoke | Out-Null
# NB: Windows' own tar, by its path. A shell that has Git's tools first on PATH (Git Bash) finds GNU tar under the name,
#     which reads C:\... as a file on a host called C.
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
Invoke-Native 'Unpacking the package' { & $tar -xf $package -C $smoke }
$serverFiles = Join-Path $work 'server'; New-Item -ItemType Directory $serverFiles | Out-Null
$server = Start-Process -FilePath python -ArgumentList '-I', (Join-Path $stable 'tests\page-server.py'), (Join-Path $serverFiles 'port.txt'), (Join-Path $serverFiles 'requests.log') -PassThru -WindowStyle Hidden
try {
    $deadline = (Get-Date).AddSeconds(15)
    while (-not (Test-Path (Join-Path $serverFiles 'port.txt')) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    $port = (Get-Content (Join-Path $serverFiles 'port.txt') -Raw).Trim()
    $savedPath = $env:PATH; $savedPlugins = $env:QT_PLUGIN_PATH
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"; $env:QT_PLUGIN_PATH = $null
    try {
        foreach ($url in "http://127.0.0.1:$port/smoke", 'https://example.com/') {
            $output = Join-Path $work ("smoke-{0}.txt" -f ($url -replace '[^a-z0-9]+', '-'))
            $process = Start-Process -FilePath (Join-Path $smoke 'bin\ladybird.exe') -ArgumentList '--headless=text', '--profile-path', (Join-Path $work 'smoke-profile'), $url -WorkingDirectory $work -RedirectStandardOutput $output -RedirectStandardError "$output.err" -PassThru -WindowStyle Hidden
            if (-not $process.WaitForExit(90000)) { Stop-Process -Id $process.Id -Force; throw "The packed copy did not finish loading $url within 90 s." }
            $text = Get-Content $output -Raw
            $expected = if ($url -like 'https://*') { 'documentation examples' } else { 'Oxide test page /smoke' }
            if (-not $text -or -not $text.Contains($expected)) { throw "The packed copy did not show $url (exit code $($process.ExitCode)); see $output and $output.err" }
            Write-Host "   loaded $url"
        }
    } finally { $env:PATH = $savedPath; $env:QT_PLUGIN_PATH = $savedPlugins }
} finally {
    if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force -ErrorAction SilentlyContinue }
    Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith("$smoke\", [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}

# 7. Sign and publish: the local feed first, which this PC's Oxide reads, then the cloud feed.
Step 'Signing and publishing to the local feed'
$publishArguments = @('publish-local') + $rootArguments + @('--package', $package, '--commit', $commit, '--branch', $branch, '--notes-file', $notesFile, '--version-file', (Join-Path $stable 'VERSION'))
if ($dirty) { $publishArguments += '--dirty' }
$release = Invoke-Tool $publishArguments
$where = "the local feed ($($release.feed))"

$cloudConfig = Join-Path $env:USERPROFILE '.oxide\publish\wrangler.toml'
if (-not $SkipR2 -and (Test-Path $cloudConfig)) {
    Step 'Uploading to the cloud feed'
    Invoke-Tool (@('publish-r2') + $rootArguments + @('--id', $release.id, '--wrangler-config', $cloudConfig)) | Out-Null
    $where += ' and the cloud feed'
} elseif (-not $SkipR2) {
    Write-Host "   (no cloud feed: $cloudConfig does not exist)"
}

# The feed has the package now; the log, the notes and the test results stay with this ship.
Remove-Item -Recurse -Force $smoke, (Join-Path $work 'smoke-profile'), $package -ErrorAction SilentlyContinue
Get-ChildItem $env:TEMP -Directory -Filter 'Oxide-profile-*' -ErrorAction SilentlyContinue |
    Where-Object { $runtimeFoldersBefore -notcontains $_.FullName -and -not (Get-ChildItem -Force $_.FullName | Where-Object Name -ne 'startup.lock') } |
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
Complete-OxideShipReport -Conclusion 'success' -ReleaseId $release.id -Where ($where -replace ' \([^)]*\)', '')
$state = if ($dirty) { ', with uncommitted changes' } else { '' }
Write-Host ("Shipped {0} ({1} on {2}{3}) to {4} in {5:N1} min." -f $release.id, $commit.Substring(0, 7), $branch, $state, $where, ((Get-Date) - $started).TotalMinutes) -ForegroundColor Green
