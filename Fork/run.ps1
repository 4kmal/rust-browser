# Starts the browser built by build.ps1, with a profile of its own.
#
#   .\Fork\run.ps1 https://ladybird.org
#   .\Fork\run.ps1 -ProfilePath C:\lb-profile-2 --force-cpu-painting https://example.com
#   .\Fork\run.ps1 -Wait --headless=screenshot --screenshot-path C:\shot.png https://example.com
#
# The profile folder is separate from the one an installed Ladybird uses (%LOCALAPPDATA%\Ladybird), so this build
# never reads or changes that browser's history, bookmarks or settings.

# Only the named parameters below are this script's; everything else, a bare URL included, goes to the browser.
[CmdletBinding(PositionalBinding = $false)]
param(
    [string] $ProfilePath = 'C:\lb-profile',
    [switch] $Wait,
    # Return the started process, for scripts that want to place or close its window.
    [switch] $PassThru,
    # Write what the browser and its helper processes print (warnings, debug lines) to this file.
    [string] $ErrorLog = '',
    [Parameter(ValueFromRemainingArguments = $true)] [string[]] $BrowserArgs = @()
)

$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'Build\release'
$bin = Join-Path $buildDir 'bin'
$exe = Join-Path $bin 'ladybird.exe'
if (-not (Test-Path $exe)) { throw "$exe does not exist. Run .\Fork\build.ps1 first." }

# The patched network process trusts a cacert.pem next to it (see the first commit on the windows-perf branch).
# The unofficial Windows package ships one (Mozilla's root certificates); reuse it when it is installed.
$caBundle = Join-Path $bin 'cacert.pem'
if (-not (Test-Path $caBundle)) {
    $installed = Join-Path $env:LOCALAPPDATA 'Programs\Ladybird\bin\cacert.pem'
    if (Test-Path $installed) {
        Copy-Item $installed $caBundle
    } else {
        Write-Warning "No cacert.pem next to the browser; some HTTPS sites may fail certificate verification."
    }
}

# The third-party DLLs and Qt's plugins, in case the build did not copy them next to the executables.
$triplet = Join-Path $buildDir 'vcpkg_installed\x64-windows'
if (Test-Path (Join-Path $triplet 'bin')) { $env:PATH = (Join-Path $triplet 'bin') + ';' + $env:PATH }
$qtPlugins = Join-Path $triplet 'Qt6\plugins'
if ((Test-Path $qtPlugins) -and -not (Test-Path (Join-Path $bin 'platforms\qwindows.dll'))) { $env:QT_PLUGIN_PATH = $qtPlugins }

$allArgs = @('--profile-path', $ProfilePath) + $BrowserArgs
if ($Wait) {
    & $exe @allArgs
    exit $LASTEXITCODE
}
$start = @{ FilePath = $exe; ArgumentList = $allArgs; WorkingDirectory = $bin; PassThru = $true }
if ($ErrorLog) { $start.RedirectStandardError = $ErrorLog }
$process = Start-Process @start
if ($PassThru) { $process }
