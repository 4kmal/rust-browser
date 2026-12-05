# Prepares a GitHub windows-2025 runner for Fork CI (.github/workflows/fork-ci.yml), for the steps that follow:
#
# - the Visual Studio x64 build environment, for vcpkg's ports and the build;
# - LLVM's clang-cl ahead of any other on the PATH.
#
# The build runs in the workspace itself, D:\a\<repo>\<repo>, as Ladybird's own Windows CI does. Its drive, D:, has the
# room the build needs (about 220 GB free on windows-2025; C: has under 30 GB). A short drive made with `subst` for it
# breaks the build: Python resolves such a drive to the folder behind it, and harfbuzz's build script then fails on a
# path that is on B: next to one that is on D:.
#
# Variables it sets go to $GITHUB_ENV and folders to $GITHUB_PATH, as the steps after it need them.

$ErrorActionPreference = 'Stop'
$workspace = $env:GITHUB_WORKSPACE

# The runner's Visual Studio has a C++ library that refuses Clang older than 22 (STL1000), and the runner has LLVM 20;
# this PC builds with 22.1.8.
$llvmVersion = '22.1.8'
$clang = 'C:\Program Files\LLVM\bin\clang-cl.exe'
$installed = if (Test-Path $clang) { (& $clang --version | Select-Object -First 1) } else { '' }
if ($installed -notmatch "clang version $([regex]::Escape($llvmVersion))") {
    Write-Host "Installing LLVM $llvmVersion (the runner has: $installed)"
    choco upgrade -y llvm --version=$llvmVersion --no-progress --allow-downgrade
    if ($LASTEXITCODE -ne 0 -or -not ((& $clang --version | Select-Object -First 1) -match $llvmVersion)) {
        $installer = Join-Path $env:RUNNER_TEMP "LLVM-$llvmVersion-win64.exe"
        Invoke-WebRequest -Uri "https://github.com/llvm/llvm-project/releases/download/llvmorg-$llvmVersion/LLVM-$llvmVersion-win64.exe" -OutFile $installer
        Start-Process -FilePath $installer -ArgumentList '/S' -Wait
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the C++ x64 tools on this runner' }
Write-Host "Visual Studio: $vs"
$before = @{}
Get-ChildItem env: | ForEach-Object { $before[$_.Name] = $_.Value }
& (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
# NB: The shell also sets VCPKG_ROOT, to the vcpkg that comes with Visual Studio. The build has to use Ladybird's own,
#     which Meta/ladybird.py installs into Build\vcpkg-release (Meta/CMake/environment.cmake goes by VCPKG_ROOT).
$changed = @(Get-ChildItem env: | Where-Object { $before[$_.Name] -ne $_.Value -and $_.Name -ne 'VCPKG_ROOT' })
foreach ($variable in $changed) {
    if ($variable.Value.Contains("`n")) { continue }
    Add-Content -Path $env:GITHUB_ENV -Value "$($variable.Name)=$($variable.Value)" -Encoding utf8
}
Add-Content -Path $env:GITHUB_ENV -Value "VCPKG_ROOT=$(Join-Path $workspace 'Build\vcpkg-release')" -Encoding utf8
Write-Host "Visual Studio environment: $($changed.Count) variables; VCPKG_ROOT is Ladybird's"

$llvm = 'C:\Program Files\LLVM\bin'
if (Test-Path (Join-Path $llvm 'clang-cl.exe')) {
    Add-Content -Path $env:GITHUB_PATH -Value $llvm -Encoding utf8
    Write-Host (& (Join-Path $llvm 'clang-cl.exe') --version | Select-Object -First 1)
}

Write-Host "Workspace: $workspace"
Get-PSDrive C, D | ForEach-Object { Write-Host ('{0}: {1:N0} GB free' -f $_.Name, ($_.Free / 1GB)) }
Write-Host "Logical processors: $([Environment]::ProcessorCount)"
