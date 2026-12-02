param([Parameter(Mandatory=$true)][string]$WorkDir)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
. (Join-Path $PSScriptRoot 'input-performance-evidence.ps1')

function Expect-Rejection([scriptblock]$check, [string]$message) {
    $rejected = $false
    try { & $check | Out-Null } catch { $rejected = $true }
    Require-InputEvidence $rejected $message
}

$work = [IO.Path]::GetFullPath($WorkDir)
Require-InputEvidence (-not (Test-Path -LiteralPath $work)) `
    'Evidence test work directory already exists.'
[IO.Directory]::CreateDirectory($work) | Out-Null
$statePath = Join-Path $work 'state.json'
$settingsPath = Join-Path $work 'LiuKaiSettings.exe'
$doctorPath = Join-Path $work 'doctor-control-v1.bin'
$analysisPath = Join-Path $work 'snapshot.tsv'
function Write-TestDoctorControl([bool]$enabled) {
    $bytes = New-Object byte[] 68
    [BitConverter]::GetBytes([uint32]0x43444b4c).CopyTo($bytes, 0)
    [BitConverter]::GetBytes([uint32]2).CopyTo($bytes, 4)
    [BitConverter]::GetBytes([uint32][int]$enabled).CopyTo($bytes, 8)
    [BitConverter]::GetBytes([uint32](
        [LiuKaiInputLiveControlV1]::TestCrc($bytes, 64))).CopyTo($bytes, 64)
    [IO.File]::WriteAllBytes($doctorPath, $bytes)
}
function Write-TestAnalysisControl([bool]$enabled, [bool]$appendPair=$false) {
    $flag = if ($enabled) { '1' } else { '0' }
    $consent = if ($enabled) { '1' } else { '0' }
    $body = "LIUKAI_ANALYSIS`t1`nCONTROL`t$flag`t$consent`t1`t0`t0`t0`n"
    if ($appendPair) { $body += "PAIR`textra`tright`tUNKNOWN`t1`t0`t0`n" }
    [IO.File]::WriteAllText($analysisPath, $body,
        (New-Object Text.UTF8Encoding($false)))
}
Write-TestDoctorControl $true
Write-TestAnalysisControl $false
[IO.File]::WriteAllText($settingsPath, 'test Settings identity',
    (New-Object Text.UTF8Encoding($false)))
$settingsHash = (Get-FileHash -LiteralPath $settingsPath -Algorithm SHA256).Hash.ToLowerInvariant()
$state = [ordered]@{
    schema='liukai-settings-state-receipt-v1'; outcome='PASS'
    matches_expected=$true
    utc_finished=[DateTime]::UtcNow.ToString('o')
    account_sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    session_id=(Get-Process -Id $PID).SessionId
    settings_exe=$settingsPath; settings_sha256=$settingsHash
    expected_doctor=$true; expected_analysis=$false
    doctor_ui=[ordered]@{outcome='COVERED'; fresh_process=$true;
        closed=$true; toggle_enabled=$true; toggle_checked=$true}
    analysis_ui=[ordered]@{outcome='COVERED'; fresh_process=$true;
        closed=$true; toggle_enabled=$true; toggle_checked=$false}
    doctor_control=[ordered]@{path=$doctorPath; outcome='COVERED'; header=[ordered]@{
        enabled=$true; crc_verified=$true; pending_clear=$false; failure=0}}
    analysis_control=[ordered]@{path=$analysisPath; outcome='COVERED'; header=[ordered]@{
        enabled=$false; header_only=$true}}
}
function Write-TestState {
    [IO.File]::WriteAllText($statePath, ($state | ConvertTo-Json -Depth 4),
        (New-Object Text.UTF8Encoding($false)))
    return (Get-FileHash -LiteralPath $statePath -Algorithm SHA256).Hash.ToLowerInvariant()
}

$stateHash = Write-TestState
$observed = Assert-InputStateReceipt $statePath $stateHash $true $false
Require-InputEvidence ($observed.sha256 -ceq $stateHash -and
    $observed.doctor_enabled -eq $true -and
    $observed.analysis_enabled -eq $false -and
    $observed.utc_observed -is [string] -and
    $observed.doctor_control_path -ceq $doctorPath -and
    $observed.analysis_control_path -ceq $analysisPath) `
    'Valid state receipt rejected.'
Require-InputEvidence ((Assert-InputLiveState $observed $true $false).utc_observed `
    -is [string]) 'Valid live boundary state rejected.'
Write-TestDoctorControl $false
Expect-Rejection { Assert-InputLiveState $observed $true $false } `
    'Live Doctor OFF was accepted with a pinned historical ON receipt.'
Write-TestDoctorControl $true
Write-TestAnalysisControl $true
Expect-Rejection { Assert-InputLiveState $observed $true $false } `
    'Live Analysis ON was accepted with a pinned historical OFF receipt.'
Write-TestAnalysisControl $false $true
Require-InputEvidence ((Assert-InputLiveState $observed $true $false).utc_observed `
    -is [string]) `
    'Normal Analysis payload append was rejected due to changing file SHA.'
Expect-Rejection { Assert-InputLiveState $observed $false $false } `
    'Live boundary accepted flags inconsistent with its pinned receipt.'
Expect-Rejection { Assert-InputStateReceipt $statePath $stateHash $false $false } `
    'Wrong Doctor state was accepted.'
$state.expected_analysis = $true
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $stateHash $true $false } `
    'Changed state receipt hash was accepted.'
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Wrong Analysis state was accepted.'
$state.expected_analysis = $false
$state.outcome = 'FAIL'
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Failed independent observation was accepted.'
$state.outcome = 'PASS'
$state.Remove('expected_doctor')
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Missing Doctor flag was accepted.'
$state.expected_doctor = $true
$state.doctor_ui.toggle_checked = $false
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Conflicting fresh UI readback was accepted.'
$state.doctor_ui.toggle_checked = $true
$state.analysis_control.header.enabled = $true
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Conflicting persisted control readback was accepted.'
$state.analysis_control.header.enabled = $false
$state.matches_expected = 'true'
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Non-boolean observer match flag was accepted.'
$state.matches_expected = $true
$state.settings_sha256 = 'a' * 64
$changedHash = Write-TestState
Expect-Rejection { Assert-InputStateReceipt $statePath $changedHash $true $false } `
    'Changed Settings executable identity was accepted.'

$fixture = [pscustomobject]@{
    expected_send_count = 6
    actual_send_count = 6
    expected_text = 'expected text'
    actual_text = 'expected text'
    send = [pscustomobject]@{
        started_monotonic_ns=1000000000
        events=@(
        [pscustomobject]@{
            down=[pscustomobject]@{
                started_monotonic_ns=1000000000
                finished_monotonic_ns=1001000000}
            up=[pscustomobject]@{
                started_monotonic_ns=1002000000
                finished_monotonic_ns=1003000000}},
        [pscustomobject]@{
            down=[pscustomobject]@{
                started_monotonic_ns=1020000000
                finished_monotonic_ns=1021000000}
            up=[pscustomobject]@{
                started_monotonic_ns=1022000000
                finished_monotonic_ns=1023000000}},
        [pscustomobject]@{
            down=[pscustomobject]@{
                started_monotonic_ns=1040000000
                finished_monotonic_ns=1041000000}
            up=[pscustomobject]@{
                started_monotonic_ns=1042000000
                finished_monotonic_ns=1043000000}}
    )}
    text_readback = [pscustomobject]@{
        started_monotonic_ns=1060000000
        finished_monotonic_ns=1065000000
        matches_expected=$true}
}
$intervals = Get-InputFixtureIntervals $fixture
Require-InputEvidence ($intervals.Count -eq 2 -and
    $intervals[0] -eq 20 -and $intervals[1] -eq 20) `
    'Valid raw intervals were not derived.'
$fixture.send.events[1].down.started_monotonic_ns = 1000000000
Expect-Rejection { Get-InputFixtureIntervals $fixture } `
    'Nonmonotonic key times were accepted.'
$fixture.send.events[1].down.started_monotonic_ns = 1020000000
$fixture.expected_send_count = 8
Expect-Rejection { Get-InputFixtureIntervals $fixture } `
    'Incomplete key timing evidence was accepted.'
$fixture.expected_send_count = 6
$fixture.actual_send_count = 4
Expect-Rejection { Get-InputFixtureIntervals $fixture } `
    'Incomplete actual SendInput count was accepted.'
$fixture.actual_send_count = 6

$readback = Get-InputFixtureTextReadback $fixture
Require-InputEvidence (
    $readback.readback_latency_upper_bound_ms -eq 25 -and
    $readback.first_send_to_full_text_observed_duration_ms -eq 65) `
    'Successful full-text readback timing bounds were not derived.'

$savedTextReadback = $fixture.text_readback
$fixture.PSObject.Properties.Remove('text_readback')
Expect-Rejection { Get-InputFixtureTextReadback $fixture } `
    'Missing text readback evidence was accepted.'
$fixture | Add-Member -MemberType NoteProperty `
    -Name text_readback -Value $savedTextReadback

$fixture.text_readback.started_monotonic_ns =
    $fixture.send.events[2].up.finished_monotonic_ns
Expect-Rejection { Get-InputFixtureTextReadback $fixture } `
    'Text readback that did not start after the last corpus event was accepted.'
$fixture.text_readback.started_monotonic_ns = 1060000000
$fixture.text_readback.finished_monotonic_ns = 1059000000
Expect-Rejection { Get-InputFixtureTextReadback $fixture } `
    'Reversed text readback timestamps were accepted.'
$fixture.text_readback.finished_monotonic_ns = 1065000000

$fixture.actual_text = 'expected'
$fixture.text_readback.matches_expected = $false
Expect-Rejection { Get-InputFixtureTextReadback $fixture } `
    'Incomplete text was accepted with readback timestamps.'

$fixture.actual_text = $fixture.expected_text
$fixture.text_readback.matches_expected = $true
foreach ($event in $fixture.send.events) {
    $event.down.finished_monotonic_ns = $event.down.started_monotonic_ns
    $event.up.started_monotonic_ns = $event.down.finished_monotonic_ns
    $event.up.finished_monotonic_ns = $event.up.started_monotonic_ns
}
$fixture.text_readback.finished_monotonic_ns = 1065000000
$readback = Get-InputFixtureTextReadback $fixture
Require-InputEvidence (
    $readback.readback_latency_upper_bound_ms -eq 25 -and
    $readback.first_send_to_full_text_observed_duration_ms -eq 65) `
    'Valid same-tick key event timing was not accepted.'

$fixture.text_readback.started_monotonic_ns = 1065000000
$fixture.text_readback.finished_monotonic_ns = 1065000000
$readback = Get-InputFixtureTextReadback $fixture
Require-InputEvidence (
    $readback.readback_latency_upper_bound_ms -eq 25 -and
    $readback.first_send_to_full_text_observed_duration_ms -eq 65) `
    'Valid same-tick text readback timing was not accepted.'

Assert-InputResourceCoverage 1 1
Expect-Rejection { Assert-InputResourceCoverage 1 0 } `
    'Case without fixture resource sample was accepted.'
Expect-Rejection { Assert-InputResourceCoverage 0 1 } `
    'Case without runner resource sample was accepted.'
Require-InputEvidence ((Get-InputLoadQualification 'busy' 0.75 35) -ceq
    'ACHIEVED') 'Observed busy load was rejected.'
Require-InputEvidence ((Get-InputLoadQualification 'busy' 0.1 35) -ceq
    'NOT_COVERED') 'Unachieved busy load was accepted.'
Require-InputEvidence ((Get-InputLoadQualification 'idle' 0.01 4) -ceq
    'OBSERVED') 'Idle observation was rejected.'

Write-Output 'PASS: input performance evidence contracts'
