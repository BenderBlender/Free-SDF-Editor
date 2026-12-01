param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',
    [string[]]$Target = @()
)

$ErrorActionPreference = 'Stop'
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
try {
    # FileTracker MSBuild обращается к TEMP ещё до компиляции. Короткий путь
    # профиля Windows недоступен в рабочей среде; временные файлы держим в проекте.
    $buildScratch = Join-Path $PSScriptRoot '.work\tmp'
    New-Item -ItemType Directory -Force -Path $buildScratch | Out-Null
    $env:TEMP = $buildScratch
    $env:TMP = $buildScratch
    $buildArgs = @('--build', (Join-Path $PSScriptRoot 'build'), '--config', $Configuration)
    if ($Target.Count) { $buildArgs += @('--target') + $Target }
    & (Join-Path $PSScriptRoot 'tools\cmake-3.28.1-windows-x86_64\bin\cmake.exe') @buildArgs
    $buildExit = $LASTEXITCODE
} finally {
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
}
exit $buildExit
