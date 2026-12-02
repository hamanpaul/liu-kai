function Require-InputEvidence([bool]$ok, [string]$message) {
    if (-not $ok) { throw $message }
}

function Get-InputEvidenceProperty($value, [string]$name) {
    Require-InputEvidence ($null -ne $value) ('Missing evidence object: ' + $name)
    $property = $value.PSObject.Properties[$name]
    Require-InputEvidence ($null -ne $property) ('Missing evidence field: ' + $name)
    return $property.Value
}

function Get-InputEvidenceBoolean($value, [string]$name) {
    $flag = Get-InputEvidenceProperty $value $name
    Require-InputEvidence ($flag -is [bool]) `
        ('Evidence field must be a JSON boolean: ' + $name)
    return $flag
}

Add-Type -TypeDefinition @'
using System;
using System.Globalization;
using System.IO;
using System.Text;

public static class LiuKaiInputLiveControlV1 {
    static void Need(bool valid) {
        if (!valid) throw new InvalidDataException("Invalid persisted input control.");
    }
    static void Need(bool valid, string detail) {
        if (!valid) throw new InvalidDataException("Invalid persisted input control: " + detail);
    }
    public static byte[] ReadBounded(string path, int maximum) {
        using (var file = new FileStream(path, FileMode.Open, FileAccess.Read,
                   FileShare.ReadWrite | FileShare.Delete)) {
            Need(file.Length > 0 && file.Length <= maximum);
            byte[] bytes = new byte[(int)file.Length];
            int offset = 0;
            while (offset < bytes.Length) {
                int count = file.Read(bytes, offset, bytes.Length - offset);
                Need(count > 0);
                offset += count;
            }
            Need(file.ReadByte() == -1);
            return bytes;
        }
    }
    static uint Crc(byte[] bytes, int count) {
        uint crc = 0xffffffffU;
        for (int i = 0; i < count; ++i) {
            crc ^= bytes[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((crc & 1U) != 0 ? 0xedb88320U : 0U);
        }
        return ~crc;
    }
    public static uint TestCrc(byte[] bytes, int count) { return Crc(bytes, count); }
    public static bool DoctorEnabled(byte[] bytes) {
        Need(bytes != null && bytes.Length >= 52 && bytes.Length <= 4096);
        uint version = BitConverter.ToUInt32(bytes, 4);
        uint flags = BitConverter.ToUInt32(bytes, 8);
        Need(BitConverter.ToUInt32(bytes, 0) == 0x43444b4cU &&
             (version == 1 || version == 2) && (flags & ~3U) == 0);
        int crcOffset = version == 1 ? 48 : 64;
        Need(bytes.Length == crcOffset + 4 &&
             BitConverter.ToUInt32(bytes, crcOffset) == Crc(bytes, crcOffset));
        Need(BitConverter.ToInt64(bytes, 12) >= 0 &&
             BitConverter.ToInt64(bytes, 28) >= 0 &&
             BitConverter.ToUInt32(bytes, 20) == 0 &&
             BitConverter.ToUInt32(bytes, 44) == 0 &&
             (flags & 2U) == 0);
        ulong ordinal = version == 1 ? 0 : BitConverter.ToUInt64(bytes, 48);
        ulong count = version == 1 ? 0 : BitConverter.ToUInt64(bytes, 56);
        ulong gap = BitConverter.ToUInt64(bytes, 36);
        Need((ordinal == 0) == (count == 0) && count <= ulong.MaxValue - gap);
        return (flags & 1U) != 0;
    }
    public static bool AnalysisEnabled(byte[] bytes) {
        Need(bytes != null && bytes.Length > 0 && bytes.Length <= 1048576 &&
             bytes[bytes.Length - 1] == 10, "analysis byte count or LF");
        string text = new UTF8Encoding(false, true).GetString(bytes);
        int first = text.IndexOf('\n');
        int second = first < 0 ? -1 : text.IndexOf('\n', first + 1);
        Need(first >= 0 && second > first &&
             text.Substring(0, first) == "LIUKAI_ANALYSIS\t1", "analysis header");
        string[] fields = text.Substring(first + 1, second - first - 1).Split('\t');
        Need(fields.Length == 7 && fields[0] == "CONTROL", "analysis control row");
        long[] numbers = new long[6];
        for (int i = 0; i < 6; ++i)
            Need(long.TryParse(fields[i + 1], NumberStyles.None,
                CultureInfo.InvariantCulture, out numbers[i]) && numbers[i] >= 0,
                "analysis control number " + i);
        Need(numbers[0] <= 1 && numbers[1] <= 1 && numbers[2] >= 1 &&
             (numbers[0] == 0 || numbers[1] == 1), "analysis control flags");
        return numbers[0] == 1;
    }
}
'@

function Assert-InputLiveControl([string]$path, [string]$kind,
                                 [bool]$expected) {
    Require-InputEvidence ([IO.File]::Exists($path)) `
        ($kind + ' live control is missing.')
    $item = Get-Item -LiteralPath $path
    Require-InputEvidence (($item.Attributes -band
        [IO.FileAttributes]::ReparsePoint) -eq 0) `
        ($kind + ' live control is a reparse point.')
    $limit = if ($kind -ieq 'Doctor') { 4096 } else { 1048576 }
    $bytes = [LiuKaiInputLiveControlV1]::ReadBounded($path, $limit)
    $enabled = if ($kind -ieq 'Doctor') {
        [LiuKaiInputLiveControlV1]::DoctorEnabled($bytes)
    } else { [LiuKaiInputLiveControlV1]::AnalysisEnabled($bytes) }
    Require-InputEvidence ($enabled -eq $expected) `
        ($kind + ' live control changed since UI observation.')
}

function Assert-InputStateReceipt([string]$path, [string]$pinnedHash,
                                  [bool]$doctorEnabled, [bool]$analysisEnabled) {
    Require-InputEvidence ([IO.File]::Exists($path)) 'State receipt missing.'
    $actualHash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    Require-InputEvidence ($actualHash -ceq $pinnedHash) 'State receipt changed during run.'
    $strictUtf8 = New-Object Text.UTF8Encoding($false, $true)
    $state = $strictUtf8.GetString([IO.File]::ReadAllBytes($path)) | ConvertFrom-Json
    Require-InputEvidence ((Get-InputEvidenceProperty $state 'schema') -ceq
        'liukai-settings-state-receipt-v1') 'State receipt schema mismatch.'
    Require-InputEvidence ((Get-InputEvidenceProperty $state 'outcome') -ceq 'PASS') `
        'State receipt is not a successful independent observation.'
    Require-InputEvidence ((Get-InputEvidenceBoolean $state 'matches_expected') -eq $true) `
        'Independent state observation did not match its expected values.'
    $doctor = Get-InputEvidenceBoolean $state 'expected_doctor'
    $analysis = Get-InputEvidenceBoolean $state 'expected_analysis'
    Require-InputEvidence ($doctor -eq $doctorEnabled -and
        $analysis -eq $analysisEnabled) 'State receipt does not match requested flags.'
    $accountSid = Get-InputEvidenceProperty $state 'account_sid'
    $currentSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $sessionId = Get-InputEvidenceProperty $state 'session_id'
    Require-InputEvidence ($accountSid -ceq $currentSid -and
        $sessionId -eq (Get-Process -Id $PID).SessionId) `
        'State observation account or session differs from test runner.'
    $settingsPath = Get-InputEvidenceProperty $state 'settings_exe'
    $settingsHash = Get-InputEvidenceProperty $state 'settings_sha256'
    Require-InputEvidence ($settingsHash -cmatch '^[0-9a-f]{64}$' -and
        [IO.Path]::GetFileName($settingsPath) -ceq 'LiuKaiSettings.exe' -and
        [IO.File]::Exists($settingsPath)) 'State observer Settings identity missing.'
    Require-InputEvidence ((Get-FileHash -LiteralPath $settingsPath `
        -Algorithm SHA256).Hash.ToLowerInvariant() -ceq $settingsHash) `
        'Installed Settings executable changed after state observation.'
    foreach ($kind in @('doctor','analysis')) {
        $expected = if ($kind -ceq 'doctor') { $doctorEnabled } else { $analysisEnabled }
        $page = Get-InputEvidenceProperty $state ($kind + '_ui')
        Require-InputEvidence ((Get-InputEvidenceProperty $page 'outcome') -ceq 'COVERED' -and
            (Get-InputEvidenceBoolean $page 'fresh_process') -eq $true -and
            (Get-InputEvidenceBoolean $page 'closed') -eq $true -and
            (Get-InputEvidenceBoolean $page 'toggle_enabled') -eq $true -and
            (Get-InputEvidenceBoolean $page 'toggle_checked') -eq $expected) `
            ('Independent ' + $kind + ' UI state was not covered.')
        $control = Get-InputEvidenceProperty $state ($kind + '_control')
        $header = Get-InputEvidenceProperty $control 'header'
        Require-InputEvidence ((Get-InputEvidenceProperty $control 'outcome') -ceq 'COVERED' -and
            (Get-InputEvidenceBoolean $header 'enabled') -eq $expected) `
            ('Independent ' + $kind + ' persisted state was not covered.')
        if ($kind -ceq 'doctor') {
            Require-InputEvidence ((Get-InputEvidenceBoolean $header 'crc_verified') -eq $true -and
                (Get-InputEvidenceBoolean $header 'pending_clear') -eq $false -and
                (Get-InputEvidenceProperty $header 'failure') -eq 0) `
                'Doctor persisted control is not healthy.'
        } else {
            Require-InputEvidence ((Get-InputEvidenceBoolean $header 'header_only') -eq $true) `
                'Analysis persisted control header was not covered.'
        }
        Assert-InputLiveControl (Get-InputEvidenceProperty $control 'path') `
            $kind $expected
    }
    $observedUtc = Get-InputEvidenceProperty $state 'utc_finished'
    $observed = [DateTimeOffset]::MinValue
    Require-InputEvidence ($observedUtc -is [string] -and
        [DateTimeOffset]::TryParse($observedUtc, [ref]$observed) -and
        $observed.Offset -eq [TimeSpan]::Zero) `
        'State receipt observation time must be UTC.'
    return [pscustomobject]@{
        sha256 = $actualHash
        utc_observed = $observed.ToString('o')
        doctor_enabled = $doctor
        analysis_enabled = $analysis
        settings_sha256 = $settingsHash
        account_sid = $accountSid
        session_id = $sessionId
        doctor_control_path = Get-InputEvidenceProperty $state.doctor_control 'path'
        analysis_control_path = Get-InputEvidenceProperty $state.analysis_control 'path'
    }
}

function Assert-InputLiveState($verifiedState, [bool]$doctorEnabled,
                               [bool]$analysisEnabled) {
    Require-InputEvidence ($verifiedState.doctor_enabled -eq $doctorEnabled -and
        $verifiedState.analysis_enabled -eq $analysisEnabled) `
        'Pinned state does not match requested flags.'
    Require-InputEvidence ($verifiedState.account_sid -ceq
        [Security.Principal.WindowsIdentity]::GetCurrent().User.Value -and
        $verifiedState.session_id -eq (Get-Process -Id $PID).SessionId) `
        'Input state account or session changed.'
    Assert-InputLiveControl $verifiedState.doctor_control_path 'Doctor' $doctorEnabled
    Assert-InputLiveControl $verifiedState.analysis_control_path 'Analysis' $analysisEnabled
    return [pscustomobject]@{utc_observed=[DateTime]::UtcNow.ToString('o')}
}

function Get-InputFixtureIntervals($fixture) {
    $send = Get-InputEvidenceProperty $fixture 'send'
    $events = @(Get-InputEvidenceProperty $send 'events')
    $expectedSendCount = Get-InputEvidenceProperty $fixture 'expected_send_count'
    $actualSendCount = Get-InputEvidenceProperty $fixture 'actual_send_count'
    Require-InputEvidence ($events.Count -ge 2 -and
        $expectedSendCount -eq ($events.Count * 2) -and
        $actualSendCount -eq $expectedSendCount) `
        'Fixture timing event count does not match sent keys.'
    $previous = [long]0
    $intervals = @()
    foreach ($event in $events) {
        $down = Get-InputEvidenceProperty $event 'down'
        $raw = Get-InputEvidenceProperty $down 'started_monotonic_ns'
        $started = [long]0
        Require-InputEvidence ([long]::TryParse([string]$raw, [ref]$started) -and
            $started -gt 0 -and $started -gt $previous) `
            'Fixture key start times are missing or nonmonotonic.'
        if ($previous -gt 0) {
            $interval = [math]::Round(($started - $previous) / 1e6, 3)
            Require-InputEvidence ($interval -gt 0) `
                'Fixture key interval is not measurable at millisecond precision.'
            $intervals += $interval
        }
        $previous = $started
    }
    return ,$intervals
}

function Get-InputFixtureTextReadback($fixture) {
    $null = Get-InputFixtureIntervals $fixture
    $expectedText = Get-InputEvidenceProperty $fixture 'expected_text'
    $actualText = Get-InputEvidenceProperty $fixture 'actual_text'
    Require-InputEvidence ($expectedText -is [string] -and
        $actualText -is [string] -and $expectedText.Length -gt 0 -and
        $actualText -ceq $expectedText) `
        'Fixture did not observe the complete expected text.'
    $readback = Get-InputEvidenceProperty $fixture 'text_readback'
    Require-InputEvidence ((Get-InputEvidenceBoolean $readback `
        'matches_expected') -eq $true) `
        'Fixture text readback did not match the expected text.'

    $send = Get-InputEvidenceProperty $fixture 'send'
    $events = @(Get-InputEvidenceProperty $send 'events')
    $rawSendStarted = Get-InputEvidenceProperty $send 'started_monotonic_ns'
    $sendStarted = [long]0
    Require-InputEvidence ([long]::TryParse([string]$rawSendStarted,
        [ref]$sendStarted) -and $sendStarted -gt 0) `
        'Fixture corpus send start is missing or invalid.'
    $previousFinished = [long]0
    $firstDownStarted = [long]0
    $lastDownStarted = [long]0
    $lastUpFinished = [long]0
    foreach ($event in $events) {
        $down = Get-InputEvidenceProperty $event 'down'
        $up = Get-InputEvidenceProperty $event 'up'
        $downStarted = [long]0
        $downFinished = [long]0
        $upStarted = [long]0
        $upFinished = [long]0
        Require-InputEvidence (
            [long]::TryParse([string](Get-InputEvidenceProperty $down `
                'started_monotonic_ns'), [ref]$downStarted) -and
            [long]::TryParse([string](Get-InputEvidenceProperty $down `
                'finished_monotonic_ns'), [ref]$downFinished) -and
            [long]::TryParse([string](Get-InputEvidenceProperty $up `
                'started_monotonic_ns'), [ref]$upStarted) -and
            [long]::TryParse([string](Get-InputEvidenceProperty $up `
                'finished_monotonic_ns'), [ref]$upFinished) -and
            $downStarted -gt 0 -and $downFinished -ge $downStarted -and
            $upStarted -ge $downFinished -and
            $upFinished -ge $upStarted -and
            $downStarted -gt $previousFinished -and
            ($firstDownStarted -ne 0 -or $downStarted -ge $sendStarted)) `
            'Fixture corpus send timing evidence is incomplete or nonmonotonic.'
        if ($firstDownStarted -eq 0) {
            $firstDownStarted = $downStarted
        }
        $lastDownStarted = $downStarted
        $lastUpFinished = $upFinished
        $previousFinished = $upFinished
    }
    Require-InputEvidence ($firstDownStarted -ge $sendStarted) `
        'Fixture first corpus send precedes the send interval.'

    $readStarted = [long]0
    $readFinished = [long]0
    Require-InputEvidence (
        [long]::TryParse([string](Get-InputEvidenceProperty $readback `
            'started_monotonic_ns'), [ref]$readStarted) -and
        [long]::TryParse([string](Get-InputEvidenceProperty $readback `
            'finished_monotonic_ns'), [ref]$readFinished) -and
        $readStarted -gt $lastUpFinished -and
        $readFinished -ge $readStarted) `
        'Fixture text readback timestamps are missing, reversed or precede the corpus up.'
    $readbackUpperBound = [math]::Round(
        ($readFinished - $lastDownStarted) / 1e6, 3)
    $wholeSequenceDuration = [math]::Round(
        ($readFinished - $sendStarted) / 1e6, 3)
    Require-InputEvidence ($readbackUpperBound -gt 0 -and
        $wholeSequenceDuration -gt 0) `
        'Fixture full-text observation durations are not measurable.'
    return [pscustomobject]@{
        readback_latency_upper_bound_ms = $readbackUpperBound
        first_send_to_full_text_observed_duration_ms = $wholeSequenceDuration
    }
}

function Assert-InputResourceCoverage([int]$runnerSamples,
                                      [int]$fixtureSamples) {
    Require-InputEvidence ($runnerSamples -gt 0 -and $fixtureSamples -gt 0) `
        'Runner or fixture resource samples missing for case.'
}

function Get-InputLoadQualification([string]$profile,
                                    [double]$workerCpuCores,
                                    [double]$guestCpuPercent) {
    if ([double]::IsNaN($workerCpuCores) -or
        [double]::IsInfinity($workerCpuCores) -or
        [double]::IsNaN($guestCpuPercent) -or
        [double]::IsInfinity($guestCpuPercent) -or
        $workerCpuCores -lt 0 -or $guestCpuPercent -lt 0 -or
        $guestCpuPercent -gt 100) { return 'NOT_COVERED' }
    if ($profile -ceq 'idle') { return 'OBSERVED' }
    if ($profile -ceq 'busy' -and $workerCpuCores -ge 0.5) {
        return 'ACHIEVED'
    }
    return 'NOT_COVERED'
}
