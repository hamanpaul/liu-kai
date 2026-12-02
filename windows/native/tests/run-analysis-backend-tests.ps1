param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [string]$Case = '',
    [string]$Suite = ''
)
$ErrorActionPreference = 'Stop'

$compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).ProviderPath
$sources = @(
    'analysis_transport_tests.cpp',
    'analysis_controller_tests.cpp',
    'analysis_host_tests.cpp',
    'analysis_host_integration_tests.cpp'
)
if ($Suite) {
    if ($Suite -notin $sources) {
        throw "Unknown analysis backend suite '$Suite'."
    }
    $sources = @($Suite)
}
$windowsTargetFlags = & (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
if (Test-Path -LiteralPath $work) {
    throw 'Analysis backend test work directory already exists.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null

$oldPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + [IO.Path]::PathSeparator + $oldPath
    foreach ($sourceName in $sources) {
        $source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot $sourceName) -ErrorAction Stop).ProviderPath
        $exeName = [IO.Path]::GetFileNameWithoutExtension($sourceName) + '.exe'
        $executable = Join-Path $work $exeName
        & $compiler @windowsTargetFlags -std=c++17 -O2 -static -Wall -Wextra -Werror -pedantic `
            $source -ladvapi32 -lole32 -lbcrypt -lshlwapi -o $executable
        $compileExit = $LASTEXITCODE
        if ($compileExit -ne 0) { exit $compileExit }

        if ($Case) {
            & $executable $Case
        } else {
            & $executable
        }
        $testExit = $LASTEXITCODE
        if ($testExit -ne 0) { exit $testExit }
    }
    Write-Output 'analysis_backend_tests=passed'
} finally {
    $env:PATH = $oldPath
}
