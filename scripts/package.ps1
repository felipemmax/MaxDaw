<#
.SYNOPSIS
  Package a built MaxDaw into a portable zip for people who only want to use it.

.EXAMPLE
  scripts/build.ps1 -BuildDir build-release -Config Release -StaticRuntime
  scripts/package.ps1 -BuildDir build-release        # -> dist/MaxDaw-<version>-windows-x64.zip

.NOTES
  Build with -StaticRuntime first, or the zip will need the VC++ Redistributable.
  Also writes <zip>.sha256 next to the zip.
#>
param(
    [string]$BuildDir = 'build-release',
    [string]$Version = '',
    [string]$OutDir = 'dist'
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'MaxDawEnv.ps1')

$repo = Get-MaxDawRepoRoot
$bin = Join-Path (Resolve-BuildDir $BuildDir) 'bin'
foreach ($exe in 'maxdaw.exe', 'maxdaw-host.exe', 'maxdaw-open.exe') {
    if (-not (Test-Path (Join-Path $bin $exe))) { Write-Error "$exe not found in $bin. Build first."; exit 2 }
}

if (-not $Version) {
    $match = Select-String -Path (Join-Path $repo 'CMakeLists.txt') -Pattern 'project\(MaxDaw VERSION ([0-9.]+)'
    $Version = $match.Matches[0].Groups[1].Value
}

$name = "MaxDaw-$Version-windows-x64"
$out = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $repo $OutDir }
$stage = Join-Path $out $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force (Join-Path $stage 'docs') | Out-Null

# A friendly name to double-click. Not 'MaxDaw.exe': Windows names are case-insensitive, so
# it would be the same file as maxdaw.exe. The CLI starts the host as maxdaw-host.exe.
Copy-Item (Join-Path $bin 'maxdaw-host.exe') (Join-Path $stage 'MaxDaw-App.exe')
Copy-Item (Join-Path $bin 'maxdaw-host.exe') $stage
Copy-Item (Join-Path $bin 'maxdaw.exe') $stage
# The host copies it into every project folder it saves, as "Open in MaxDaw.exe".
Copy-Item (Join-Path $bin 'maxdaw-open.exe') $stage
Copy-Item (Join-Path $repo 'LICENSE') (Join-Path $stage 'LICENSE.txt')
Copy-Item (Join-Path $repo 'CHANGELOG.md') $stage
Copy-Item (Join-Path $repo 'THIRD_PARTY_NOTICES.md') $stage
Copy-Item (Join-Path $repo 'docs\COMMANDS.md') (Join-Path $stage 'docs')
Copy-Item -Recurse (Join-Path $repo 'examples') $stage
Copy-Item (Join-Path $bin 'maxdaw-open.exe') (Join-Path $stage 'examples\demo\Open in MaxDaw.exe')
Copy-Item (Join-Path $PSScriptRoot 'package\README.txt') $stage

$zip = Join-Path $out "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
Set-Content -Path "$zip.sha256" -Value "$hash  $name.zip" -Encoding ascii -NoNewline
Remove-Item -Recurse -Force $stage

Write-Host "== packaged $zip"
Write-Host "   sha256 $hash"
exit 0
