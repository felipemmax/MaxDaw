<#
.SYNOPSIS
  Configure (Ninja + MSVC) and build MaxDaw.

.EXAMPLE
  scripts/build.ps1                          # build everything into ./build
  scripts/build.ps1 -Target maxdaw_core_tests
  scripts/build.ps1 -BuildDir build-agent2 -Config Debug
  scripts/build.ps1 -BuildDir build-release -Config Release -StaticRuntime   # portable binaries

.NOTES
  Idempotent: configures only when the build directory is new, the configuration
  changed, or -Reconfigure is given. Dependencies are downloaded once into .deps/
  and shared by all build directories.
#>
param(
    [string]$BuildDir = 'build',
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')]
    [string]$Config = 'RelWithDebInfo',
    [string]$Target = '',
    [switch]$Reconfigure,
    # Link the MSVC runtime statically, so the binaries run without the VC++ Redistributable.
    [switch]$StaticRuntime
)

. (Join-Path $PSScriptRoot 'MaxDawEnv.ps1')

$repo = Get-MaxDawRepoRoot
$build = Resolve-BuildDir $BuildDir
$tools = Get-MaxDawTools

$cache = Join-Path $build 'CMakeCache.txt'
$needsConfigure = $Reconfigure -or -not (Test-Path $cache) -or -not (Test-Path (Join-Path $build 'build.ninja'))
if (-not $needsConfigure) {
    $cachedType = Select-String -Path $cache -Pattern '^CMAKE_BUILD_TYPE:[A-Z]+=(.*)$' | Select-Object -First 1
    if (-not $cachedType -or $cachedType.Matches[0].Groups[1].Value -ne $Config) { $needsConfigure = $true }
    $cachedStatic = Select-String -Path $cache -Pattern '^MAXDAW_STATIC_RUNTIME:BOOL=ON$' -Quiet
    if ([bool]$cachedStatic -ne [bool]$StaticRuntime) { $needsConfigure = $true }
}

if ($needsConfigure) {
    Write-Host "== configure ($Config) -> $build"
    & $tools.CMake -S $repo -B $build -G Ninja `
        "-DCMAKE_BUILD_TYPE=$Config" `
        "-DMAXDAW_STATIC_RUNTIME=$(if ($StaticRuntime) { 'ON' } else { 'OFF' })" `
        "-DCMAKE_MAKE_PROGRAM=$($tools.Ninja)" `
        '-DCMAKE_C_COMPILER=cl.exe' '-DCMAKE_CXX_COMPILER=cl.exe'
    if ($LASTEXITCODE -ne 0) { Write-Error "configure failed (exit $LASTEXITCODE)"; exit $LASTEXITCODE }
}

$buildArgs = @('--build', $build)
if ($Target) { $buildArgs += @('--target', $Target) }
Write-Host "== build $(if ($Target) { $Target } else { 'all' })"
& $tools.CMake @buildArgs
if ($LASTEXITCODE -ne 0) { Write-Host "build FAILED (exit $LASTEXITCODE)"; exit $LASTEXITCODE }

Write-Host '== built'
$bin = Join-Path $build 'bin'
foreach ($exe in 'maxdaw.exe', 'maxdaw-host.exe', 'maxdaw-open.exe', 'maxdaw_core_tests.exe', 'maxdaw_engine_tests.exe', 'maxdaw_ui_tests.exe', 'maxdaw_e2e_tests.exe') {
    $path = Join-Path $bin $exe
    if (Test-Path $path) { Write-Host "  $path" }
}
exit 0
