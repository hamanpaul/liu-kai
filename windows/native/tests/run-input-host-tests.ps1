param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [string]$Csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe',
    [string]$HostKind = 'winforms_textbox',
    [string]$Sequence = 'basic',
    [string]$ProfileEntry = 'default_or_hotkey'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
. (Join-Path $PSScriptRoot 'input-host-process.ps1')

$utf8 = New-Object System.Text.UTF8Encoding($false)
$strictUtf8 = New-Object System.Text.UTF8Encoding($false, $true)
$work = [IO.Path]::GetFullPath($WorkDir)
$resultPath = Join-Path $work 'host-contract-result.json'
$result = [ordered]@{
    schema = 'liukai-input-host-contract-v1'
    outcome = 'FAIL'
    mode = 'host_contract_only'
    true_os_input = 'NOT_COVERED'
    error_reason = 'not_completed'
    work_dir = $work
    requested_host_kind = $HostKind
}

function Save-Result {
    [IO.File]::WriteAllText(
        $resultPath,
        ($result | ConvertTo-Json -Depth 8),
        $utf8)
}

function Require {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

function Read-Utf8Json {
    param([string]$Path)
    $bytes = [IO.File]::ReadAllBytes($Path)
    $text = $strictUtf8.GetString($bytes)
    return $text | ConvertFrom-Json
}

function Resolve-FrameworkAssembly {
    param(
        [string]$CscPath,
        [string]$Name
    )
    $frameworkDirectory = Split-Path -Parent $CscPath
    foreach ($candidate in @(
        (Join-Path (Join-Path $frameworkDirectory 'WPF') $Name),
        (Join-Path $frameworkDirectory $Name)
    )) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw "Installed framework assembly is missing: $Name"
}

try {
    if (Test-Path -LiteralPath $work) {
        throw 'Host contract work directory already exists.'
    }
    [IO.Directory]::CreateDirectory($work) | Out-Null

    $compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).Path
    $cscCompiler = (Resolve-Path -LiteralPath $Csc -ErrorAction Stop).Path
    $presentationFramework =
        Resolve-FrameworkAssembly $cscCompiler 'PresentationFramework.dll'
    $presentationCore =
        Resolve-FrameworkAssembly $cscCompiler 'PresentationCore.dll'
    $windowsBase =
        Resolve-FrameworkAssembly $cscCompiler 'WindowsBase.dll'
    $systemXaml =
        Resolve-FrameworkAssembly $cscCompiler 'System.Xaml.dll'
    $cppSource = Join-Path $PSScriptRoot 'input_host_identity.cpp'
    $csSource = Join-Path $PSScriptRoot 'input_host_fixture.cs'
    $oracleHeader = Join-Path $PSScriptRoot 'input_host_oracle.hpp'
    foreach ($source in @($cppSource, $csSource, $oracleHeader)) {
        Require (Test-Path -LiteralPath $source -PathType Leaf) "Required source is missing: $source"
    }
    Require ($Sequence -ceq 'basic') "Unsupported contract sequence: $Sequence"
    Require ($ProfileEntry -ceq 'default_or_hotkey' -or
        $ProfileEntry -ceq 'activate_profile_flags_0') "Unsupported profile entry: $ProfileEntry"
    Require ($HostKind -ceq 'winforms_textbox' -or
        $HostKind -ceq 'richedit50w' -or
        $HostKind -ceq 'wpf_textbox') "Unsupported host kind: $HostKind"
    Require ($HostKind -ceq 'winforms_textbox' -or
        $ProfileEntry -ceq 'default_or_hotkey') (
        'New hosts only support default_or_hotkey.')

    $helperDll = Join-Path $work 'input_host_identity.dll'
    $fixtureExe = Join-Path $work 'input_host_fixture.exe'
    $targetFlags = & (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
    $oldPath = $env:PATH
    try {
        $env:PATH = (Split-Path -Parent $compiler) + ';' + $oldPath
        $cpp = Invoke-InputHostProcess -FilePath $compiler -Arguments @(
            $targetFlags
            '-std=c++17'
            '-O2'
            '-shared'
            '-static'
            '-static-libgcc'
            '-static-libstdc++'
            '-Wall'
            '-Wextra'
            '-Wpedantic'
            '-Werror'
            ('"' + $cppSource + '"')
            '-lole32'
            '-loleaut32'
            '-luuid'
            '-o'
            ('"' + $helperDll + '"')
        ) -Name 'compile-native' -WorkingDirectory $work `
            -StdoutPath (Join-Path $work 'compile-native.stdout.txt') `
            -StderrPath (Join-Path $work 'compile-native.stderr.txt') `
            -TimeoutMs 120000
        $result.native_compile = $cpp
        Require (-not $cpp.timed_out -and $cpp.exit_code -eq 0) (
            'Native identity helper compilation failed with exit ' +
            $cpp.exit_code + '.')

        $cs = Invoke-InputHostProcess -FilePath $cscCompiler -Arguments @(
            '/nologo'
            '/utf8output'
            '/target:winexe'
            '/platform:x64'
            '/optimize+'
            '/warnaserror+'
            '/r:System.Windows.Forms.dll'
            '/r:System.Drawing.dll'
            '/r:System.Web.Extensions.dll'
            ('/r:"' + $presentationFramework + '"')
            ('/r:"' + $presentationCore + '"')
            ('/r:"' + $windowsBase + '"')
            ('/r:"' + $systemXaml + '"')
            ('/out:"' + $fixtureExe + '"')
            ('"' + $csSource + '"')
        ) -Name 'compile-managed' -WorkingDirectory $work `
            -StdoutPath (Join-Path $work 'compile-managed.stdout.txt') `
            -StderrPath (Join-Path $work 'compile-managed.stderr.txt') `
            -TimeoutMs 120000
        $result.managed_compile = $cs
        Require (-not $cs.timed_out -and $cs.exit_code -eq 0) (
            'Managed fixture compilation failed.')
    }
    finally {
        $env:PATH = $oldPath
    }

    $contractJson = Join-Path $work 'fixture-contract.json'
    $contract = Invoke-InputHostProcess -FilePath $fixtureExe -Arguments @(
        '--contract-only'
        ('--result-path "' + $contractJson + '"')
        ('--host-kind ' + $HostKind)
    ) -Name 'fixture-contract' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'fixture-contract.stdout.txt') `
        -StderrPath (Join-Path $work 'fixture-contract.stderr.txt') `
        -TimeoutMs 15000
    Require (-not $contract.timed_out) 'Fixture contract suite timed out.'
    Require (Test-Path -LiteralPath $contractJson -PathType Leaf) 'Fixture contract JSON is missing.'
    $contractDocument = Read-Utf8Json $contractJson
    Require ($contractDocument.schema -ceq 'liukai-input-host-run-v1') 'Fixture contract schema mismatch.'
    Require ($contractDocument.mode -ceq 'contract_only') 'Fixture contract mode mismatch.'
    Require ($contractDocument.true_os_input -ceq 'NOT_COVERED') 'Host contract falsely claimed true OS input.'
    Require ($contractDocument.requested_host_kind -ceq $HostKind) (
        'Fixture contract host kind mismatch.')
    Require ($contractDocument.actual_host_kind -ceq '') (
        'Contract-only mode claimed an actual host.')
    $tests = @($contractDocument.tests)
    $expectedCases = @(
        'accept_complete_identity'
        'reject_missing_dll'
        'reject_missing_profile'
        'reject_missing_focus'
        'reject_missing_send_data'
        'reject_timeout'
        'reject_activate_profile_s_false'
        'reject_unobserved_focus_away'
        'normal_profile_selection_wrong_foreground_guard'
        'normal_profile_selection_no_focus_guard'
        'normal_profile_selection_non_real_guard'
        'normal_profile_selection_non_sandbox_guard'
        'normal_profile_selection_held_modifier_guard'
        'normal_profile_selection_already_selected_guard'
        'normal_profile_selection_wrong_profile_guard'
        'normal_profile_selection_partial_send_guard'
        'normal_profile_selection_exhaustion_guard'
        'normal_profile_selection_scripted_target_guard'
        'host_kind_default_is_ordinary'
        'host_kind_accepts_supported_values'
        'host_kind_rejects_unknown'
        'wpf_focused_view_mode_and_abi'
        'synthetic_guest_account_passes_guards'
        'malformed_and_non_test_guest_accounts_rejected'
        'non_guest_ordinary_rejected_before_host_creation'
        'non_guest_richedit_rejected_before_host_creation'
        'non_guest_wpf_rejected_before_host_creation'
        'ordinary_textbox_ime_inherit'
        'richedit_name_without_native_proof_rejected'
        'richedit_wrong_class_or_missing_ctf_readback_rejected'
        'wpf_name_without_window_textbox_proof_rejected'
        'wpf_native_focus_without_actual_editor_focus_rejected'
        'wpf_startup_allows_pending_focus'
        'wpf_startup_rejects_invalid_structure'
        'requested_actual_host_mismatch_rejected'
        'post_result_teardown_once_after_result_close'
        'post_result_teardown_absent_manager'
        'post_result_teardown_failure_separate'
        'post_result_teardown_skips_test_mode'
        'wpf_framework_owns_tsf_teardown'
        'post_result_failure_preserves_primary'
        'foreground_observation_s_ok_clsid'
        'foreground_observation_s_false_none'
        'foreground_observation_failure_recorded'
        'foreground_observation_once'
        'foreground_observation_failure_does_not_gate_readiness'
    )
    Require ($tests.Count -eq $expectedCases.Count) 'Fixture contract case count mismatch.'
    foreach ($case in $expectedCases) {
        $rows = @($tests | Where-Object { $_.name -ceq $case })
        Require ($rows.Count -eq 1) "Fixture contract case is absent or duplicated: $case"
        Require ($rows[0].passed -eq $true) "Fixture contract case failed: $case"
    }
    Require ($contract.exit_code -eq 0) 'Fixture contract process did not pass.'
    Require ($contractDocument.outcome -ceq 'PASS') (
        'Fixture contract suite did not pass.')
    Require (-not (Test-Path -LiteralPath (
        Join-Path $work 'teardown-result.json'))) (
        'Contract-only mode attempted TSF teardown.')

    $hostRejectJson = Join-Path $work 'fixture-host-rejection.json'
    $hostReject = Invoke-InputHostProcess -FilePath $fixtureExe -Arguments @(
        '--mode real'
        ('--result-path "' + $hostRejectJson + '"')
        ('--host-kind ' + $HostKind)
        ('--expected-dll-sha256 ' + ('a' * 64))
        '--expected-send-count 18'
        ('--sequence ' + $Sequence)
        ('--profile-entry ' + $ProfileEntry)
        '--focus-scenario steady'
        '--timeout-ms 2500'
    ) -Name 'fixture-host-rejection' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'fixture-host-rejection.stdout.txt') `
        -StderrPath (Join-Path $work 'fixture-host-rejection.stderr.txt') `
        -TimeoutMs 15000
    $result.host_rejection_process = $hostReject
    Require ($hostReject.exit_code -ne 0) 'Host execution was not rejected.'
    Require (Test-Path -LiteralPath $hostRejectJson -PathType Leaf) 'Host rejection JSON is missing.'
    $hostDocument = Read-Utf8Json $hostRejectJson
    Require ($hostDocument.schema -ceq 'liukai-input-host-run-v1') 'Host rejection schema mismatch.'
    Require ($hostDocument.outcome -cne 'PASS') 'Host rejection incorrectly reported PASS.'
    Require ($hostDocument.error_reason -ceq 'guest_environment_required') 'Host rejection reason mismatch.'
    Require ($hostDocument.true_os_input -ceq 'NOT_COVERED') 'Host rejection claimed true OS input.'
    Require ($hostDocument.requested_host_kind -ceq $HostKind) (
        'Host rejection requested kind mismatch.')
    Require ($hostDocument.actual_host_kind -ceq '') (
        'Non-guest rejection falsely created a host.')

    $sandboxRunner = Join-Path $PSScriptRoot 'run-input-sandbox-tests.ps1'
    Require (Test-Path -LiteralPath $sandboxRunner -PathType Leaf) (
        "Required sandbox runner is missing: $sandboxRunner")
    $sandboxProbeOutput = Join-Path $work 'sandbox-host-probe'
    $probeFixtureRoot = Join-Path $work 'sandbox-host-probe-fixture'
    $probeSourceRoot = Join-Path $probeFixtureRoot 'source'
    $probePacketRoot = Join-Path $probeFixtureRoot 'packet'
    $probeTestsRoot = Join-Path $probeSourceRoot 'windows\native\tests'
    [IO.Directory]::CreateDirectory($probeTestsRoot) | Out-Null
    [IO.Directory]::CreateDirectory($probePacketRoot) | Out-Null
    foreach ($fixtureSource in @($cppSource, $csSource, $oracleHeader)) {
        Copy-Item -LiteralPath $fixtureSource `
            -Destination (Join-Path $probeTestsRoot (
                Split-Path -Leaf $fixtureSource))
    }
    $sandboxProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $sandboxRunner + '"')
        ('-SourceRoot "' + $probeSourceRoot + '"')
        ('-PacketRoot "' + $probePacketRoot + '"')
        ('-OutputRoot "' + $sandboxProbeOutput + '"')
        ('-ExpectedDllSha256 ' + ('a' * 64))
        ('-HostKind ' + $HostKind)
        '-Sequence basic'
        '-ProfileEntry default_or_hotkey'
        '-FocusScenario steady'
        '-TimeoutMs 2500'
    ) -Name 'sandbox-host-guard' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'sandbox-host-guard.stdout.txt') `
        -StderrPath (Join-Path $work 'sandbox-host-guard.stderr.txt') `
        -TimeoutMs 15000
    Require ($sandboxProbe.exit_code -ne 0) 'Sandbox runner accepted a host invocation.'
    $sandboxGuardRuns = @(
        Get-ChildItem -LiteralPath $sandboxProbeOutput -Directory -ErrorAction SilentlyContinue)
    Require ($sandboxGuardRuns.Count -eq 1) 'Sandbox host guard did not create one run directory.'
    $sandboxGuardJson = Join-Path $sandboxGuardRuns[0].FullName 'runner-result.json'
    Require (Test-Path -LiteralPath $sandboxGuardJson -PathType Leaf) 'Sandbox host guard JSON is missing.'
    $sandboxGuard = Read-Utf8Json $sandboxGuardJson
    Require ($sandboxGuard.schema -ceq 'liukai-input-sandbox-run-v1') 'Sandbox host guard schema mismatch.'
    Require ($sandboxGuard.outcome -cne 'PASS') 'Sandbox host guard incorrectly reported PASS.'
    Require ($sandboxGuard.error_reason -ceq 'guest_environment_required') 'Sandbox host guard reason mismatch.'
    Require ($sandboxGuard.true_os_input -ceq 'NOT_COVERED') 'Sandbox host guard claimed true OS input.'
    Require ($sandboxGuard.requested_host_kind -ceq $HostKind) (
        'Sandbox host guard did not retain the requested host kind.')
    $sandboxSource = [IO.File]::ReadAllText($sandboxRunner)
    Require (-not $sandboxSource.Contains(
        '$script:result.true_os_input = $fixture.true_os_input')) (
        'Runner copies fixture COVERED before independent gates finish.')

    $prebuiltValid = Join-Path $work 'prebuilt-contract'
    [IO.Directory]::CreateDirectory($prebuiltValid) | Out-Null
    Copy-Item -LiteralPath $fixtureExe `
        -Destination (Join-Path $prebuiltValid 'input_host_fixture.exe')
    Copy-Item -LiteralPath $helperDll `
        -Destination (Join-Path $prebuiltValid 'input_host_identity.dll')
    $prebuiltManifest = [ordered]@{
        schema = 'liukai-input-host-contract-v1'
        outcome = 'PASS'
        mode = 'host_contract_only'
        true_os_input = 'NOT_COVERED'
        error_reason = $null
        requested_host_kind = $HostKind
        native_compile = $cpp
        managed_compile = $cs
        host_rejection_process = $hostReject
        fixture_sha256 = (Get-FileHash -LiteralPath $fixtureExe -Algorithm SHA256).Hash.ToLowerInvariant()
        helper_sha256 = (Get-FileHash -LiteralPath $helperDll -Algorithm SHA256).Hash.ToLowerInvariant()
        cpp_source_sha256 = (Get-FileHash -LiteralPath $cppSource -Algorithm SHA256).Hash.ToLowerInvariant()
        cs_source_sha256 = (Get-FileHash -LiteralPath $csSource -Algorithm SHA256).Hash.ToLowerInvariant()
        oracle_header_sha256 = (Get-FileHash -LiteralPath $oracleHeader -Algorithm SHA256).Hash.ToLowerInvariant()
        contract_count = $tests.Count
    }
    [IO.File]::WriteAllText(
        (Join-Path $prebuiltValid 'host-contract-result.json'),
        ($prebuiltManifest | ConvertTo-Json -Depth 8),
        $utf8)

    $prebuiltValidOutput = Join-Path $work 'prebuilt-valid-host-probe'
    $prebuiltValidProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $sandboxRunner + '"')
        ('-SourceRoot "' + $probeSourceRoot + '"')
        ('-PacketRoot "' + $probePacketRoot + '"')
        ('-OutputRoot "' + $prebuiltValidOutput + '"')
        ('-PrebuiltDirectory "' + $prebuiltValid + '"')
        ('-ExpectedDllSha256 ' + ('a' * 64))
        ('-HostKind ' + $HostKind)
        '-Sequence basic'
        '-ProfileEntry default_or_hotkey'
        '-FocusScenario steady'
        '-TimeoutMs 2500'
    ) -Name 'prebuilt-valid-host-guard' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'prebuilt-valid-host-guard.stdout.txt') `
        -StderrPath (Join-Path $work 'prebuilt-valid-host-guard.stderr.txt') `
        -TimeoutMs 15000
    Require ($prebuiltValidProbe.exit_code -ne 0) (
        'Sandbox runner accepted a host invocation with valid prebuilt files.')
    $prebuiltValidRuns = @(
        Get-ChildItem -LiteralPath $prebuiltValidOutput -Directory -ErrorAction SilentlyContinue)
    Require ($prebuiltValidRuns.Count -eq 1) (
        'Valid prebuilt host guard did not create one run directory.')
    $prebuiltValidResult = Read-Utf8Json (
        Join-Path $prebuiltValidRuns[0].FullName 'runner-result.json')
    Require ($prebuiltValidResult.error_reason -ceq 'guest_environment_required') (
        'Valid prebuilt host guard did not reach the guest boundary.')
    Require ($prebuiltValidResult.prebuilt.validated -eq $true -and
        $prebuiltValidResult.prebuilt.copied_to_run -eq $false) (
        'Valid prebuilt host receipt mismatch.')
    Require ($prebuiltValidResult.requested_host_kind -ceq $HostKind) (
        'Valid prebuilt host guard dropped the requested host kind.')

    $prebuiltPackaged = Join-Path $work 'prebuilt-packaged-contract'
    [IO.Directory]::CreateDirectory($prebuiltPackaged) | Out-Null
    Copy-Item -LiteralPath $fixtureExe `
        -Destination (Join-Path $prebuiltPackaged 'input_host_fixture.exe')
    Copy-Item -LiteralPath $helperDll `
        -Destination (Join-Path $prebuiltPackaged 'input_host_identity.dll')
    $packagedManifest = [ordered]@{
        files = [ordered]@{
            'input_host_fixture.exe' = $prebuiltManifest.fixture_sha256
            'input_host_identity.dll' = $prebuiltManifest.helper_sha256
        }
        build_receipt = $prebuiltManifest
    }
    [IO.File]::WriteAllText(
        (Join-Path $prebuiltPackaged 'manifest.json'),
        ($packagedManifest | ConvertTo-Json -Depth 9),
        $utf8)
    $prebuiltPackagedOutput = Join-Path $work 'prebuilt-packaged-host-probe'
    $prebuiltPackagedProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $sandboxRunner + '"')
        ('-SourceRoot "' + $probeSourceRoot + '"')
        ('-PacketRoot "' + $probePacketRoot + '"')
        ('-OutputRoot "' + $prebuiltPackagedOutput + '"')
        ('-PrebuiltDirectory "' + $prebuiltPackaged + '"')
        ('-ExpectedDllSha256 ' + ('a' * 64))
        ('-HostKind ' + $HostKind)
        '-Sequence basic'
        '-ProfileEntry default_or_hotkey'
        '-FocusScenario steady'
        '-TimeoutMs 2500'
    ) -Name 'prebuilt-packaged-host-guard' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'prebuilt-packaged-host-guard.stdout.txt') `
        -StderrPath (Join-Path $work 'prebuilt-packaged-host-guard.stderr.txt') `
        -TimeoutMs 15000
    Require ($prebuiltPackagedProbe.exit_code -ne 0) (
        'Sandbox runner accepted a host invocation with packaged prebuilt files.')
    $prebuiltPackagedRuns = @(
        Get-ChildItem -LiteralPath $prebuiltPackagedOutput -Directory -ErrorAction SilentlyContinue)
    Require ($prebuiltPackagedRuns.Count -eq 1) (
        'Packaged prebuilt host guard did not create one run directory.')
    $prebuiltPackagedResult = Read-Utf8Json (
        Join-Path $prebuiltPackagedRuns[0].FullName 'runner-result.json')
    Require ($prebuiltPackagedResult.error_reason -ceq 'guest_environment_required' -and
        $prebuiltPackagedResult.prebuilt.receipt_format -ceq 'manifest_build_receipt') (
        'Packaged prebuilt manifest was not accepted through its embedded receipt.')
    Require ($prebuiltPackagedResult.requested_host_kind -ceq $HostKind) (
        'Packaged prebuilt host guard dropped the requested host kind.')

    $prebuiltBadBinary = Join-Path $work 'prebuilt-bad-binary'
    Copy-Item -LiteralPath $prebuiltValid -Destination $prebuiltBadBinary -Recurse
    $tampered = New-Object IO.FileStream(
        (Join-Path $prebuiltBadBinary 'input_host_fixture.exe'),
        [IO.FileMode]::Append,
        [IO.FileAccess]::Write,
        [IO.FileShare]::None
    )
    try { $tampered.WriteByte(0) }
    finally { $tampered.Dispose() }
    $prebuiltBadBinaryOutput = Join-Path $work 'prebuilt-bad-binary-host-probe'
    $badBinaryProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $sandboxRunner + '"')
        ('-SourceRoot "' + $probeSourceRoot + '"')
        ('-PacketRoot "' + $probePacketRoot + '"')
        ('-OutputRoot "' + $prebuiltBadBinaryOutput + '"')
        ('-PrebuiltDirectory "' + $prebuiltBadBinary + '"')
        ('-ExpectedDllSha256 ' + ('a' * 64))
        ('-HostKind ' + $HostKind)
        '-Sequence basic'
        '-ProfileEntry default_or_hotkey'
        '-FocusScenario steady'
        '-TimeoutMs 2500'
    ) -Name 'prebuilt-bad-binary-guard' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'prebuilt-bad-binary-guard.stdout.txt') `
        -StderrPath (Join-Path $work 'prebuilt-bad-binary-guard.stderr.txt') `
        -TimeoutMs 15000
    Require ($badBinaryProbe.exit_code -ne 0) (
        'Sandbox runner accepted a tampered prebuilt binary.')
    $badBinaryRuns = @(
        Get-ChildItem -LiteralPath $prebuiltBadBinaryOutput -Directory -ErrorAction SilentlyContinue)
    Require ($badBinaryRuns.Count -eq 1) (
        'Bad prebuilt binary did not create one run directory.')
    $badBinaryResult = Read-Utf8Json (
        Join-Path $badBinaryRuns[0].FullName 'runner-result.json')
    Require ($badBinaryResult.error_reason -ceq (
        'prebuilt_fixture_sha256_mismatch')) (
        'Tampered prebuilt fixture SHA was not rejected strictly.')
    Require ($badBinaryResult.requested_host_kind -ceq $HostKind) (
        'Tampered prebuilt guard dropped the requested host kind.')

    $prebuiltMissingSource = Join-Path $work 'prebuilt-missing-source'
    Copy-Item -LiteralPath $prebuiltValid `
        -Destination $prebuiltMissingSource -Recurse
    $missingManifestPath = Join-Path $prebuiltMissingSource 'host-contract-result.json'
    $missingManifest = Read-Utf8Json $missingManifestPath
    $missingManifest.cs_source_sha256 = $null
    [IO.File]::WriteAllText(
        $missingManifestPath,
        ($missingManifest | ConvertTo-Json -Depth 8),
        $utf8)
    $prebuiltMissingOutput = Join-Path $work 'prebuilt-missing-source-host-probe'
    $missingSourceProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $sandboxRunner + '"')
        ('-SourceRoot "' + $probeSourceRoot + '"')
        ('-PacketRoot "' + $probePacketRoot + '"')
        ('-OutputRoot "' + $prebuiltMissingOutput + '"')
        ('-PrebuiltDirectory "' + $prebuiltMissingSource + '"')
        ('-ExpectedDllSha256 ' + ('a' * 64))
        ('-HostKind ' + $HostKind)
        '-Sequence basic'
        '-ProfileEntry default_or_hotkey'
        '-FocusScenario steady'
        '-TimeoutMs 2500'
    ) -Name 'prebuilt-missing-source-guard' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'prebuilt-missing-source-guard.stdout.txt') `
        -StderrPath (Join-Path $work 'prebuilt-missing-source-guard.stderr.txt') `
        -TimeoutMs 15000
    Require ($missingSourceProbe.exit_code -ne 0) (
        'Sandbox runner accepted a prebuilt receipt without source identity.')
    $missingSourceRuns = @(
        Get-ChildItem -LiteralPath $prebuiltMissingOutput -Directory -ErrorAction SilentlyContinue)
    Require ($missingSourceRuns.Count -eq 1) (
        'Missing prebuilt source hash did not create one run directory.')
    $missingSourceResult = Read-Utf8Json (
        Join-Path $missingSourceRuns[0].FullName 'runner-result.json')
    Require ($missingSourceResult.error_reason -ceq (
        'prebuilt_manifest_missing_required_fields')) (
        'Missing prebuilt source SHA was not rejected strictly.')
    Require ($missingSourceResult.requested_host_kind -ceq $HostKind) (
        'Missing-source prebuilt guard dropped the requested host kind.')

    $processTest = Join-Path $PSScriptRoot 'run-input-host-process-tests.ps1'
    Require (Test-Path -LiteralPath $processTest -PathType Leaf) (
        "Required process contract test is missing: $processTest")
    $processResult = Join-Path $work 'process-contract'
    $processProbe = Invoke-InputHostProcess -FilePath 'powershell.exe' -Arguments @(
        '-NoProfile'
        '-NonInteractive'
        '-ExecutionPolicy Bypass'
        ('-File "' + $processTest + '"')
        ('-WorkDir "' + $processResult + '"')
    ) -Name 'process-contract' -WorkingDirectory $work `
        -StdoutPath (Join-Path $work 'process-contract.stdout.txt') `
        -StderrPath (Join-Path $work 'process-contract.stderr.txt') `
        -TimeoutMs 30000
    Require ($processProbe.exit_code -eq 0) 'Process wrapper contract failed.'
    $processJson = Read-Utf8Json (Join-Path $processResult 'result.json')
    Require ($processJson.outcome -ceq 'PASS') (
        'Process wrapper contract did not pass.')
    Require ($processJson.powershell_major -eq 5) (
        'Process wrapper contract was not run by Windows PowerShell 5.')
    Require ($processJson.nonzero_exit -eq 37) (
        'Process wrapper did not preserve exit 37.')
    Require ($processJson.stderr_bytes -ge 3000000) (
        'Process wrapper did not drain the large stderr stream.')
    Require ($processJson.timeout_observed -eq $true -and
        $processJson.timed_process_killed -eq $true) (
        'Process wrapper timeout contract failed.')

    $result.outcome = 'PASS'
    $result.error_reason = $null
    $result.compiler = $compiler
    $result.csc = $cscCompiler
    $result.managed_framework_references = @(
        $presentationFramework,
        $presentationCore,
        $windowsBase,
        $systemXaml
    )
    $result.fixture_sha256 = (Get-FileHash -LiteralPath $fixtureExe -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.helper_sha256 = (Get-FileHash -LiteralPath $helperDll -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.cpp_source_sha256 = (Get-FileHash -LiteralPath $cppSource -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.cs_source_sha256 = (Get-FileHash -LiteralPath $csSource -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.oracle_header_sha256 = (Get-FileHash -LiteralPath $oracleHeader -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.sandbox_runner_sha256 = (Get-FileHash -LiteralPath $sandboxRunner -Algorithm SHA256).Hash.ToLowerInvariant()
    $result.sequence = $Sequence
    $result.profile_entry = $ProfileEntry
    $result.host_kind = $HostKind
    $result.contract_result = $contractJson
    $result.host_rejection_result = $hostRejectJson
    $result.sandbox_host_guard_process = $sandboxProbe
    $result.sandbox_host_guard_result = $sandboxGuardJson
    $result.prebuilt_valid_host_result = (
        Join-Path $prebuiltValidRuns[0].FullName 'runner-result.json')
    $result.prebuilt_packaged_host_result = (
        Join-Path $prebuiltPackagedRuns[0].FullName 'runner-result.json')
    $result.prebuilt_bad_binary_result = (
        Join-Path $badBinaryRuns[0].FullName 'runner-result.json')
    $result.prebuilt_missing_source_result = (
        Join-Path $missingSourceRuns[0].FullName 'runner-result.json')
    $result.process_contract = $processProbe
    $result.process_contract_result = (Join-Path $processResult 'result.json')
    $result.contract_count = $tests.Count
    Save-Result
    Write-Output (Get-Content -LiteralPath $resultPath -Raw -Encoding UTF8)
    exit 0
}
catch {
    $result.error_reason = $_.Exception.Message
    $result.error_type = $_.Exception.GetType().FullName
    Save-Result
    Write-Error $_
    exit 1
}
