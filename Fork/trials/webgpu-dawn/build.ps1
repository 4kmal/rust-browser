# Builds Dawn and the trial program, and runs the program.
#
#   .\Fork\trials\webgpu-dawn\build.ps1
#
# Dawn comes from the package manager that the browser's own build uses (the vcpkg checkout in Build\vcpkg-release),
# built with the same compiler and the same settings as the browser's other packages, so that what is learnt here
# about build time and size holds for the browser. Everything is written under Build\dawn-trial; the browser's own
# build folder is not touched. The first run downloads Dawn's source and builds it, which takes a while.
#
# What it prints at the end is what Fork\notes\webgpu-trial.md reports.

param(
    [int] $Jobs = 12,
    # Only build; do not run the program.
    [switch] $NoRun
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. (Join-Path $root 'Fork\env.ps1')

$vcpkgRoot = Join-Path $root 'Build\vcpkg-release'
if (-not (Test-Path (Join-Path $vcpkgRoot 'vcpkg.exe'))) { throw 'Build the browser once first: its package manager is not there yet.' }
$trialBuild = Join-Path $root 'Build\dawn-trial'
$browserBuild = Join-Path $root 'Build\release'
New-Item -ItemType Directory -Force -Path $trialBuild | Out-Null

# The browser's triplet reads the compiler to use from a file next to the folder that packages are installed into.
Copy-Item (Join-Path $browserBuild 'build-vcpkg-variables.cmake') (Join-Path $trialBuild 'build-vcpkg-variables.cmake') -Force

# Packages that the browser's build has built already (abseil) are taken from its cache and not built again.
$cache = Join-Path $root 'Build\caches\vcpkg-binary-cache'
$env:VCPKG_BINARY_SOURCES = "clear;files,$cache,readwrite"
$env:VCPKG_ROOT = $vcpkgRoot
$env:VCPKG_MAX_CONCURRENCY = "$Jobs"
$env:CMAKE_BUILD_PARALLEL_LEVEL = "$Jobs"

$toolchain = (Join-Path $vcpkgRoot 'scripts\buildsystems\vcpkg.cmake').Replace('\', '/')
$triplets = (Join-Path $root 'Meta\CMake\vcpkg\release-triplets').Replace('\', '/')
$installed = (Join-Path $trialBuild 'vcpkg_installed').Replace('\', '/')

# The build tools report on the error stream, which must not stop this script.
$ErrorActionPreference = 'Continue'
$started = Get-Date
& cmake -S $PSScriptRoot -B (Join-Path $trialBuild 'program') -G Ninja `
    -DCMAKE_BUILD_TYPE=Release `
    '-DCMAKE_C_COMPILER=C:/Program Files/LLVM/bin/clang-cl.exe' `
    '-DCMAKE_CXX_COMPILER=C:/Program Files/LLVM/bin/clang-cl.exe' `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    -DVCPKG_TARGET_TRIPLET=x64-windows `
    -DVCPKG_HOST_TRIPLET=x64-windows `
    "-DVCPKG_OVERLAY_TRIPLETS=$triplets" `
    "-DVCPKG_INSTALLED_DIR=$installed" `
    '-DVCPKG_INSTALL_OPTIONS=--no-print-usage'
if ($LASTEXITCODE -ne 0) { throw "Configuring failed (which is where Dawn is built): exit code $LASTEXITCODE" }
"Dawn and the configuration: {0:n0} s" -f ((Get-Date) - $started).TotalSeconds

& cmake --build (Join-Path $trialBuild 'program') -j $Jobs
if ($LASTEXITCODE -ne 0) { throw "Building the program failed: exit code $LASTEXITCODE" }

'What Dawn adds to a program that uses it:'
Get-ChildItem (Join-Path $trialBuild 'program') -Filter *.dll |
    Sort-Object Length -Descending |
    ForEach-Object { '  {0,-28} {1,8:n1} MB' -f $_.Name, ($_.Length / 1MB) }

if (-not $NoRun) {
    $picture = Join-Path $trialBuild 'shared-texture-triangle.bmp'
    & (Join-Path $trialBuild 'program\shared-texture-triangle.exe') $picture
    if ($LASTEXITCODE -ne 0) { throw "The program failed: exit code $LASTEXITCODE" }
}
