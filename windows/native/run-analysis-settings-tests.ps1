param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [string]$RepoRoot = '',
    [string]$WorkDir = '',
    [string]$Case = ''
)

$ErrorActionPreference = 'Stop'
$windowsTargetFlags = & (Join-Path $PSScriptRoot 'windows-target-flags.ps1')
$compiler = (Resolve-Path -LiteralPath (
    Join-Path $ToolchainBin 'g++.exe')).Path
$native = (Resolve-Path -LiteralPath $PSScriptRoot).Path
if (-not $RepoRoot) {
    $RepoRoot = (Resolve-Path -LiteralPath (
        Join-Path $PSScriptRoot '..\..')).Path
}
$repo = (Resolve-Path -LiteralPath $RepoRoot).Path
$source = Join-Path $native 'tests\analysis_settings_tests.cpp'
if (-not (Test-Path -LiteralPath $source)) {
    throw 'RepoRoot does not contain windows\native\tests\analysis_settings_tests.cpp.'
}
if (-not $WorkDir) {
    $WorkDir = Join-Path $env:TEMP (
        'liu-kai-analysis-settings-tests-' + [Guid]::NewGuid().ToString('N'))
}
$work = [IO.Path]::GetFullPath($WorkDir)
if (Test-Path -LiteralPath $work) {
    throw 'WorkDir must not already exist.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null
$scratch = Join-Path $work 'temp'
[IO.Directory]::CreateDirectory($scratch) | Out-Null
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousPath = $env:PATH
try {
    $env:TEMP = $scratch
    $env:TMP = $scratch
    $env:PATH = (Split-Path -Parent $compiler) + ';' + $previousPath
    $exe = Join-Path $work 'analysis_settings_tests.exe'
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
        $source `
        -lole32 -loleaut32 -luuid -lcomdlg32 -lcomctl32 `
        -lmsctfmonitor -lshell32 -lgdi32 -ladvapi32 `
        -lbcrypt -lshlwapi `
        -o $exe
    if ($LASTEXITCODE -ne 0) {
        throw 'Analysis settings test compilation failed.'
    }

    $hintsExe = Join-Path $work 'analysis_hints_settings_tests.exe'
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
        (Join-Path $native 'tests\analysis_hints_settings_tests.cpp') `
        -lole32 -loleaut32 -luuid -lcomdlg32 -lcomctl32 `
        -lmsctfmonitor -lshell32 -lgdi32 -ladvapi32 `
        -lbcrypt -lshlwapi `
        -o $hintsExe
    if ($LASTEXITCODE -ne 0) {
        throw 'Analysis hints settings test compilation failed.'
    }

    $settings = Join-Path $work 'LiuKaiSettings.compile.exe'
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
        -municode -mwindows `
        (Join-Path $native 'tools\settings_main.cpp') `
        -lole32 -loleaut32 -luuid -lcomdlg32 -lcomctl32 `
        -lmsctfmonitor -lshell32 -lgdi32 -ladvapi32 `
        -lbcrypt -lshlwapi `
        -o $settings
    if ($LASTEXITCODE -ne 0) {
        throw 'LiuKaiSettings compilation failed.'
    }

    if ($Case) {
        & $exe $Case
    } else {
        & $exe
    }
    if ($LASTEXITCODE -ne 0) {
        throw 'Analysis settings test failed.'
    }
    if (-not $Case) {
        & $hintsExe (Join-Path $native '..\assets')
        if ($LASTEXITCODE -ne 0) {
            throw 'Analysis hints settings test failed.'
        }
    }
} finally {
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
    $env:PATH = $previousPath
}

[pscustomobject]@{
    work_dir = $work
    selected_case = if ($Case) { $Case } else { 'all' }
    analysis_settings_tests = $true
    settings_main_compiled = $true
} | ConvertTo-Json
