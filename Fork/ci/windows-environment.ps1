# Prepares a GitHub windows-2025 runner for Fork CI (.github/workflows/fork-ci.yml), for the steps that follow:
#
# - the Visual Studio x64 build environment, for vcpkg's ports and the build;
# - LLVM's clang-cl ahead of any other on the PATH;
# - Build\ on drive C:, which has room for the third-party libraries' build trees, by a folder link;
# - drive B: for the workspace, because Qt fails to build under long paths (the workspace is D:\a\<repo>\<repo>).
#
# Variables it sets go to $GITHUB_ENV and folders to $GITHUB_PATH, as the steps after it need them.

$ErrorActionPreference = 'Stop'
$workspace = $env:GITHUB_WORKSPACE

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio with the C++ x64 tools on this runner' }
Write-Host "Visual Studio: $vs"
$before = @{}
Get-ChildItem env: | ForEach-Object { $before[$_.Name] = $_.Value }
& (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$changed = @(Get-ChildItem env: | Where-Object { $before[$_.Name] -ne $_.Value })
foreach ($variable in $changed) {
    if ($variable.Value.Contains("`n")) { continue }
    Add-Content -Path $env:GITHUB_ENV -Value "$($variable.Name)=$($variable.Value)" -Encoding utf8
}
Write-Host "Visual Studio environment: $($changed.Count) variables"

$llvm = 'C:\Program Files\LLVM\bin'
if (Test-Path (Join-Path $llvm 'clang-cl.exe')) {
    Add-Content -Path $env:GITHUB_PATH -Value $llvm -Encoding utf8
    Write-Host (& (Join-Path $llvm 'clang-cl.exe') --version | Select-Object -First 1)
}

$build = Join-Path $workspace 'Build'
if (-not (Test-Path $build)) {
    New-Item -ItemType Directory -Force 'C:\b' | Out-Null
    New-Item -ItemType Junction -Path $build -Target 'C:\b' | Out-Null
}
subst B: $workspace
if ($LASTEXITCODE -ne 0) { throw 'subst B: failed' }

Get-PSDrive C, D | ForEach-Object { Write-Host ('{0}: {1:N0} GB free' -f $_.Name, ($_.Free / 1GB)) }
Write-Host "Logical processors: $([Environment]::ProcessorCount)"
