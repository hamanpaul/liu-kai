param(
    [Parameter(Mandatory=$true)][string]$SourceRoot,
    [Parameter(Mandatory=$true)][string]$PacketRoot,
    [Parameter(Mandatory=$true)][string]$OutputRoot,
    [Parameter(Mandatory=$true)][string]$ExpectedDllSha256,
    [Parameter(Mandatory=$true)][string]$ConditionLabel,
    [Parameter(Mandatory=$true)][string]$StateReceipt,
    [Parameter(Mandatory=$true)][bool]$ExpectedDoctorEnabled,
    [Parameter(Mandatory=$true)][bool]$ExpectedAnalysisEnabled,
    [ValidateSet('idle','busy')][string]$LoadProfile = 'idle',
    [string]$ToolchainBin = 'C:\LiuKaiTestLocal\mingw64\bin',
    [string]$ExternalPrebuiltDirectory = '',
    [string]$ExternalPrebuiltReceiptSha256 = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
. (Join-Path $PSScriptRoot 'input-performance-evidence.ps1')
$output = [IO.Path]::GetFullPath($OutputRoot)
$source = (Resolve-Path -LiteralPath $SourceRoot).Path
$packet = (Resolve-Path -LiteralPath $PacketRoot).Path
$state = (Resolve-Path -LiteralPath $StateReceipt).Path
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$utf8 = New-Object Text.UTF8Encoding($false)
$tracePath = ''
$traceCase = ''
$receipt = [ordered]@{
    schema = 'liukai-input-performance-matrix-v1'
    outcome = 'FAIL'
    condition = $ConditionLabel
    load = $LoadProfile
    utc_started = [DateTime]::UtcNow.ToString('o')
    source_root = $source
    output_root = $output
    expected_dll_sha256 = $ExpectedDllSha256
    state_receipt_sha256 = (Get-FileHash -LiteralPath $state -Algorithm SHA256).Hash.ToLowerInvariant()
    expected_doctor_enabled = $ExpectedDoctorEnabled
    expected_analysis_enabled = $ExpectedAnalysisEnabled
    guest_logical_processors = [Environment]::ProcessorCount
    cases = @()
}

function Require([bool]$ok, [string]$message) {
    if (-not $ok) { throw $message }
}
function Quote([string]$value) {
    Require (-not $value.Contains([char]34)) 'Quote in command argument.'
    return ([string][char]34) + $value + ([string][char]34)
}
function Trace-Point([string]$eventName, [string]$caseId) {
    if ([string]::IsNullOrWhiteSpace($tracePath)) { return }
    $row = [ordered]@{
        event = $eventName; case_id = $caseId
        monotonic_ticks = [Diagnostics.Stopwatch]::GetTimestamp()
        monotonic_frequency = [Diagnostics.Stopwatch]::Frequency
        utc = [DateTime]::UtcNow.ToString('o'); pid = $PID
    }
    [IO.File]::AppendAllText($tracePath,
        (($row | ConvertTo-Json -Compress) + "`n"), $utf8)
}
function Save-Receipt {
    Trace-Point 'save_receipt_enter' $traceCase
    $receipt.utc_finished = [DateTime]::UtcNow.ToString('o')
    [IO.File]::WriteAllText((Join-Path $output 'matrix-result.json'),
        ($receipt | ConvertTo-Json -Depth 8), $utf8)
    Trace-Point 'save_receipt_return' $traceCase
}
function Run-Child([string]$script, [string]$arguments, [string]$label,
                   [int]$timeoutMs) {
    $stdout = Join-Path $output ($label + '.stdout.txt')
    $stderr = Join-Path $output ($label + '.stderr.txt')
    Trace-Point 'start_process_enter' $label
    $child = Start-Process -FilePath $ps -ArgumentList (
        '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ' +
        (Quote $script) + ' ' + $arguments) -WorkingDirectory $env:TEMP `
        -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr
    Trace-Point 'start_process_return' $label
    $null = $child.Handle
    if (-not $child.WaitForExit($timeoutMs)) {
        if (-not $child.HasExited) { $child.Kill() }
        throw ($label + ' exceeded ' + $timeoutMs + ' ms; stopped matrix.')
    }
    Trace-Point 'child_exit' $label
    return [int]$child.ExitCode
}

$loadStarted = $false
try {
    Require ($env:USERNAME -ceq 'WDAGUtilityAccount' -or
        $env:USERNAME -cmatch '^LKDWF_[0-9a-f]{8}$') `
        'Owned Windows Sandbox guest account required.'
    Require ($ConditionLabel -cmatch '^[a-z0-9][a-z0-9-]{0,39}$') 'Invalid condition label.'
    Require ($ExpectedDllSha256 -cmatch '^[0-9a-f]{64}$') 'Invalid DLL SHA-256.'
    Require ($output.StartsWith('C:\LiuKaiOutput\', [StringComparison]::OrdinalIgnoreCase)) `
        'Output must stay under the guest evidence mapping.'
    Require (-not (Test-Path -LiteralPath $output)) 'Output already exists.'
    Require (Test-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -PathType Leaf) `
        'Guest MinGW compiler missing.'
    [IO.Directory]::CreateDirectory($output) | Out-Null
    $tracePath = Join-Path $env:TEMP ('liukai-matrix-timing-' +
        [Guid]::NewGuid().ToString('N') + '.jsonl')
    $traceFile = [IO.File]::Open($tracePath,[IO.FileMode]::CreateNew,
        [IO.FileAccess]::Write,[IO.FileShare]::Read)
    $traceFile.Dispose()
    $receipt.timing_trace_local_path = $tracePath
    $receipt.timing_trace_export_path = Join-Path $output 'matrix-timing.jsonl'
    Trace-Point 'matrix_begin' ''
    Trace-Point 'initial_state_enter' ''
    $verifiedState = Assert-InputStateReceipt $state `
        $receipt.state_receipt_sha256 $ExpectedDoctorEnabled `
        $ExpectedAnalysisEnabled
    $receipt.state_before = $verifiedState
    Trace-Point 'initial_state_return' ''
    Save-Receipt

    $tests = Join-Path $source 'windows\native\tests'
    $externalPrebuilt = -not [string]::IsNullOrWhiteSpace($ExternalPrebuiltDirectory) -or
        -not [string]::IsNullOrWhiteSpace($ExternalPrebuiltReceiptSha256)
    if ($externalPrebuilt) {
        Require (-not [string]::IsNullOrWhiteSpace($ExternalPrebuiltDirectory) -and
            $ExternalPrebuiltReceiptSha256 -cmatch '^[0-9a-f]{64}$') `
            'External prebuilt requires a directory and pinned receipt SHA.'
        $prebuilt = (Resolve-Path -LiteralPath $ExternalPrebuiltDirectory).Path
        Require ([IO.Path]::GetDirectoryName($prebuilt) -ieq $packet) `
            'External prebuilt must be a direct child of the guest packet.'
        $contractPath = Join-Path $prebuilt 'host-contract-result.json'
        Require ((Test-Path -LiteralPath $contractPath -PathType Leaf) -and
            (Get-FileHash -LiteralPath $contractPath -Algorithm SHA256).Hash.ToLowerInvariant() -ceq
                $ExternalPrebuiltReceiptSha256) 'Pinned external prebuilt receipt changed.'
        $contract = [IO.File]::ReadAllText($contractPath,[Text.Encoding]::UTF8) | ConvertFrom-Json
        Require ($contract.schema -ceq 'liukai-input-host-contract-v1' -and
            $contract.outcome -ceq 'PASS' -and
            $contract.mode -ceq 'host_contract_only' -and
            $contract.true_os_input -ceq 'NOT_COVERED' -and
            $contract.contract_count -eq 46) 'External host contract receipt mismatch.'
        foreach ($item in @(
            @{file=(Join-Path $prebuilt 'input_host_fixture.exe');sha=$contract.fixture_sha256},
            @{file=(Join-Path $prebuilt 'input_host_identity.dll');sha=$contract.helper_sha256},
            @{file=(Join-Path $tests 'input_host_identity.cpp');sha=$contract.cpp_source_sha256},
            @{file=(Join-Path $tests 'input_host_fixture.cs');sha=$contract.cs_source_sha256},
            @{file=(Join-Path $tests 'input_host_oracle.hpp');sha=$contract.oracle_header_sha256}
        )) {
            Require (([string]$item.sha) -cmatch '^[0-9a-f]{64}$' -and
                (Test-Path -LiteralPath $item.file -PathType Leaf) -and
                (Get-FileHash -LiteralPath $item.file -Algorithm SHA256).Hash.ToLowerInvariant() -ceq
                    $item.sha) ('External prebuilt artifact/source mismatch: ' + $item.file)
        }
        $receipt.contract_mode = 'external_host_contract'
        $receipt.contract_receipt_sha256 = $ExternalPrebuiltReceiptSha256
        $receipt.prebuilt_directory = $prebuilt
        $receipt.prebuilt_fixture_sha256 = $contract.fixture_sha256
        $receipt.prebuilt_helper_sha256 = $contract.helper_sha256
    } else {
        $prebuilt = Join-Path $output 'prebuilt'
        $contractArgs = '-ToolchainBin ' + (Quote $ToolchainBin) +
            ' -WorkDir ' + (Quote $prebuilt)
        $receipt.contract_exit_code = Run-Child (Join-Path $tests 'run-input-host-tests.ps1') `
            $contractArgs 'prebuilt-contract' 180000
        Require ($receipt.contract_exit_code -eq 0) 'Prebuilt host contract failed.'
        $contract = [IO.File]::ReadAllText((Join-Path $prebuilt 'host-contract-result.json'),
            [Text.Encoding]::UTF8) | ConvertFrom-Json
        Require ($contract.outcome -ceq 'PASS' -and $contract.true_os_input -ceq 'NOT_COVERED') `
            'Prebuilt contract receipt mismatch.'
        $receipt.contract_mode = 'guest_host_contract'
    }

    $cases = @()
    foreach ($hostKind in @('winforms_textbox','richedit50w','wpf_textbox')) {
        foreach ($sequence in @('basic','long_english','homophone','phonetic','shift_english')) {
            $cases += [pscustomobject]@{ id=($hostKind + '-' + $sequence + '-40');
                host=$hostKind; sequence=$sequence; interval=40; focus='steady' }
        }
        $cases += [pscustomobject]@{ id=($hostKind + '-basic-20');
            host=$hostKind; sequence='basic'; interval=20; focus='steady' }
    }
    $cases += [pscustomobject]@{ id='richedit50w-basic-80'; host='richedit50w';
        sequence='basic'; interval=80; focus='steady' }
    $cases += [pscustomobject]@{ id='winforms_textbox-basic-focus-back-40';
        host='winforms_textbox'; sequence='basic'; interval=40;
        focus='focus_away_back' }
    Require ($cases.Count -eq 20 -and
        @($cases | Select-Object -ExpandProperty id -Unique).Count -eq 20) `
        'Fixed matrix case inventory changed.'

    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class LiuKaiGuestCpuTimes {
    [StructLayout(LayoutKind.Sequential)]
    struct FileTime {
        public uint LowDateTime;
        public uint HighDateTime;
        public long Ticks { get { return ((long)HighDateTime << 32) | LowDateTime; } }
    }
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetSystemTimes(out FileTime idle, out FileTime kernel, out FileTime user);
    public static long[] Snapshot() {
        FileTime idle, kernel, user;
        if (!GetSystemTimes(out idle, out kernel, out user))
            throw new InvalidOperationException("GetSystemTimes failed");
        return new long[] { idle.Ticks, kernel.Ticks, user.Ticks };
    }
}
'@
    if ($LoadProfile -ceq 'busy') {
        . (Join-Path $PSScriptRoot 'input-performance-load.ps1')
        Initialize-InputPerformanceLoad
        $receipt.load_thread_count = 1
        $receipt.load_started_utc = [DateTime]::UtcNow.ToString('o')
        [LiuKaiGuestCpuLoad]::Start()
        $loadStarted = $true
    }
    else { $receipt.load_thread_count = 0 }
    Save-Receipt

    foreach ($case in $cases) {
        $traceCase = $case.id
        Trace-Point 'case_begin' $traceCase
        Trace-Point 'state_before_enter' $traceCase
        $stateBefore = Assert-InputLiveState $verifiedState $ExpectedDoctorEnabled `
            $ExpectedAnalysisEnabled
        Trace-Point 'state_before_return' $traceCase
        $caseOutput = Join-Path $output $case.id
        $readinessMode = if ($case.host -ceq 'wpf_textbox') {
            'focused_view_ready'
        } else { 'immediate' }
        $arguments = '-SourceRoot ' + (Quote $source) +
            ' -PacketRoot ' + (Quote $packet) +
            ' -OutputRoot ' + (Quote $caseOutput) +
            ' -ExpectedDllSha256 ' + $ExpectedDllSha256 +
            ' -ToolchainBin ' + (Quote $ToolchainBin) +
            ' -PrebuiltDirectory ' + (Quote $prebuilt) +
            ' -HostKind ' + $case.host +
            ' -Sequence ' + $case.sequence +
            ' -ProfileEntry default_or_hotkey' +
            ' -FocusScenario ' + $case.focus +
            ' -KeyIntervalMs ' + $case.interval +
            ' -TimeoutMs 20000'
        if ($case.host -ceq 'wpf_textbox') {
            $arguments += ' -WpfFocusedViewReady'
        }
        $guestCpuBefore = [LiuKaiGuestCpuTimes]::Snapshot()
        $workerCpuBefore = [Diagnostics.Process]::GetCurrentProcess().TotalProcessorTime.TotalSeconds
        $caseClock = [Diagnostics.Stopwatch]::StartNew()
        Trace-Point 'run_child_enter' $traceCase
        $exitCode = Run-Child (Join-Path $tests 'run-input-sandbox-tests.ps1') `
            $arguments $case.id 45000
        Trace-Point 'run_child_return' $traceCase
        $caseClock.Stop()
        $guestCpuAfter = [LiuKaiGuestCpuTimes]::Snapshot()
        $workerCpuAfter = [Diagnostics.Process]::GetCurrentProcess().TotalProcessorTime.TotalSeconds
        $guestTicks = ($guestCpuAfter[1] - $guestCpuBefore[1]) +
            ($guestCpuAfter[2] - $guestCpuBefore[2])
        Require ($guestTicks -gt 0 -and $caseClock.Elapsed.TotalSeconds -gt 0) `
            'CPU observation interval missing.'
        $guestCpuPercent = [math]::Round(100 * (1 -
            (($guestCpuAfter[0] - $guestCpuBefore[0]) / $guestTicks)), 2)
        $workerCpuCores = [math]::Round(
            ($workerCpuAfter - $workerCpuBefore) /
            $caseClock.Elapsed.TotalSeconds, 3)
        Trace-Point 'state_after_enter' $traceCase
        $stateAfter = Assert-InputLiveState $verifiedState $ExpectedDoctorEnabled `
            $ExpectedAnalysisEnabled
        Trace-Point 'state_after_return' $traceCase
        $caseReceipt = [ordered]@{ id=$case.id; host=$case.host;
            sequence=$case.sequence; requested_interval_ms=$case.interval;
            requested_wpf_readiness_mode=$readinessMode;
            focus=$case.focus; exit_code=$exitCode; result='FAIL';
            true_os_input='NOT_COVERED';
            state_before_utc=$stateBefore.utc_observed;
            state_after_utc=$stateAfter.utc_observed;
            observed_guest_cpu_percent=$guestCpuPercent;
            observed_load_cpu_cores=$workerCpuCores;
            load_qualification=(Get-InputLoadQualification $LoadProfile `
                $workerCpuCores $guestCpuPercent) }
        $runs = @()
        if (Test-Path -LiteralPath $caseOutput -PathType Container) {
            $runs = @(Get-ChildItem -LiteralPath $caseOutput -Directory -Filter 'input-host-*')
        }
        if ($runs.Count -eq 1) {
            $resultPath = Join-Path $runs[0].FullName 'runner-result.json'
            if (Test-Path -LiteralPath $resultPath -PathType Leaf) {
                $caseReceipt.runner_result = $resultPath
                $run = [IO.File]::ReadAllText($resultPath, [Text.Encoding]::UTF8) |
                    ConvertFrom-Json
                $caseReceipt.result = $run.outcome
                $caseReceipt.true_os_input = $run.true_os_input
                if ($run.schema -cne 'liukai-input-sandbox-run-v1' -or
                    $run.requested_host_kind -cne $case.host -or
                    $run.key_interval_ms -ne $case.interval -or
                    $run.expected_dll_sha256 -cne $ExpectedDllSha256) {
                    $caseReceipt.evidence_error = 'Raw runner identity or request mismatch.'
                }
                $fixturePath = $run.PSObject.Properties['fixture_result']
                $expectedFixturePath = Join-Path $runs[0].FullName 'fixture-result.json'
                if ($fixturePath -and $fixturePath.Value -and
                    [IO.Path]::GetFullPath($fixturePath.Value) -ieq $expectedFixturePath -and
                    (Test-Path -LiteralPath $expectedFixturePath -PathType Leaf)) {
                    $caseReceipt.fixture_result = $fixturePath.Value
                    try {
                        $fixture = [IO.File]::ReadAllText($fixturePath.Value,
                            [Text.Encoding]::UTF8) | ConvertFrom-Json
                        $caseReceipt.expected_text = $fixture.expected_text
                        $caseReceipt.actual_text = $fixture.actual_text
                        $caseReceipt.actual_dll_sha256 = $fixture.actual_dll_sha256
                        $caseReceipt.observed_wpf_readiness_mode = $fixture.wpf_readiness_mode
                        if ($case.host -ceq 'wpf_textbox') {
                            $caseReceipt.focused_view_readiness = $fixture.focused_view_readiness
                            $caseReceipt.focused_view_wait_ms =
                                $fixture.focused_view_readiness.ready_elapsed_ms
                        }
                        $caseReceipt.actual_interval_ms =
                            Get-InputFixtureIntervals $fixture
                        $caseReceipt.text_readback =
                            Get-InputFixtureTextReadback $fixture
                        Require ($fixture.schema -ceq 'liukai-input-host-run-v1' -and
                            $fixture.outcome -ceq 'PASS' -and
                            $fixture.true_os_input -ceq 'COVERED' -and
                            $fixture.actual_host_kind -ceq $case.host -and
                            $fixture.key_interval_ms -eq $case.interval -and
                            $fixture.expected_text -ceq $fixture.actual_text -and
                            $fixture.actual_dll_sha256 -ceq $ExpectedDllSha256) `
                            'Raw fixture result, request, text or DLL identity mismatch.'
                        if ($fixture.profile -and $fixture.profile.active_at_readiness) {
                            $caseReceipt.profile = $fixture.profile.active_at_readiness
                        }
                    } catch {
                        $caseReceipt.evidence_error = $_.Exception.Message
                    }
                } else {
                    $caseReceipt.evidence_error = 'Raw fixture receipt missing or path mismatch.'
                }
            } else {
                $caseReceipt.evidence_error = 'Raw runner receipt missing.'
            }
        } else {
            $caseReceipt.evidence_error = 'Expected exactly one raw host run.'
        }
        $receipt.cases += $caseReceipt
        Save-Receipt
    }
    if (@($receipt.cases | Where-Object {
        $_.exit_code -ne 0 -or $_.result -cne 'PASS' -or
        $_.true_os_input -cne 'COVERED' -or
        $_.Contains('evidence_error') -or
        $_.load_qualification -ceq 'NOT_COVERED'
    }).Count -eq 0) { $receipt.outcome = 'PASS' }
    $traceCase = ''
    Trace-Point 'final_state_enter' ''
    $receipt.state_after = Assert-InputStateReceipt $state `
        $receipt.state_receipt_sha256 $ExpectedDoctorEnabled `
        $ExpectedAnalysisEnabled
    Trace-Point 'final_state_return' ''
} catch {
    $receipt.outcome = 'FAIL'
    $receipt.error = $_.Exception.Message
    $receipt.error_line = $_.InvocationInfo.ScriptLineNumber
} finally {
    Trace-Point 'finally_enter' $traceCase
    if ($loadStarted) {
        try { [LiuKaiGuestCpuLoad]::Stop();
            $receipt.load_stopped_utc = [DateTime]::UtcNow.ToString('o') }
        catch { $receipt.load_stop_error = $_.Exception.Message;
            $receipt.outcome = 'FAIL' }
    }
    if (Test-Path -LiteralPath $output -PathType Container) {
        if (-not [string]::IsNullOrWhiteSpace($tracePath)) {
            Trace-Point 'trace_export_enter' $traceCase
            try {
                Copy-Item -LiteralPath $tracePath -Destination $receipt.timing_trace_export_path `
                    -ErrorAction Stop
                $receipt.timing_trace_export = 'EXPORTED'
            } catch {
                $receipt.timing_trace_export = 'FAILED'
                $receipt.timing_trace_error = $_.Exception.Message
                $receipt.outcome = 'FAIL'
            }
        }
        Save-Receipt
    }
}
if ($receipt.outcome -cne 'PASS') { exit 1 }
