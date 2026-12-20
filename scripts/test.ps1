<#
.SYNOPSIS
  Run the Catch2 tests through CTest (build first with scripts/build.ps1).

.EXAMPLE
  scripts/test.ps1                    # everything
  scripts/test.ps1 -Filter '^core\.'  # CTest -R regex; test names are <suite>.<test case>
  scripts/test.ps1 -BuildDir build-agent2 -Filter e2e
#>
param(
    [string]$BuildDir = 'build',
    [string]$Filter = '',
    [int]$Jobs = 4
)

. (Join-Path $PSScriptRoot 'MaxDawEnv.ps1')

$build = Resolve-BuildDir $BuildDir
if (-not (Test-Path (Join-Path $build 'CMakeCache.txt'))) {
    Write-Error "No build found at $build. Run scripts/build.ps1 first."
    exit 2
}
$tools = Get-MaxDawTools

$ctestArgs = @('--test-dir', $build, '--output-on-failure', '-j', $Jobs)
if ($Filter) { $ctestArgs += @('-R', $Filter) }
& $tools.CTest @ctestArgs
exit $LASTEXITCODE
