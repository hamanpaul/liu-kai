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
$source = Join-Path $native 'tests\doctor_settings_tests.cpp'
if (-not (Test-Path -LiteralPath $source)) {
    throw 'RepoRoot does not contain windows\native\tests\doctor_settings_tests.cpp.'
}
if (-not $WorkDir) {
    $WorkDir = Join-Path $env:TEMP (
        'liu-kai-doctor-settings-tests-' + [Guid]::NewGuid().ToString('N'))
}
$work = [IO.Path]::GetFullPath($WorkDir)
if (Test-Path -LiteralPath $work) {
    throw 'WorkDir must not already exist.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null

# 以正式建置相同的 rule_report.rc 編出資源並連結，驗證內嵌資源與原始報告相同。
$windres = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'windres.exe')).Path
$ruleReportSource = Join-Path $repo 'shared\decoder\rule-report.tsv'
$ruleReportObject = Join-Path $work 'rule_report.o'
& $windres -I (Split-Path -Parent $ruleReportSource) `
    (Join-Path $native 'tools\rule_report.rc') -O coff -F pe-x86-64 -o $ruleReportObject
if ($LASTEXITCODE -ne 0) {
    throw 'Rule report resource compilation failed.'
}
$env:LIUKAI_RULE_REPORT_SOURCE = $ruleReportSource

$exe = Join-Path $work 'doctor_settings_tests.exe'
$previousPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + ';' + $previousPath
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
        $source $ruleReportObject `
        -lole32 -loleaut32 -luuid -lcomdlg32 -lcomctl32 -lshell32 `
        -lmsctfmonitor `
        -lgdi32 -ladvapi32 -lbcrypt -lshlwapi `
        -o $exe
    if ($LASTEXITCODE -ne 0) {
        throw 'Doctor settings compilation failed.'
    }
    if ($Case) {
        & $exe $Case
    } else {
        & $exe
    }
    if ($LASTEXITCODE -ne 0) {
        throw 'Doctor settings test failed.'
    }
} finally {
    $env:PATH = $previousPath
}

[pscustomobject]@{
    work_dir = $work
    selected_case = if ($Case) { $Case } else { 'all' }
    doctor_settings_tests = $true
} | ConvertTo-Json
