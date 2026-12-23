param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir
)
$ErrorActionPreference = 'Stop'

$compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).ProviderPath
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'analysis_store_tests.cpp') -ErrorAction Stop).ProviderPath
$windowsTargetFlags = & (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
if (Test-Path -LiteralPath $work) {
    throw 'Analysis store test work directory already exists.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null

$executable = Join-Path $work 'analysis-store-tests.exe'
$batchExecutable = Join-Path $work 'analysis-batch-tests.exe'
$sandbox = Join-Path $work 'sandbox'
[IO.Directory]::CreateDirectory($sandbox) | Out-Null
$oldPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + [IO.Path]::PathSeparator + $oldPath
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static -Wall -Wextra -Werror -pedantic `
        $source -ladvapi32 -lole32 -o $executable
    $compileExit = $LASTEXITCODE
    if ($compileExit -ne 0) { exit $compileExit }

    & $executable $sandbox
    $testExit = $LASTEXITCODE
    if ($testExit -ne 0) { exit $testExit }
    Write-Output 'analysis_store_tests=passed'

    & $compiler @windowsTargetFlags -std=c++17 -O2 -static -Wall -Wextra -Werror -pedantic `
        (Join-Path $PSScriptRoot 'analysis_batch_tests.cpp') `
        -ladvapi32 -lole32 -lbcrypt -lshlwapi -o $batchExecutable
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $batchWork = Join-Path $work 'batch'
    [IO.Directory]::CreateDirectory($batchWork) | Out-Null
    & $batchExecutable $batchWork
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Output 'analysis_batch_tests=passed'
} finally {
    $env:PATH = $oldPath
}
