# Runs the unit tests of one of the browser's Rust crates on Windows.
#
#   .\Fork\tools\test-rust.ps1 -Crate libweb_bindings_rust -Filter web_gl::
#   .\Fork\tools\test-rust.ps1 -Crate compositor_core -Filter webgl::
#
# The build has a target for this, "<crate>-test", but on Windows its test program does not link: the crates refer to
# functions that the C++ side of the browser defines, the tests never call them, and the Windows linker wants them
# all the same. This runs the same command with the linker told to leave such a function unresolved. A test that did
# call one would crash, which shows as a failed run and not as a passed test.
#
# The first run of a crate compiles everything it depends on into a folder of its own (Build\release\cargo\
# tests-forced), which takes several minutes. Later runs compile only what changed.

param(
    [Parameter(Mandatory = $true)] [string] $Crate,
    # Only tests whose name contains this run.
    [string] $Filter = '',
    [int] $Jobs = 10,
    # The build folder, if not Build\release (CI builds into Build).
    [string] $BuildDir = '',
    # Whether to load the Visual Studio environment (CI has its own).
    [switch] $NoEnvironment
)

$ErrorActionPreference = 'Stop'
if ($Crate -notmatch '^[a-z0-9_]+$') { throw 'A crate name has only small letters, digits and underscores.' }

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $NoEnvironment) { . (Join-Path $root 'Fork\env.ps1') }
$buildDir = if ($BuildDir) { (Resolve-Path $BuildDir).Path } else { Join-Path $root 'Build\release' }

# What the build itself would run for the crate's tests.
$commands = & ninja -C $buildDir -t commands "$Crate-test"
if ($LASTEXITCODE -ne 0) { throw "The build has no target $Crate-test." }
$command = @($commands | Where-Object { $_ -match 'cargo(\.exe)?"? test ' }) | Select-Object -Last 1
if (-not $command) { throw "The target $Crate-test does not run cargo test." }

# The build's command is: cmd.exe /C "cd /D <folder> && <command>"
$parts = [regex]::Match($command, '^\S*cmd\.exe /C "cd /D (.+?) && (.+)"\s*$')
if (-not $parts.Success) { throw 'The command does not have the form that this script expects.' }
$directory = $parts.Groups[1].Value
$command = $parts.Groups[2].Value

$flags = [regex]::Match($command, 'CARGO_TARGET_[A-Z0-9_]+_RUSTFLAGS=([^"]*)"')
if (-not $flags.Success) { throw 'The command does not set the flags for the Rust compiler where this script expects them.' }
$command = $command.Replace($flags.Value, $flags.Value.TrimEnd('"') + ' -Clink-arg=/FORCE:UNRESOLVED"')
if ($command -notmatch '/cargo/tests/') { throw 'The command does not name the folder for test builds where this script expects it.' }
$command = $command.Replace('/cargo/tests/', '/cargo/tests-forced/')
if ($Filter) {
    if ($Filter -notmatch '^[A-Za-z0-9_:]+$') { throw 'A filter has only letters, digits, underscores and colons.' }
    $command += " -- $Filter"
}

# The command goes through a batch file, because PowerShell does not hand a command with quotes inside it to cmd.exe
# unchanged.
if ($command.Contains('%')) { throw 'The command has a percent sign, which a batch file would take for a variable.' }
$batchFile = Join-Path ([IO.Path]::GetTempPath()) "ladybird-test-rust-$Crate.cmd"
Set-Content -Path $batchFile -Value @('@echo off', $command) -Encoding Ascii

# A crate may name a library of the browser for the linker (libweb_rust names lagom-gc.lib). The linker finds it in the
# build's lib folder, and the test program loads its DLL from the build's bin folder.
$env:LIB = (Join-Path $buildDir 'lib') + ';' + $env:LIB
$env:PATH = (Join-Path $buildDir 'bin') + ';' + $env:PATH

$env:CARGO_BUILD_JOBS = "$Jobs"
# Cargo reports its progress on the error stream, which must not stop this script when its output is redirected.
$ErrorActionPreference = 'Continue'
Push-Location $directory
try {
    & cmd.exe /d /c $batchFile
    $exitCode = $LASTEXITCODE
} finally {
    Pop-Location
    Remove-Item -Path $batchFile -ErrorAction SilentlyContinue
}
exit $exitCode
