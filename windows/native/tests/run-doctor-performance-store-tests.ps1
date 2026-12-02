param(
    [string] $ToolchainBin = '',
    [string] $RepoRoot = '',
    [string] $WorkDir = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

if ([string]::IsNullOrWhiteSpace($ToolchainBin)) {
    $compiler = (Get-Command 'g++.exe' -CommandType Application -ErrorAction Stop |
        Select-Object -First 1).Source
    $compilerBin = Split-Path -Parent $compiler
} else {
    $compiler = Join-Path $ToolchainBin 'g++.exe'
    if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) {
        throw "C++ compiler not found: $compiler"
    }
    $compilerBin = $ToolchainBin
}
if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = [System.IO.Path]::GetFullPath(
        (Join-Path $PSScriptRoot '..\..\..'))
}
$repoRootPath = (Resolve-Path -LiteralPath $RepoRoot).Path
$windowsTargetFlags = & (Join-Path (
    Split-Path -Parent $PSScriptRoot) 'windows-target-flags.ps1')
if ([string]::IsNullOrWhiteSpace($WorkDir)) {
    $WorkDir = Join-Path $env:TEMP (
        'liu-kai-doctor-performance-store-tests-' +
        [Guid]::NewGuid().ToString('N'))
}
$work = [System.IO.Path]::GetFullPath($WorkDir)
[System.IO.Directory]::CreateDirectory($work) | Out-Null
$binary = Join-Path $work 'doctor_performance_store_tests.exe'
$env:PATH = "$compilerBin;$env:PATH"

& $compiler @windowsTargetFlags `
    -std=c++17 `
    -O0 `
    -g `
    -Wall `
    -Wextra `
    -Werror `
    -Wno-parentheses `
    -Wno-unused-but-set-variable `
    -Wno-unused-variable `
    -pedantic `
    -static `
    "-I$(Join-Path $repoRootPath 'windows\native')" `
    (Join-Path $PSScriptRoot 'doctor_performance_store_tests.cpp') `
    -lole32 `
    -loleaut32 `
    -luuid `
    -lgdi32 `
    -ladvapi32 `
    -lbcrypt `
    -lshlwapi `
    -o $binary
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

& $binary
exit $LASTEXITCODE
