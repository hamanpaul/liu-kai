param(
    [Parameter(Mandatory = $true)][string]$WorkDir
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$utf8 = New-Object System.Text.UTF8Encoding($false)
$work = [IO.Path]::GetFullPath($WorkDir)
if (Test-Path -LiteralPath $work) {
    throw 'Process contract directory already exists.'
}
[IO.Directory]::CreateDirectory($work) | Out-Null

. (Join-Path $PSScriptRoot 'input-host-process.ps1')

$childScript = Join-Path $work 'process-child.ps1'
$grandchildScript = Join-Path $work 'process-grandchild.ps1'
[IO.File]::WriteAllText(
    $grandchildScript,
    @'
Start-Sleep -Milliseconds 2500
exit 0
'@,
    $utf8
)
[IO.File]::WriteAllText(
    $childScript,
    @'
param(
    [int]$ExitCode,
    [switch]$Wait,
    [switch]$InheritPipe,
    [string]$GrandchildScript = "",
    [string]$GrandchildPidPath = "",
    [string]$ParentExitTickPath = ""
)
if ($InheritPipe) {
    $grandchild = New-Object System.Diagnostics.Process
    $startInfo = New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName = (Get-Command powershell.exe -ErrorAction Stop).Source
    $startInfo.Arguments = '-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' +
        $GrandchildScript + '"'
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $grandchild.StartInfo = $startInfo
    if (-not $grandchild.Start()) {
        exit 91
    }
    if ($GrandchildPidPath) {
        [IO.File]::WriteAllText(
            $GrandchildPidPath,
            $grandchild.Id.ToString(),
            (New-Object Text.UTF8Encoding($false))
        )
    }
    if ($ParentExitTickPath) {
        [IO.File]::WriteAllText(
            $ParentExitTickPath,
            ([Diagnostics.Stopwatch]::GetTimestamp()).ToString(
                [Globalization.CultureInfo]::InvariantCulture),
            (New-Object Text.UTF8Encoding($false))
        )
    }
    exit $ExitCode
}
if ($Wait) {
    Start-Sleep -Seconds 30
    exit 0
}
$block = "x" * 8192
for ($index = 0; $index -lt 384; ++$index) {
    [Console]::Error.WriteLine($block)
}
[Console]::Error.Flush()
exit $ExitCode
'@,
    $utf8
)

function Require-ProcessContract {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

$nativePowerShell = (Get-Command powershell.exe -ErrorAction Stop).Source
$nonzero = Invoke-InputHostProcess `
    -FilePath $nativePowerShell `
    -Arguments @(
        '-NoLogo',
        '-NoProfile',
        '-NonInteractive',
        '-ExecutionPolicy',
        'Bypass',
        '-File',
        ('"' + $childScript + '"'),
        '-ExitCode',
        '37'
    ) `
    -Name 'large-stderr-nonzero' `
    -WorkingDirectory $work `
    -StdoutPath (Join-Path $work 'large-stderr.stdout.txt') `
    -StderrPath (Join-Path $work 'large-stderr.stderr.txt') `
    -TimeoutMs 15000

Require-ProcessContract (-not $nonzero.timed_out) (
    'Large-stderr child unexpectedly timed out.')
Require-ProcessContract ($nonzero.exit_code -eq 37) (
    "Nonzero exit was not preserved: $($nonzero.exit_code)")
Require-ProcessContract (
    (Get-Item -LiteralPath $nonzero.stderr).Length -ge 3000000) (
    'Large stderr stream was not fully drained.')

$timeout = Invoke-InputHostProcess `
    -FilePath $nativePowerShell `
    -Arguments @(
        '-NoLogo',
        '-NoProfile',
        '-NonInteractive',
        '-ExecutionPolicy',
        'Bypass',
        '-File',
        ('"' + $childScript + '"'),
        '-Wait'
    ) `
    -Name 'timed-child' `
    -WorkingDirectory $work `
    -StdoutPath (Join-Path $work 'timed-child.stdout.txt') `
    -StderrPath (Join-Path $work 'timed-child.stderr.txt') `
    -TimeoutMs 250

Require-ProcessContract ($timeout.timed_out -eq $true) (
    'Process timeout was not recorded.')
Require-ProcessContract ($timeout.process_killed -eq $true) (
    'Timed-out child was not explicitly killed.')
$remaining = Get-Process -Id $timeout.pid -ErrorAction SilentlyContinue
Require-ProcessContract ($null -eq $remaining) (
    'Timed-out child remained alive.')

$pipeStarted = [Diagnostics.Stopwatch]::StartNew()
$grandchildPidPath = Join-Path $work 'grandchild.pid.txt'
$parentExitTickPath = Join-Path $work 'parent-exit-ticks.txt'
$inheritedPipe = Invoke-InputHostProcess `
    -FilePath $nativePowerShell `
    -Arguments @(
        '-NoLogo',
        '-NoProfile',
        '-NonInteractive',
        '-ExecutionPolicy',
        'Bypass',
        '-File',
        ('"' + $childScript + '"'),
        '-InheritPipe',
        ('-GrandchildScript "' + $grandchildScript + '"'),
        ('-GrandchildPidPath "' + $grandchildPidPath + '"'),
        ('-ParentExitTickPath "' + $parentExitTickPath + '"'),
        '-ExitCode',
        '23'
    ) `
    -Name 'inherited-pipe-child' `
    -WorkingDirectory $work `
    -StdoutPath (Join-Path $work 'inherited-pipe.stdout.txt') `
    -StderrPath (Join-Path $work 'inherited-pipe.stderr.txt') `
    -TimeoutMs 5000 `
    -DrainTimeoutMs 250
$pipeReturnedTick = [Diagnostics.Stopwatch]::GetTimestamp()
$pipeStarted.Stop()
Require-ProcessContract ($inheritedPipe.exit_code -eq 23) (
    'Inherited-pipe parent exit was not preserved.')
Require-ProcessContract ($inheritedPipe.drain_timed_out -eq $true) (
    'Inherited grandchild pipe did not produce a typed drain timeout.')
Require-ProcessContract ($inheritedPipe.error_reason -ceq
    'stream_drain_timeout') (
    'Inherited-pipe timeout reason was not explicit.')
Require-ProcessContract (
    Test-Path -LiteralPath $parentExitTickPath -PathType Leaf) (
    'Inherited-pipe parent did not publish its exit timestamp.')
$parentExitTick = 0L
$parentExitTickParsed = [long]::TryParse(
    (Get-Content -LiteralPath $parentExitTickPath -Raw),
    [Globalization.NumberStyles]::Integer,
    [Globalization.CultureInfo]::InvariantCulture,
    [ref]$parentExitTick
)
Require-ProcessContract (
    $parentExitTickParsed -and $parentExitTick -ge 0) (
    'Inherited-pipe parent exit timestamp was not a nonnegative integer.')
$exitToReturnTicks = $pipeReturnedTick - $parentExitTick
$exitToReturnMs = [double]$exitToReturnTicks * 1000.0 /
    [double]([Diagnostics.Stopwatch]::Frequency)
Require-ProcessContract (
    $exitToReturnTicks -ge 0 -and $exitToReturnMs -lt 1500) (
    "Inherited-pipe call waited too long after parent exit: $exitToReturnMs ms.")
Require-ProcessContract (
    Test-Path -LiteralPath $grandchildPidPath -PathType Leaf) (
    'Inherited grandchild did not publish its PID.')
$grandchildPid = [int](Get-Content -LiteralPath $grandchildPidPath -Raw)
$grandchildDeadline = [DateTime]::UtcNow.AddSeconds(5)
while ([DateTime]::UtcNow -lt $grandchildDeadline -and
    $null -ne (Get-Process -Id $grandchildPid -ErrorAction SilentlyContinue)) {
    Start-Sleep -Milliseconds 50
}
Require-ProcessContract (
    $null -eq (Get-Process -Id $grandchildPid -ErrorAction SilentlyContinue)) (
    'Inherited grandchild did not exit naturally within its bounded fixture.')

$result = [ordered]@{
    schema = 'liukai-input-host-process-contract-v1'
    outcome = 'PASS'
    powershell_version = $PSVersionTable.PSVersion.ToString()
    powershell_major = $PSVersionTable.PSVersion.Major
    nonzero_exit = $nonzero.exit_code
    stderr_bytes = (Get-Item -LiteralPath $nonzero.stderr).Length
    timeout_observed = $timeout.timed_out
    timed_pid = $timeout.pid
    timed_process_killed = $timeout.process_killed
    inherited_pipe_exit = $inheritedPipe.exit_code
    inherited_pipe_drain_timed_out = $inheritedPipe.drain_timed_out
    inherited_pipe_error_reason = $inheritedPipe.error_reason
    inherited_pipe_elapsed_ms = $pipeStarted.ElapsedMilliseconds
    inherited_pipe_exit_to_return_ms = $exitToReturnMs
    inherited_grandchild_pid = $grandchildPid
    inherited_grandchild_exited = $true
}
$json = $result | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText(
    (Join-Path $work 'result.json'),
    $json,
    $utf8
)
Write-Output $json
