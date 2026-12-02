param(
    [string] $ToolchainBin = '',
    [string] $WorkDir = $(Join-Path ([System.IO.Path]::GetTempPath()) 'liukai-doctor-performance-tests')
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$repoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
if ([string]::IsNullOrWhiteSpace($ToolchainBin)) {
    $command = Get-Command 'g++.exe' -CommandType Application -ErrorAction Stop |
        Select-Object -First 1
    $compiler = $command.Source
    $compilerBin = Split-Path -Parent $compiler
} else {
    $compiler = Join-Path $ToolchainBin 'g++.exe'
    if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) {
        throw "C++ compiler not found: $compiler"
    }
    $compilerBin = $ToolchainBin
}
$env:PATH = "$compilerBin;$env:PATH"

New-Item -ItemType Directory -Path $WorkDir -Force | Out-Null
$source = Join-Path $PSScriptRoot 'doctor_performance_tests.cpp'
$binary = Join-Path $WorkDir 'doctor_performance_tests.exe'

& $compiler `
    -std=c++17 `
    -Wall `
    -Wextra `
    -Werror `
    -Wno-unused-variable `
    -pedantic `
    "-I$(Join-Path $repoRoot 'windows\native')" `
    $source `
    -o $binary
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

& $binary
exit $LASTEXITCODE
