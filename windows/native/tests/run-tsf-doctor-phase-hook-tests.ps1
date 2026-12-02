param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'input-host-process.ps1')

function Resolve-InvocationPath {
    param([Parameter(Mandatory = $true)][string]$Path)
    $pwdPath = (
        Get-Location -PSProvider FileSystem).ProviderPath
    if ([IO.Path]::IsPathRooted($Path)) {
        return [IO.Path]::GetFullPath($Path)
    }
    return [IO.Path]::GetFullPath(
        (Join-Path $pwdPath $Path))
}

function Quote-InputArgument {
    param([Parameter(Mandatory = $true)][string]$Value)
    return '"' + $Value + '"'
}

function Read-ReceiptText {
    param([Parameter(Mandatory = $true)][string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    $text = Get-Content -LiteralPath $Path -Raw
    if ($null -eq $text) { return '' }
    return $text
}

$toolchain = Resolve-InvocationPath $ToolchainBin
$compiler = Join-Path $toolchain 'g++.exe'
if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) {
    throw "C++ compiler not found under: $toolchain"
}

$work = Resolve-InvocationPath $WorkDir
if (Test-Path -LiteralPath $work) {
    throw 'Test work directory already exists.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null

$windowsTargetFlags = & (
    Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$source = Join-Path `
    $PSScriptRoot 'tsf_doctor_phase_hook_tests.cpp'
$binary = Join-Path $work 'tsf_doctor_phase_hook_tests.exe'
$compileStdout = Join-Path $work 'compile.stdout.txt'
$compileStderr = Join-Path $work 'compile.stderr.txt'
$compile = Invoke-InputHostProcess `
    -FilePath $compiler `
    -Arguments @(
        $windowsTargetFlags
        '-std=c++17'
        '-O2'
        '-static'
        '-municode'
        (Quote-InputArgument $source)
        '-lole32'
        '-loleaut32'
        '-luuid'
        '-lgdi32'
        '-ladvapi32'
        '-lbcrypt'
        '-lshlwapi'
        '-o'
        (Quote-InputArgument $binary)
    ) `
    -Name 'tsf-doctor-phase-compile' `
    -WorkingDirectory $work `
    -StdoutPath $compileStdout `
    -StderrPath $compileStderr `
    -TimeoutMs 120000 `
    -DrainTimeoutMs 10000

$compileOk = (
    -not $compile.timed_out -and
    -not $compile.process_kill_wait_timed_out -and
    -not $compile.drain_timed_out -and
    $compile.stdout_drained -and
    $compile.stderr_drained -and
    [string]::IsNullOrEmpty($compile.error_reason) -and
    $null -ne $compile.exit_code -and
    $compile.exit_code -eq 0)
if (-not $compileOk) {
    $failure = Read-ReceiptText $compileStderr
    $reason = if ([string]::IsNullOrEmpty(
        $compile.error_reason)) {
        'exit ' + $compile.exit_code
    } else {
        $compile.error_reason
    }
    throw (
        'TSF doctor phase-hook compilation failed: ' +
        $reason +
        '. ' + $failure)
}

$results = @()
foreach ($case in @(
    'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I',
    'L', 'M'
)) {
    $sandbox = Join-Path $work (
        'tsf-doctor-phase-fixture-' + $case + '-' +
        [Guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($sandbox) | Out-Null
    $test = Join-Path $sandbox 'test.exe'
    Copy-Item -LiteralPath $binary -Destination $test
    $builtHash = (
        Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash
    $copyHash = (
        Get-FileHash -LiteralPath $test -Algorithm SHA256).Hash
    if ($builtHash -cne $copyHash) {
        throw "Harness executable copy mismatch for case $case."
    }

    $stdout = Join-Path $sandbox 'stdout.txt'
    $stderr = Join-Path $sandbox 'stderr.txt'
    $receipt = Invoke-InputHostProcess `
        -FilePath $test `
        -Arguments @(
            (Quote-InputArgument $sandbox)
            $case
        ) `
        -Name ("tsf-doctor-phase-" + $case) `
        -WorkingDirectory $sandbox `
        -StdoutPath $stdout `
        -StderrPath $stderr `
        -TimeoutMs 60000 `
        -DrainTimeoutMs 10000
    $output = (Read-ReceiptText $stdout).Trim()
    $errorText = (Read-ReceiptText $stderr).Trim()
    $expectedOutput =
        'TSF doctor phase hook case ' + $case + ' passed'
    $passed = (
        -not $receipt.timed_out -and
        -not $receipt.process_kill_wait_timed_out -and
        -not $receipt.drain_timed_out -and
        $receipt.stdout_drained -and
        $receipt.stderr_drained -and
        [string]::IsNullOrEmpty($receipt.error_reason) -and
        $null -ne $receipt.exit_code -and
        $receipt.exit_code -eq 0 -and
        $output -ceq $expectedOutput)
    $results += [pscustomobject]@{
        case = $case
        passed = $passed
        exit_code = $receipt.exit_code
        timed_out = $receipt.timed_out
        error_reason = $receipt.error_reason
        stdout = $output
        stderr = $errorText
        fixture = $sandbox
        executable_sha256 = $copyHash
    }
}

$results | ConvertTo-Json -Depth 5
$failed = @($results | Where-Object {
    -not $_.passed
})
if ($failed.Count -ne 0) {
    $names = ($failed.case -join ',')
    throw "TSF doctor phase-hook cases failed: $names"
}
