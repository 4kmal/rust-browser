# Configures (when needed) and builds Ladybird for Windows x64 into Build\release.
#
#   .\Fork\build.ps1                      build the browser and its helper processes
#   .\Fork\build.ps1 -Reconfigure         run CMake again first (after changing CMake files or vcpkg.json)
#   .\Fork\build.ps1 -Target Compositor   build one target
#   .\Fork\build.ps1 -ConfigureOnly       stop after CMake (this is the step that builds the vcpkg dependencies)
#   .\Fork\build.ps1 -Jobs 10             limit parallel compile jobs (default: one per logical processor)
#
# The steps mirror upstream's Windows CI job and the unofficial Windows builds
# (https://github.com/ElRobaMichis/ladybird-browser-windows), with three differences: the build is tuned for this
# machine's CPU (no LADYBIRD_BASELINE_CPU_TARGET), it is called Oxide and keeps its default profiles in
# %LOCALAPPDATA%\Oxide (never in an installed Ladybird's folder), and it is packaged only by Fork\stable\ship.ps1.
#
# The "Release" preset is CMake's RelWithDebInfo: optimized, with debug symbols for profiling.

param(
    [string] $Target = 'ladybird',
    [switch] $Reconfigure,
    [switch] $ConfigureOnly,
    [int] $Jobs = 0,
    [string[]] $CMakeArgs = @()
)

# Native tools write progress to stderr; that must not stop the script. Exit codes are checked instead.
$ErrorActionPreference = 'Continue'

$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
. (Join-Path $PSScriptRoot 'env.ps1')

$buildDir = Join-Path $root 'Build\release'
$started = Get-Date

# One limit for the three things that compile in parallel: vcpkg's port builds, Ninja, and Cargo inside Ninja.
$parallelArgs = @()
if ($Jobs -gt 0) {
    $env:VCPKG_MAX_CONCURRENCY = "$Jobs"
    $env:CARGO_BUILD_JOBS = "$Jobs"
    $parallelArgs = @('--parallel', "$Jobs")
    Write-Host "== Limited to $Jobs parallel jobs"
}

# Ladybird's own vcpkg checkout, not one the Visual Studio environment may point VCPKG_ROOT to. Set for the build
# step too, because Ninja runs CMake again by itself when a CMake file changed.
$env:VCPKG_ROOT = Join-Path $root 'Build\vcpkg-release'

if ($Reconfigure -or -not (Test-Path (Join-Path $buildDir 'build.ninja'))) {
    Write-Host "== clang-cl: $((& clang-cl --version | Select-Object -First 1))"
    Write-Host '== Fetching vcpkg'
    & python Meta/ladybird.py vcpkg --preset Release
    if ($LASTEXITCODE -ne 0) { Write-Host "vcpkg setup failed ($LASTEXITCODE)"; exit $LASTEXITCODE }

    # The triplet is given explicitly because Ladybird detects it from CMake's host platform, and the CMake that
    # ships with Visual Studio is a 32-bit program that reports "x86" on a 64-bit PC. A 64-bit CMake picks the
    # same value by itself (see Meta/CMake/vcpkg/generate_vcpkg_toolchain_variables.cmake).
    $tripletArgs = @('-DVCPKG_TARGET_TRIPLET=x64-windows', '-DVCPKG_HOST_TRIPLET=x64-windows')

    Write-Host '== Configuring (the first run builds every third-party library; this takes a long time)'
    # Ladybird's update check is left out: it reads Ladybird's own release list and counts installations there.
    $nameArgs = @('-DLADYBIRD_PRODUCT_NAME=Oxide', '-DLADYBIRD_DATA_DIRECTORY_NAME=Oxide')
    & cmake --preset Release -B Build/release -DLADYBIRD_ENABLE_UPDATE_CHECK=OFF @nameArgs @tripletArgs @CMakeArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Host "CMake configure failed ($LASTEXITCODE). Last lines of the vcpkg log, if any:"
        $log = Join-Path $buildDir 'vcpkg-manifest-install.log'
        if (Test-Path $log) { Get-Content $log -Tail 60 }
        exit $LASTEXITCODE
    }
    Write-Host ("== Configured in {0:N1} min" -f ((Get-Date) - $started).TotalMinutes)
}

if ($ConfigureOnly) { exit 0 }

Write-Host "== Building target '$Target'"
& cmake --build Build/release --target $Target @parallelArgs
$code = $LASTEXITCODE
Write-Host ("== Finished with exit code {0} after {1:N1} min" -f $code, ((Get-Date) - $started).TotalMinutes)
exit $code
