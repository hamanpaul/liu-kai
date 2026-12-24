param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir
)
$ErrorActionPreference = 'Stop'

$compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).ProviderPath
$source = Join-Path $PSScriptRoot 'analysis_records_tests.cpp'
$synthetic = Join-Path $PSScriptRoot 'fixtures\analysis-synthetic-v1.tsv'
$ordinal = Join-Path $PSScriptRoot 'fixtures\analysis-ordinal-v1.tsv'
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)

[IO.Directory]::CreateDirectory($work) | Out-Null
$executable = Join-Path $work 'analysis-records-tests.exe'
$hintsExecutable = Join-Path $work 'analysis-hints-tests.exe'
$oldPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + [IO.Path]::PathSeparator + $oldPath
    & $compiler -std=c++17 -O2 -static -Wall -Wextra -Werror -pedantic $source -o $executable
    $compileExit = $LASTEXITCODE
    if ($compileExit -ne 0) { exit $compileExit }

    & $executable $synthetic $ordinal
    $testExit = $LASTEXITCODE
    if ($testExit -ne 0) { exit $testExit }
    Write-Output 'analysis_records_tests=passed'

    & $compiler -std=c++17 -O2 -static -Wall -Wextra -Werror -pedantic `
        (Join-Path $PSScriptRoot 'analysis_hints_tests.cpp') -o $hintsExecutable
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $hintsExecutable (Join-Path $PSScriptRoot '..\..\..\shared\testdata\analysis\hints-v1.tsv')
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Output 'analysis_hints_tests=passed'
} finally {
    $env:PATH = $oldPath
}
