# Dot-source this file to turn the current PowerShell session into one that can build Ladybird on Windows:
#   . .\Fork\env.ps1
# It loads the Visual Studio x64 build environment, puts the standalone LLVM (clang-cl) in front of any other
# compiler, and adds Ladybird's own Python environment and the build tools winget installed.
# Works in Windows PowerShell 5.1 and PowerShell 7.

$forkRoot = Split-Path -Parent $PSScriptRoot

if (-not $env:VCINSTALLDIR) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw 'Visual Studio (or its Build Tools) is not installed: vswhere.exe was not found' }
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) { throw 'No Visual Studio installation with the C++ x64 build tools was found' }
    & (Join-Path $vsPath 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    if (-not $env:VCINSTALLDIR) { throw 'The Visual Studio build environment did not load' }
}

$llvmBin = 'C:\Program Files\LLVM\bin'
if (-not (Test-Path (Join-Path $llvmBin 'clang-cl.exe'))) { throw "clang-cl.exe was not found in $llvmBin (install LLVM 22)" }

# Ladybird keeps the Python packages its build needs in an environment of its own.
$pythonBin = (& python (Join-Path $forkRoot 'Meta\Utils\python_environment.py') --print-bin | Select-Object -Last 1).Trim()
if (-not (Test-Path $pythonBin)) { throw "Ladybird's Python environment was not found at '$pythonBin'" }

$extraPaths = @(
    $llvmBin,
    $pythonBin,
    (Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links'),   # ccache, sccache, pkg-config
    (Join-Path $env:USERPROFILE '.cargo\bin')                 # cargo, wasm-tools
)
$env:PATH = ($extraPaths -join ';') + ';' + $env:PATH
