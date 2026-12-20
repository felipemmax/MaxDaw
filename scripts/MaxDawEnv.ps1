# Shared by build.ps1 and test.ps1: brings the VS 2022 x64 toolchain into this
# PowerShell process and resolves cmake / ninja / ctest.

$ErrorActionPreference = 'Stop'

$script:FallbackVsPath = 'C:\Program Files\Microsoft Visual Studio\2022\Community'

function Get-MaxDawRepoRoot {
    return (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
}

function Get-VsInstallPath {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -eq 0 -and $found) { return ($found | Select-Object -First 1).Trim() }
    }
    if (Test-Path $script:FallbackVsPath) { return $script:FallbackVsPath }
    throw 'Visual Studio with the C++ x64 toolset was not found (vswhere found nothing and the default path does not exist).'
}

# Runs vcvars64.bat in cmd and copies the resulting environment into this process.
# Does nothing when an x64 developer environment is already active.
function Import-VsEnvironment {
    $vs = Get-VsInstallPath
    if ($env:VSCMD_ARG_TGT_ARCH -eq 'x64' -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        return $vs
    }
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }
    $lines = & cmd.exe /d /c "`"$vcvars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed (exit $LASTEXITCODE)" }
    foreach ($line in $lines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) {
            [Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), 'Process')
        }
    }
    return $vs
}

# Prefers a tool already on PATH, otherwise the copy bundled with Visual Studio.
function Resolve-BuildTool([string]$Name, [string]$VsPath, [string]$RelativePath) {
    $onPath = Get-Command "$Name.exe" -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    $bundled = Join-Path $VsPath $RelativePath
    if (Test-Path $bundled) { return $bundled }
    throw "$Name was not found on PATH or at $bundled"
}

function Resolve-BuildDir([string]$BuildDir) {
    if ([System.IO.Path]::IsPathRooted($BuildDir)) { return $BuildDir }
    return (Join-Path (Get-MaxDawRepoRoot) $BuildDir)
}

$script:CMakeRelDir = 'Common7\IDE\CommonExtensions\Microsoft\CMake'
function Get-MaxDawTools {
    $vs = Import-VsEnvironment
    return @{
        Vs    = $vs
        CMake = Resolve-BuildTool 'cmake' $vs "$script:CMakeRelDir\CMake\bin\cmake.exe"
        CTest = Resolve-BuildTool 'ctest' $vs "$script:CMakeRelDir\CMake\bin\ctest.exe"
        Ninja = Resolve-BuildTool 'ninja' $vs "$script:CMakeRelDir\Ninja\ninja.exe"
    }
}
