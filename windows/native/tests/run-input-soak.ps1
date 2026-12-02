param(
    [ValidateSet('Start','Run','Status','Stop','SelfTest')][string]$Action = 'Status',
    [string]$OutputRoot = '',
    [string]$SourceRoot = '',
    [string]$PacketRoot = '',
    [string]$PrebuiltDirectory = '',
    [string]$ExternalPrebuiltReceiptSha256 = '',
    [string]$ExpectedDllSha256 = '',
    [string]$StateReceipt = '',
    [Nullable[bool]]$ExpectedDoctorEnabled = $null,
    [Nullable[bool]]$ExpectedAnalysisEnabled = $null,
    [string]$ToolchainBin = 'C:\LiuKaiTestLocal\mingw64\bin',
    [int]$DurationSeconds = 3600
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
. (Join-Path $PSScriptRoot 'input-performance-evidence.ps1')
$utf8 = New-Object Text.UTF8Encoding($false)
$ps = Join-Path $PSHOME 'powershell.exe'

function Require([bool]$ok, [string]$message) {
    if (-not $ok) { throw $message }
}
function Quote([string]$value) {
    Require (-not $value.Contains([char]34)) 'Quote in command argument.'
    return ([string][char]34) + $value + ([string][char]34)
}
function Read-Json([string]$path) {
    for ($attempt = 0; $attempt -lt 5; $attempt++) {
        try {
            return ([IO.File]::ReadAllText($path, [Text.Encoding]::UTF8) |
                ConvertFrom-Json)
        } catch {
            if ($attempt -eq 4) { throw }
            Start-Sleep -Milliseconds 50
        }
    }
}
function Write-Json([string]$path, $value) {
    $json = $value | ConvertTo-Json -Depth 10
    [IO.File]::WriteAllText($path, $json, $utf8)
}
function Append-JsonLine([string]$path, $value) {
    [IO.File]::AppendAllText($path,
        (($value | ConvertTo-Json -Depth 6 -Compress) + "`n"), $utf8)
}
function Get-Output([string]$value) {
    Require (-not [string]::IsNullOrWhiteSpace($value)) 'OutputRoot required.'
    $full = [IO.Path]::GetFullPath($value).TrimEnd([char]'\')
    Require ($full.StartsWith('C:\LiuKaiOutput\',
        [StringComparison]::OrdinalIgnoreCase)) `
        'OutputRoot must be below C:\LiuKaiOutput in the Sandbox guest.'
    return $full
}
function Assert-PrebuiltHostContract([string]$prebuilt, [string]$packet,
                                     [string]$source, [string]$expectedSha) {
    $contractPath = Join-Path $prebuilt 'host-contract-result.json'
    Require (Test-Path -LiteralPath $contractPath -PathType Leaf) `
        'Prebuilt host contract missing.'
    $actualSha = (Get-FileHash -LiteralPath $contractPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if (-not [string]::IsNullOrWhiteSpace($expectedSha)) {
        Require ($expectedSha -cmatch '^[0-9a-f]{64}$' -and
            [IO.Path]::GetDirectoryName($prebuilt) -ieq $packet -and
            $actualSha -ceq $expectedSha) `
            'Pinned external prebuilt receipt or packet location changed.'
    }
    $contract = Read-Json $contractPath
    Require ($contract.outcome -ceq 'PASS' -and
        $contract.true_os_input -ceq 'NOT_COVERED') `
        'Prebuilt host contract did not pass.'
    if (-not [string]::IsNullOrWhiteSpace($expectedSha)) {
        Require ($contract.schema -ceq 'liukai-input-host-contract-v1' -and
            $contract.mode -ceq 'host_contract_only' -and
            $contract.contract_count -eq 46) `
            'External host contract receipt mismatch.'
        $tests = Join-Path $source 'windows\native\tests'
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
    }
    return $actualSha
}
function Assert-Case($runner, $fixture, [string]$hostKind,
                     [int]$interval, [string]$dllHash) {
    Require ($runner.schema -ceq 'liukai-input-sandbox-run-v1' -and
        $runner.outcome -ceq 'PASS' -and
        $runner.true_os_input -ceq 'COVERED') 'Runner did not cover real host input.'
    Require ($runner.requested_host_kind -ceq $hostKind -and
        $runner.key_interval_ms -eq $interval -and
        $runner.expected_dll_sha256 -ceq $dllHash) `
        'Runner request or DLL identity mismatch.'
    Require ($fixture.schema -ceq 'liukai-input-host-run-v1' -and
        $fixture.outcome -ceq 'PASS' -and
        $fixture.true_os_input -ceq 'COVERED') 'Fixture did not pass real input.'
    Require ($fixture.actual_host_kind -ceq $hostKind -and
        $fixture.key_interval_ms -eq $interval -and
        $fixture.actual_dll_sha256 -ceq $dllHash -and
        $fixture.loaded_dll_count -eq 1) 'Fixture host or installed DLL mismatch.'
    Require ($fixture.expected_text -ceq $fixture.actual_text) `
        'Fixture text mismatch.'
    if ($hostKind -ceq 'wpf_textbox') {
        Require ($fixture.wpf_readiness_mode -ceq 'focused_view_ready' -and
            $fixture.focused_view_readiness.ready -eq $true) `
            'WPF focused view was not ready.'
    }
}
function Get-FinalOutcome([int]$target, [double]$elapsed,
                          [int]$completed, [bool]$stopped) {
    if ($stopped) { return 'STOPPED' }
    if ($target -ge 3600 -and $elapsed -ge 3600 -and $completed -gt 0) {
        return 'PASS'
    }
    return 'NOT_COVERED'
}
function Get-RegisteredDll {
    $root = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
        [Microsoft.Win32.RegistryHive]::ClassesRoot,
        [Microsoft.Win32.RegistryView]::Registry64)
    try {
        $key = $root.OpenSubKey(
            'CLSID\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\InprocServer32')
        Require ($null -ne $key) 'Installed x64 COM registration missing.'
        try { $path = [string]$key.GetValue('') }
        finally { $key.Dispose() }
    } finally { $root.Dispose() }
    Require ([IO.Path]::IsPathRooted($path) -and
        [IO.File]::Exists($path)) 'Installed x64 DLL path missing.'
    return [IO.Path]::GetFullPath($path)
}
function Get-Worker([string]$output) {
    $launch = Read-Json (Join-Path $output 'launch.json')
    $worker = $null
    if ($launch.PSObject.Properties['worker_pid'] -and $launch.worker_pid) {
        $worker = Get-Process -Id ([int]$launch.worker_pid) -ErrorAction SilentlyContinue
        if ($worker -and $launch.worker_start_utc) {
            try {
                if ($worker.StartTime.ToUniversalTime().ToString('o') -cne
                    $launch.worker_start_utc) { $worker = $null }
            } catch { $worker = $null }
        }
    }
    return $worker
}
function Sample-Resources([string]$path, [int]$round,
                          [string]$caseId, [int]$runnerPid,
                          [DateTime]$caseStart) {
    $processes = @()
    $total = 0
    $fixtureCount = 0
    $runnerCount = 0
    $runner = Get-Process -Id $runnerPid -ErrorAction SilentlyContinue
    if ($runner) { $processes += $runner }
    $others = @(Get-Process -Name input_host_fixture,ctfmon,LiuKaiSettings `
        -ErrorAction SilentlyContinue)
    foreach ($item in $others) {
        try {
            if ($runner -and $item.SessionId -eq $runner.SessionId -and
                ($item.ProcessName -ne 'input_host_fixture' -or
                $item.StartTime.ToUniversalTime() -ge $caseStart.AddSeconds(-2))) {
                $processes += $item
            }
        } catch { continue }
    }
    foreach ($item in $processes) {
        try {
            $item.Refresh()
            $record = [ordered]@{
                utc = [DateTime]::UtcNow.ToString('o')
                round = $round; case_id = $caseId
                process = $item.ProcessName; pid = $item.Id
                session_id = $item.SessionId
                process_start_utc = $item.StartTime.ToUniversalTime().ToString('o')
                private_bytes = $item.PrivateMemorySize64
                working_set_bytes = $item.WorkingSet64
                handles = $item.HandleCount
            }
        } catch { continue }
        Append-JsonLine $path $record
        $total++
        if ($item.ProcessName -ceq 'input_host_fixture') { $fixtureCount++ }
        if ($item.Id -eq $runnerPid) { $runnerCount++ }
    }
    return [pscustomobject]@{ total=$total; fixture=$fixtureCount;
        runner=$runnerCount }
}

if ($Action -ceq 'SelfTest') {
    $hash = 'a' * 64
    $runner = [pscustomobject]@{
        schema='liukai-input-sandbox-run-v1'; outcome='PASS'
        true_os_input='COVERED'; requested_host_kind='richedit50w'
        key_interval_ms=20; expected_dll_sha256=$hash
    }
    $fixture = [pscustomobject]@{
        schema='liukai-input-host-run-v1'; outcome='PASS'
        true_os_input='COVERED'; actual_host_kind='richedit50w'
        key_interval_ms=20; actual_dll_sha256=$hash
        loaded_dll_count=1; expected_text='abc'; actual_text='abc'
    }
    Assert-Case $runner $fixture 'richedit50w' 20 $hash
    $fixture.actual_text = 'ab'
    $rejected = $false
    try { Assert-Case $runner $fixture 'richedit50w' 20 $hash }
    catch { $rejected = $true }
    Require $rejected 'Self-test did not reject dropped text.'
    $fixture.actual_text = 'abc'
    $fixture.actual_host_kind = 'wpf_textbox'
    $fixture | Add-Member -NotePropertyName wpf_readiness_mode `
        -NotePropertyValue 'immediate'
    $fixture | Add-Member -NotePropertyName focused_view_readiness `
        -NotePropertyValue ([pscustomobject]@{ready=$false})
    $runner.requested_host_kind = 'wpf_textbox'
    $rejected = $false
    try { Assert-Case $runner $fixture 'wpf_textbox' 20 $hash }
    catch { $rejected = $true }
    Require $rejected 'Self-test did not reject unready WPF.'
    Require ((Get-FinalOutcome 3600 3600 1 $false) -ceq 'PASS') `
        'One-hour pass classification failed.'
    Require ((Get-FinalOutcome 60 60 1 $false) -ceq 'NOT_COVERED') `
        'Short run was incorrectly qualified.'
    Require ((Get-FinalOutcome 3600 3600 1 $true) -ceq 'STOPPED') `
        'Stop classification failed.'
    Write-Output 'PASS: soak receipt and duration self-test'
    exit 0
}

$output = Get-Output $OutputRoot
$launchPath = Join-Path $output 'launch.json'
$summaryPath = Join-Path $output 'soak-result.json'
$stopPath = Join-Path $output 'stop.request'

if ($Action -ceq 'Start') {
    Require ($env:USERNAME -ceq 'WDAGUtilityAccount' -or
        $env:USERNAME -cmatch '^LKDWF_[0-9a-f]{8}$') `
        'Owned Sandbox guest account required.'
    Require (-not (Test-Path -LiteralPath $output)) 'Output already exists.'
    Require ($ExpectedDllSha256 -cmatch '^[0-9a-f]{64}$') `
        'Expected DLL SHA-256 must be lower-case hex.'
    Require ($null -ne $ExpectedDoctorEnabled -and
        $null -ne $ExpectedAnalysisEnabled) 'Expected state booleans required.'
    Require ($DurationSeconds -ge 1 -and $DurationSeconds -le 3600) `
        'DurationSeconds must be 1 through 3600.'
    $source = (Resolve-Path -LiteralPath $SourceRoot -ErrorAction Stop).Path
    $packet = (Resolve-Path -LiteralPath $PacketRoot -ErrorAction Stop).Path
    $prebuilt = (Resolve-Path -LiteralPath $PrebuiltDirectory -ErrorAction Stop).Path
    $state = (Resolve-Path -LiteralPath $StateReceipt -ErrorAction Stop).Path
    $prebuiltSha = Assert-PrebuiltHostContract $prebuilt $packet $source `
        $ExternalPrebuiltReceiptSha256
    Require (Test-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') `
        -PathType Leaf) 'Guest compiler missing.'
    $dll = Get-RegisteredDll
    Require ((Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant() `
        -ceq $ExpectedDllSha256) 'Registered installed DLL hash mismatch.'
    $stateHash = (Get-FileHash -LiteralPath $state -Algorithm SHA256).Hash.ToLowerInvariant()
    $stateBefore = Assert-InputStateReceipt $state $stateHash `
        ([bool]$ExpectedDoctorEnabled) ([bool]$ExpectedAnalysisEnabled)
    [IO.Directory]::CreateDirectory($output) | Out-Null
    $launch = [ordered]@{
        schema = 'liukai-input-soak-launch-v1'
        utc_created = [DateTime]::UtcNow.ToString('o')
        source_root = $source; packet_root = $packet
        prebuilt_directory = $prebuilt
        prebuilt_receipt_sha256 = $prebuiltSha
        external_prebuilt_receipt_sha256 = $ExternalPrebuiltReceiptSha256
        expected_dll_sha256 = $ExpectedDllSha256
        installed_dll_path = $dll
        state_receipt_path = $state
        state_receipt_sha256 = $stateHash
        state_observed_utc = $stateBefore.utc_observed
        expected_doctor_enabled = [bool]$ExpectedDoctorEnabled
        expected_analysis_enabled = [bool]$ExpectedAnalysisEnabled
        toolchain_bin = $ToolchainBin; duration_seconds = $DurationSeconds
    }
    Write-Json $launchPath $launch
    try {
        $args = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ' +
            (Quote $PSCommandPath) + ' -Action Run -OutputRoot ' + (Quote $output)
        $worker = Start-Process -FilePath $ps -ArgumentList $args `
            -WorkingDirectory $env:TEMP -WindowStyle Hidden -PassThru `
            -RedirectStandardOutput (Join-Path $output 'worker.stdout.txt') `
            -RedirectStandardError (Join-Path $output 'worker.stderr.txt')
        $launch.worker_pid = $worker.Id
        $launch.worker_start_utc = $worker.StartTime.ToUniversalTime().ToString('o')
        Write-Json $launchPath $launch
        Write-Output ($launch | ConvertTo-Json -Depth 5)
        exit 0
    } catch {
        Write-Json $summaryPath ([ordered]@{
            schema='liukai-input-soak-v1'; outcome='FAIL'
            error_reason=('launch_failed: ' + $_.Exception.Message)
            utc_finished=[DateTime]::UtcNow.ToString('o')
        })
        throw
    }
}

Require (Test-Path -LiteralPath $launchPath -PathType Leaf) 'Launch receipt missing.'
if ($Action -ceq 'Status' -or $Action -ceq 'Stop') {
    if ($Action -ceq 'Stop' -and -not (Test-Path -LiteralPath $summaryPath -PathType Leaf)) {
        [IO.File]::WriteAllText($stopPath, [DateTime]::UtcNow.ToString('o'), $utf8)
    }
    $worker = Get-Worker $output
    $receipt = if (Test-Path -LiteralPath $summaryPath -PathType Leaf) {
        Read-Json $summaryPath
    } else { [pscustomobject]@{ outcome='STARTING' } }
    $launchStatus = Read-Json $launchPath
    $startingGrace = $receipt.outcome -ceq 'STARTING' -and
        ([DateTime]::UtcNow - [DateTime]::Parse($launchStatus.utc_created)).TotalSeconds -lt 15
    if ($Action -ceq 'Stop' -and $receipt.outcome -ceq 'RUNNING') {
        [IO.File]::WriteAllText($stopPath, [DateTime]::UtcNow.ToString('o'), $utf8)
    }
    $observed = if ($worker -or $startingGrace) { $receipt.outcome } elseif (
        $receipt.outcome -ceq 'RUNNING' -or $receipt.outcome -ceq 'STARTING') {
        'CRASHED'
    } else { $receipt.outcome }
    Write-Output ([ordered]@{
        schema='liukai-input-soak-status-v1'
        observed_outcome=$observed
        worker_running=($null -ne $worker)
        stop_requested=(Test-Path -LiteralPath $stopPath -PathType Leaf)
        receipt=$receipt
    } | ConvertTo-Json -Depth 8)
    if ($observed -ceq 'CRASHED' -or $observed -ceq 'FAIL') { exit 1 }
    exit 0
}

Require ($Action -ceq 'Run') 'Unknown action.'
Require ($env:USERNAME -ceq 'WDAGUtilityAccount' -or
    $env:USERNAME -cmatch '^LKDWF_[0-9a-f]{8}$') `
    'Owned Sandbox guest account required.'
$claimPath = Join-Path $output 'run.claim'
$claim = [IO.File]::Open($claimPath, [IO.FileMode]::CreateNew,
    [IO.FileAccess]::Write, [IO.FileShare]::None)
$claim.Dispose()
$launch = Read-Json $launchPath
Require ($launch.schema -ceq 'liukai-input-soak-launch-v1') 'Launch schema mismatch.'
$summary = [ordered]@{
    schema='liukai-input-soak-v1'; outcome='RUNNING'
    utc_started=[DateTime]::UtcNow.ToString('o')
    heartbeat_utc=[DateTime]::UtcNow.ToString('o')
    target_seconds=[int]$launch.duration_seconds
    expected_dll_sha256=$launch.expected_dll_sha256
    installed_dll_path=$launch.installed_dll_path
    prebuilt_receipt_sha256=$launch.prebuilt_receipt_sha256
    completed_rounds=0; completed_cases=0; resource_samples=0
    fixture_resource_samples=0; resource_coverage='NOT_COVERED'
    last_case=$null; error_reason=$null
}
Write-Json $summaryPath $summary
$clock = $null
try {
    Require ($launch.expected_dll_sha256 -cmatch '^[0-9a-f]{64}$') 'Invalid launch hash.'
    Require ($launch.duration_seconds -ge 1 -and $launch.duration_seconds -le 3600) `
        'Invalid launch duration.'
    Require ((Get-FileHash -LiteralPath $launch.installed_dll_path `
        -Algorithm SHA256).Hash.ToLowerInvariant() -ceq
        $launch.expected_dll_sha256) 'Installed DLL changed before soak.'
    Require ((Assert-PrebuiltHostContract $launch.prebuilt_directory `
        $launch.packet_root $launch.source_root `
        $launch.external_prebuilt_receipt_sha256) -ceq
        $launch.prebuilt_receipt_sha256) 'Prebuilt receipt changed before soak.'
    Require ($launch.expected_doctor_enabled -is [bool] -and
        $launch.expected_analysis_enabled -is [bool]) `
        'Launch state booleans missing.'
    $summary.state_before = Assert-InputStateReceipt `
        $launch.state_receipt_path $launch.state_receipt_sha256 `
        $launch.expected_doctor_enabled $launch.expected_analysis_enabled
    $runnerScript = Join-Path $launch.source_root `
        'windows\native\tests\run-input-sandbox-tests.ps1'
    Require (Test-Path -LiteralPath $runnerScript -PathType Leaf) 'Real host runner missing.'
    $caseRoot = Join-Path $output 'cases'
    [IO.Directory]::CreateDirectory($caseRoot) | Out-Null
    $caseLog = Join-Path $output 'cases.jsonl'
    $resourceLog = Join-Path $output 'resources.jsonl'
    $cases = @(
        @{host='winforms_textbox'; interval=20},
        @{host='richedit50w'; interval=20},
        @{host='wpf_textbox'; interval=20},
        @{host='winforms_textbox'; interval=40},
        @{host='richedit50w'; interval=40},
        @{host='wpf_textbox'; interval=40}
    )
    $round = 0
    $summary.workload_started_utc = [DateTime]::UtcNow.ToString('o')
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt [int]$launch.duration_seconds) {
        $round++
        foreach ($case in $cases) {
            if (Test-Path -LiteralPath $stopPath -PathType Leaf) { break }
            $summary.heartbeat_utc = [DateTime]::UtcNow.ToString('o')
            $id = ('round-{0:D5}-{1}-{2}' -f $round,$case.host,$case.interval)
            $summary.last_case = $id
            Write-Json $summaryPath $summary
            $stateBefore = Assert-InputLiveState $summary.state_before `
                $launch.expected_doctor_enabled $launch.expected_analysis_enabled
            Require ((Get-FileHash -LiteralPath $launch.installed_dll_path `
                -Algorithm SHA256).Hash.ToLowerInvariant() -ceq
                $launch.expected_dll_sha256) 'Installed DLL changed during soak.'
            $caseOutput = Join-Path $caseRoot $id
            [IO.Directory]::CreateDirectory($caseOutput) | Out-Null
            $args = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ' +
                (Quote $runnerScript) +
                ' -SourceRoot ' + (Quote $launch.source_root) +
                ' -PacketRoot ' + (Quote $launch.packet_root) +
                ' -OutputRoot ' + (Quote $caseOutput) +
                ' -PrebuiltDirectory ' + (Quote $launch.prebuilt_directory) +
                ' -ToolchainBin ' + (Quote $launch.toolchain_bin) +
                ' -ExpectedDllSha256 ' + $launch.expected_dll_sha256 +
                ' -HostKind ' + $case.host + ' -Sequence basic' +
                ' -ProfileEntry default_or_hotkey -FocusScenario steady' +
                ' -KeyIntervalMs ' + $case.interval + ' -TimeoutMs 20000'
            if ($case.host -ceq 'wpf_textbox') { $args += ' -WpfFocusedViewReady' }
            $started = [DateTime]::UtcNow
            $child = Start-Process -FilePath $ps -ArgumentList $args `
                -WorkingDirectory $env:TEMP -WindowStyle Hidden -PassThru `
                -RedirectStandardOutput (Join-Path $caseOutput 'runner.stdout.txt') `
                -RedirectStandardError (Join-Path $caseOutput 'runner.stderr.txt')
            $null = $child.Handle
            $caseRunnerSamples = 0
            $caseFixtureSamples = 0
            while (-not $child.WaitForExit(250)) {
                $sample = Sample-Resources $resourceLog $round $id $child.Id $started
                $summary.resource_samples += $sample.total
                $summary.fixture_resource_samples += $sample.fixture
                $caseRunnerSamples += $sample.runner
                $caseFixtureSamples += $sample.fixture
                if (([DateTime]::UtcNow - $started).TotalSeconds -gt 90) {
                    if (-not $child.HasExited) { $child.Kill() }
                    throw ($id + ' exceeded 90 seconds; runner killed, inspect child processes.')
                }
            }
            $stateAfter = Assert-InputLiveState $summary.state_before `
                $launch.expected_doctor_enabled $launch.expected_analysis_enabled
            $runs = @(Get-ChildItem -LiteralPath $caseOutput -Directory `
                -Filter 'input-host-*')
            Require ($runs.Count -eq 1) ($id + ': expected one raw host run.')
            $runnerPath = Join-Path $runs[0].FullName 'runner-result.json'
            $fixturePath = Join-Path $runs[0].FullName 'fixture-result.json'
            Require ([IO.File]::Exists($runnerPath) -and
                [IO.File]::Exists($fixturePath)) ($id + ': raw receipt missing.')
            $runner = Read-Json $runnerPath
            $fixture = Read-Json $fixturePath
            $caseReceipt = [ordered]@{
                id=$id; round=$round; host=$case.host; interval_ms=$case.interval
                started_utc=$started.ToString('o')
                finished_utc=[DateTime]::UtcNow.ToString('o')
                exit_code=[int]$child.ExitCode; runner_result=$runnerPath
                fixture_result=$fixturePath; outcome='FAIL'
                true_os_input=$runner.true_os_input
                runner_resource_samples=$caseRunnerSamples
                fixture_resource_samples=$caseFixtureSamples
                state_before_utc=$stateBefore.utc_observed
                state_after_utc=$stateAfter.utc_observed
            }
            $caseError = $null
            try {
                Require ($child.ExitCode -eq 0) ($id + ': runner exit ' + $child.ExitCode)
                Assert-Case $runner $fixture $case.host $case.interval `
                    $launch.expected_dll_sha256
                Assert-InputResourceCoverage $caseRunnerSamples $caseFixtureSamples
                $caseReceipt.outcome = 'PASS'
            } catch {
                $caseError = $_.Exception.Message
                $caseReceipt.error_reason = $caseError
            }
            Append-JsonLine $caseLog $caseReceipt
            if ($caseError) { throw $caseError }
            $summary.completed_cases++
            $summary.heartbeat_utc = [DateTime]::UtcNow.ToString('o')
            Write-Json $summaryPath $summary
        }
        if (Test-Path -LiteralPath $stopPath -PathType Leaf) { break }
        $summary.completed_rounds++
        $summary.heartbeat_utc = [DateTime]::UtcNow.ToString('o')
        Write-Json $summaryPath $summary
    }
    $summary.elapsed_seconds = [math]::Round($clock.Elapsed.TotalSeconds, 3)
    $summary.workload_elapsed_seconds = $summary.elapsed_seconds
    $summary.state_after = Assert-InputStateReceipt `
        $launch.state_receipt_path $launch.state_receipt_sha256 `
        $launch.expected_doctor_enabled $launch.expected_analysis_enabled
    $summary.outcome = Get-FinalOutcome ([int]$launch.duration_seconds) `
        $clock.Elapsed.TotalSeconds $summary.completed_cases `
        (Test-Path -LiteralPath $stopPath -PathType Leaf)
    if ($summary.outcome -ceq 'PASS') {
        Require ($summary.completed_rounds -gt 0) 'No complete input round.'
        Require ($summary.resource_samples -gt 0 -and
            $summary.fixture_resource_samples -gt 0) `
            'No fixture resource trend samples.'
        $summary.resource_coverage = 'COVERED'
    }
} catch {
    $summary.outcome = 'FAIL'
    $summary.error_reason = $_.Exception.Message
    $summary.error_line = $_.InvocationInfo.ScriptLineNumber
} finally {
    if ($null -ne $clock) { $clock.Stop() }
    $summary.utc_finished = [DateTime]::UtcNow.ToString('o')
    $summary.heartbeat_utc = $summary.utc_finished
    Write-Json $summaryPath $summary
}
Write-Output ($summary | ConvertTo-Json -Depth 6)
if ($summary.outcome -cne 'PASS') { exit 1 }
