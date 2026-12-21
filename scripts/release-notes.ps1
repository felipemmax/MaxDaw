<#
.SYNOPSIS
  Print the CHANGELOG.md section of one version (the release notes of that version).

.EXAMPLE
  scripts/release-notes.ps1 -Version 0.1.0
  scripts/release-notes.ps1 -Version 0.1.0 -OutFile notes.md

.NOTES
  Exits 1 when CHANGELOG.md has no "## [<version>]" section, so a release cannot be
  published without its notes.
#>
param(
    [Parameter(Mandatory)][string]$Version,
    [string]$OutFile = ''
)

. (Join-Path $PSScriptRoot 'MaxDawEnv.ps1')

$lines = Get-Content (Join-Path (Get-MaxDawRepoRoot) 'CHANGELOG.md') -Encoding utf8
$start = -1
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match "^## \[$([regex]::Escape($Version))\]") { $start = $i + 1; break }
}
if ($start -lt 0) { Write-Error "CHANGELOG.md has no section '## [$Version]'. Add one before releasing."; exit 1 }

$end = $lines.Count
for ($i = $start; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match '^## \[' -or $lines[$i] -match '^\[[^\]]+\]: ') { $end = $i; break }
}
$notes = ($lines[$start..($end - 1)] -join "`n").Trim()
if ($OutFile) { Set-Content -Path $OutFile -Value $notes -Encoding utf8 } else { $notes }
exit 0
