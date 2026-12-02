param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir
)
$ErrorActionPreference = 'Stop'

$compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).ProviderPath
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'engine_analysis_tests.cpp') -ErrorAction Stop).ProviderPath
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
[IO.Directory]::CreateDirectory($work) | Out-Null

$executable = Join-Path $work 'engine-analysis-tests.exe'
$oldPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + [IO.Path]::PathSeparator + $oldPath
    & $compiler -std=c++17 -O2 -static $source -o $executable
    $compileExit = $LASTEXITCODE
    if ($compileExit -ne 0) { exit $compileExit }

    & $executable
    $testExit = $LASTEXITCODE
    if ($testExit -ne 0) { exit $testExit }
    Write-Output 'engine_analysis_tests=passed'
} finally {
    $env:PATH = $oldPath
}
