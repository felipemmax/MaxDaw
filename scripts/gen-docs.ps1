<#
.SYNOPSIS
  Regenerate docs/COMMANDS.md from the command registry of the built host.

.EXAMPLE
  scripts/gen-docs.ps1                    # uses ./build
  scripts/gen-docs.ps1 -BuildDir build-agent2

.NOTES
  Run it after adding or changing a command; the e2e test "docs/COMMANDS.md is up to
  date" fails until you do. It uses a private host instance and data directory, so it
  never disturbs a host you have running.
#>
param(
    [string]$BuildDir = 'build'
)

. (Join-Path $PSScriptRoot 'MaxDawEnv.ps1')

$repo = Get-MaxDawRepoRoot
$maxdaw = Join-Path (Resolve-BuildDir $BuildDir) 'bin\maxdaw.exe'
if (-not (Test-Path $maxdaw)) { Write-Error "$maxdaw not found. Run scripts/build.ps1 first."; exit 2 }

# PowerShell decodes a program's output with the console's code page; maxdaw writes UTF-8.
$consoleEncoding = [Console]::OutputEncoding
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false

$dataDir = Join-Path ([System.IO.Path]::GetTempPath()) "maxdaw-gen-docs-$PID"
$env:MAXDAW_DATA_DIR = $dataDir
$env:MAXDAW_LIVE = 'off'  # nothing for the human to follow
$instance = "gen-docs-$PID"
try {
    $markdown = & $maxdaw --instance $instance help --markdown --text
    if ($LASTEXITCODE -ne 0) { Write-Error "maxdaw help --markdown failed (exit $LASTEXITCODE)"; exit $LASTEXITCODE }
    $target = Join-Path $repo 'docs\COMMANDS.md'
    [System.IO.File]::WriteAllText($target, (($markdown -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))
    Write-Host "wrote $target"
}
finally {
    & $maxdaw --instance $instance --no-autostart host stop --discard 2>$null | Out-Null
    Remove-Item -Recurse -Force $dataDir -ErrorAction SilentlyContinue
    Remove-Item Env:MAXDAW_DATA_DIR, Env:MAXDAW_LIVE -ErrorAction SilentlyContinue
    [Console]::OutputEncoding = $consoleEncoding
}
exit 0
