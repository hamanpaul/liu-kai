param(
    [Parameter(Mandatory = $true)][string]$SourceRoot,
    [Parameter(Mandatory = $true)][string]$PacketRoot,
    [Parameter(Mandatory = $true)][string]$OutputRoot,
    [Parameter(Mandatory = $true)][string]$ExpectedDllSha256,
    [string]$ToolchainBin = 'C:\MsysCI\bin',
    [string]$Csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe',
    [string]$PrebuiltDirectory = '',
    [string]$HostKind = 'winforms_textbox',
    [string]$Sequence = 'basic',
    [string]$ProfileEntry = 'default_or_hotkey',
    [string]$FocusScenario = 'steady',
    [switch]$WpfFocusedViewReady,
    [switch]$PrepareMicrosoftBopomofo,
    [int]$KeyIntervalMs = 25,
    [int]$TimeoutMs = 15000
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
. (Join-Path $PSScriptRoot 'input-host-process.ps1')

$utf8 = New-Object System.Text.UTF8Encoding($false)
$strictUtf8 = New-Object System.Text.UTF8Encoding($false, $true)
$runId = [Guid]::NewGuid().ToString('N')
$output = [IO.Path]::GetFullPath($OutputRoot)
$runDir = Join-Path $output ('input-host-' + $runId)
$resultPath = Join-Path $runDir 'runner-result.json'
[IO.Directory]::CreateDirectory($runDir) | Out-Null
$wpfReadinessMode = if ($WpfFocusedViewReady) { 'focused_view_ready' } else { 'immediate' }

$script:result = [ordered]@{
    schema = 'liukai-input-sandbox-run-v1'
    run_id = $runId
    outcome = 'FAIL'
    true_os_input = 'NOT_COVERED'
    error_reason = 'not_completed'
    utc_started = [DateTime]::UtcNow.ToString('o')
    source_root = [IO.Path]::GetFullPath($SourceRoot)
    packet_root = [IO.Path]::GetFullPath($PacketRoot)
    output_root = $output
    run_dir = $runDir
    os_version = [Environment]::OSVersion.VersionString
    expected_dll_sha256 = $ExpectedDllSha256
    sequence = $Sequence
    profile_entry = $ProfileEntry
    focus_scenario = $FocusScenario
    wpf_readiness_mode = $wpfReadinessMode
    key_interval_ms = $KeyIntervalMs
    timeout_ms = $TimeoutMs
    requested_host_kind = $HostKind
    prebuilt_mode = -not [string]::IsNullOrWhiteSpace($PrebuiltDirectory)
}

function Write-RunnerResult {
    $script:result.utc_finished = [DateTime]::UtcNow.ToString('o')
    $json = $script:result | ConvertTo-Json -Depth 10
    [IO.File]::WriteAllText($resultPath, $json, $utf8)
    return $json
}

function Complete-Run {
    param([int]$ExitCode)
    $json = Write-RunnerResult
    Write-Output $json
    exit $ExitCode
}

function Require-Runner {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

function Read-StrictUtf8Json {
    param([string]$Path)
    return ($strictUtf8.GetString([IO.File]::ReadAllBytes($Path))) |
        ConvertFrom-Json
}

function Test-LowerSha256 {
    param([string]$Value)
    return $null -ne $Value -and $Value.Length -eq 64 -and
        $Value -cmatch '^[0-9a-f]+$'
}

function Get-InputHostSha256 {
    param([Parameter(Mandatory = $true)][string]$Path)
    $stream = [IO.File]::Open(
        $Path,
        [IO.FileMode]::Open,
        [IO.FileAccess]::Read,
        [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
    try {
        $hash = [Security.Cryptography.SHA256]::Create()
        try {
            return ([BitConverter]::ToString(
                $hash.ComputeHash($stream))).Replace('-', '').ToLowerInvariant()
        }
        finally {
            $hash.Dispose()
        }
    }
    finally {
        $stream.Dispose()
    }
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

function Test-PathUnder {
    param([string]$Path, [string]$Root)
    $prefix = ([IO.Path]::GetFullPath($Root)).TrimEnd('\') + '\'
    return ([IO.Path]::GetFullPath($Path)).StartsWith(
        $prefix, [StringComparison]::OrdinalIgnoreCase)
}

function Read-RequiredPrebuiltString {
    param(
        [object]$Document,
        [string]$Name
    )
    $property = $Document.PSObject.Properties[$Name]
    if ($null -eq $property -or
        [string]::IsNullOrWhiteSpace([string]$property.Value)) {
        throw 'prebuilt_manifest_missing_required_fields'
    }
    return [string]$property.Value
}

function Get-InputHostPrebuilt {
    param(
        [string]$Directory,
        [string]$SourceRoot
    )
    $prebuilt = (Resolve-Path -LiteralPath $Directory -ErrorAction Stop).Path
    $hostContractPath = Join-Path $prebuilt 'host-contract-result.json'
    $fixturePath = Join-Path $prebuilt 'input_host_fixture.exe'
    $helperPath = Join-Path $prebuilt 'input_host_identity.dll'
    foreach ($path in @($fixturePath, $helperPath)) {
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw 'prebuilt_artifact_missing'
        }
    }

    $receiptFormat = 'host_contract_result'
    $packagedManifest = $null
    if (Test-Path -LiteralPath $hostContractPath -PathType Leaf) {
        $manifest = Read-StrictUtf8Json $hostContractPath
    }
    else {
        $hostContractPath = Join-Path $prebuilt 'manifest.json'
        if (-not (Test-Path -LiteralPath $hostContractPath -PathType Leaf)) {
            throw 'prebuilt_artifact_missing'
        }
        $packagedManifest = Read-StrictUtf8Json $hostContractPath
        $receiptProperty =
            $packagedManifest.PSObject.Properties['build_receipt']
        $filesProperty = $packagedManifest.PSObject.Properties['files']
        if ($null -eq $receiptProperty -or
            $null -eq $filesProperty -or
            $null -eq $receiptProperty.Value -or
            $null -eq $filesProperty.Value) {
            throw 'prebuilt_manifest_missing_required_fields'
        }
        $manifest = $receiptProperty.Value
        $receiptFormat = 'manifest_build_receipt'
    }
    $required = [ordered]@{
        schema = Read-RequiredPrebuiltString $manifest 'schema'
        outcome = Read-RequiredPrebuiltString $manifest 'outcome'
        mode = Read-RequiredPrebuiltString $manifest 'mode'
        true_os_input = Read-RequiredPrebuiltString $manifest 'true_os_input'
        fixture_sha256 = Read-RequiredPrebuiltString $manifest 'fixture_sha256'
        helper_sha256 = Read-RequiredPrebuiltString $manifest 'helper_sha256'
        cpp_source_sha256 = Read-RequiredPrebuiltString $manifest 'cpp_source_sha256'
        cs_source_sha256 = Read-RequiredPrebuiltString $manifest 'cs_source_sha256'
        oracle_header_sha256 = Read-RequiredPrebuiltString $manifest 'oracle_header_sha256'
    }
    if ($required.schema -cne 'liukai-input-host-contract-v1' -or
        $required.mode -cne 'host_contract_only') {
        throw 'prebuilt_host_contract_schema_mismatch'
    }
    if ($required.outcome -cne 'PASS' -or
        $required.true_os_input -cne 'NOT_COVERED') {
        throw 'prebuilt_host_contract_not_pure_pass'
    }
    foreach ($requiredHash in @(
        $required.fixture_sha256,
        $required.helper_sha256,
        $required.cpp_source_sha256,
        $required.cs_source_sha256,
        $required.oracle_header_sha256
    )) {
        if (-not (Test-LowerSha256 $requiredHash)) {
            throw 'prebuilt_manifest_missing_required_fields'
        }
    }

    $cppSource = Join-Path $SourceRoot 'windows\native\tests\input_host_identity.cpp'
    $csSource = Join-Path $SourceRoot 'windows\native\tests\input_host_fixture.cs'
    $oracleHeader = Join-Path $SourceRoot 'windows\native\tests\input_host_oracle.hpp'
    foreach ($sourceFile in @($cppSource, $csSource, $oracleHeader)) {
        if (-not (Test-Path -LiteralPath $sourceFile -PathType Leaf)) {
            throw 'prebuilt_current_source_missing'
        }
    }
    $currentCppSha = Get-InputHostSha256 -Path $cppSource
    $currentCsSha = Get-InputHostSha256 -Path $csSource
    $currentOracleSha = Get-InputHostSha256 -Path $oracleHeader
    if ($required.cpp_source_sha256 -cne $currentCppSha) {
        throw 'prebuilt_cpp_source_sha256_mismatch'
    }
    if ($required.cs_source_sha256 -cne $currentCsSha) {
        throw 'prebuilt_cs_source_sha256_mismatch'
    }
    if ($required.oracle_header_sha256 -cne $currentOracleSha) {
        throw 'prebuilt_oracle_source_sha256_mismatch'
    }

    $actualFixtureSha = Get-InputHostSha256 -Path $fixturePath
    $actualHelperSha = Get-InputHostSha256 -Path $helperPath
    if ($receiptFormat -ceq 'manifest_build_receipt') {
        $packagedFixtureSha = Read-RequiredPrebuiltString `
            $packagedManifest.files 'input_host_fixture.exe'
        $packagedHelperSha = Read-RequiredPrebuiltString `
            $packagedManifest.files 'input_host_identity.dll'
        if ($packagedFixtureSha -cne $required.fixture_sha256 -or
            $packagedHelperSha -cne $required.helper_sha256) {
            throw 'prebuilt_packaged_file_sha256_mismatch'
        }
    }
    if ($required.fixture_sha256 -cne $actualFixtureSha) {
        throw 'prebuilt_fixture_sha256_mismatch'
    }
    if ($required.helper_sha256 -cne $actualHelperSha) {
        throw 'prebuilt_helper_sha256_mismatch'
    }

    return [ordered]@{
        validated = $true
        copied_to_run = $false
        directory = $prebuilt
        receipt_format = $receiptFormat
        host_contract_path = $hostContractPath
        host_contract_sha256 = Get-InputHostSha256 -Path $hostContractPath
        fixture_path = $fixturePath
        helper_path = $helperPath
        fixture_sha256 = $required.fixture_sha256
        helper_sha256 = $required.helper_sha256
        cpp_source_sha256 = $required.cpp_source_sha256
        cs_source_sha256 = $required.cs_source_sha256
        oracle_header_sha256 = $required.oracle_header_sha256
    }
}

function Invoke-TimedFixture {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$WorkingDirectory,
        [int]$ProcessTimeoutMs
    )
    $process = Invoke-InputHostProcess -FilePath $FilePath `
        -Arguments $Arguments -Name 'fixture' `
        -WorkingDirectory $WorkingDirectory `
        -StdoutPath (Join-Path $runDir 'fixture.stdout.txt') `
        -StderrPath (Join-Path $runDir 'fixture.stderr.txt') `
        -TimeoutMs $ProcessTimeoutMs
    $script:result.fixture_process_pid = $process.pid
    $script:result.fixture_process_timeout_ms = $ProcessTimeoutMs
    if ($process.timed_out) {
        $script:result.fixture_process_timed_out = $true
        $script:result.true_os_input = 'UNKNOWN_PROCESS_TIMEOUT'
        throw "Fixture process timed out after $ProcessTimeoutMs ms."
    }
    if ($process.drain_timed_out -or $process.process_kill_wait_timed_out -or
        -not [string]::IsNullOrEmpty($process.error_reason)) {
        throw "Fixture process cleanup failed: $($process.error_reason)"
    }
    $script:result.fixture_process_timed_out = $false
    return $process
}

try {
    $source = (Resolve-Path -LiteralPath $SourceRoot -ErrorAction Stop).Path
    $packet = (Resolve-Path -LiteralPath $PacketRoot -ErrorAction Stop).Path
    Require-Runner (-not (Test-PathUnder $runDir $source)) (
        'Output must not be inside the read-only source root.')
    Require-Runner (-not (Test-PathUnder $runDir $packet)) (
        'Output must not be inside the read-only packet root.')
    if (-not [string]::IsNullOrWhiteSpace($PrebuiltDirectory)) {
        $script:result.prebuilt = Get-InputHostPrebuilt `
            -Directory $PrebuiltDirectory -SourceRoot $source
    }
}
catch {
    $script:result.outcome = 'FAIL'
    $script:result.error_reason = $_.Exception.Message
    $script:result.exception_type = $_.Exception.GetType().FullName
    Complete-Run 1
}

if (-not ($env:USERNAME -ceq 'WDAGUtilityAccount' -or
    $env:USERNAME -cmatch '^LKDWF_[0-9a-f]{8}$')) {
    $script:result.error_reason = 'guest_environment_required'
    $script:result.guest_user = $env:USERNAME
    Complete-Run 3
}

try {
    Require-Runner (Test-LowerSha256 $ExpectedDllSha256) (
        'Expected DLL SHA-256 must be 64 lower-case hex characters.')
    Require-Runner ($HostKind -ceq 'winforms_textbox' -or
        $HostKind -ceq 'richedit50w' -or
        $HostKind -ceq 'wpf_textbox') (
        "Unsupported host kind: $HostKind")
    Require-Runner (-not $WpfFocusedViewReady -or $HostKind -ceq 'wpf_textbox') `
        'Focused-view readiness is WPF-only.'
    $script:expectedKeys = switch ($Sequence) {
        'basic' { @('C','I','Space','A','Space','O','E','K','Space') }
        'long_english' { @('A','B','C','D','E','F','G','H','I','J','K','Enter') }
        'homophone' { @('Apostrophe','M','N','F','O','Space','D0') }
        'phonetic' { @('Apostrophe','Semicolon','V','U','D8','Space','D0') }
        'shift_english' { @('Shift','A','B','C') }
        default { throw "Unsupported sequence: $Sequence" }
    }
    $script:expectedKeys = @($script:expectedKeys)
    Require-Runner ($ProfileEntry -ceq 'default_or_hotkey' -or
        $ProfileEntry -ceq 'activate_profile_flags_0') (
        "Unsupported profile entry: $ProfileEntry")
    Require-Runner ($FocusScenario -ceq 'steady' -or
        $FocusScenario -ceq 'focus_away_back') (
        "Unsupported focus scenario: $FocusScenario")
    Require-Runner ($HostKind -ceq 'winforms_textbox' -or
        ($ProfileEntry -ceq 'default_or_hotkey' -and
            $FocusScenario -ceq 'steady')) (
        'New hosts only support default_or_hotkey and steady.')
    Require-Runner ($TimeoutMs -ge 1000 -and $TimeoutMs -le 600000) (
        'TimeoutMs must be between 1000 and 600000.')
    Require-Runner ($KeyIntervalMs -in @(20,25,40,80)) (
        'KeyIntervalMs must be 20, 25, 40, or 80.')

    $testsRoot = Join-Path $source 'windows\native\tests'
    $cppSource = Join-Path $testsRoot 'input_host_identity.cpp'
    $csSource = Join-Path $testsRoot 'input_host_fixture.cs'
    $oracleHeader = Join-Path $testsRoot 'input_host_oracle.hpp'
    foreach ($sourceFile in @($cppSource, $csSource, $oracleHeader)) {
        Require-Runner (Test-Path -LiteralPath $sourceFile -PathType Leaf) (
            "Required source is missing: $sourceFile")
    }
    $helperDll = Join-Path $runDir 'input_host_identity.dll'
    $fixtureExe = Join-Path $runDir 'input_host_fixture.exe'
    $script:result.cpp_source_sha256 = Get-InputHostSha256 -Path $cppSource
    $script:result.cs_source_sha256 = Get-InputHostSha256 -Path $csSource
    $script:result.oracle_header_sha256 =
        Get-InputHostSha256 -Path $oracleHeader
    if (-not [string]::IsNullOrWhiteSpace($PrebuiltDirectory)) {
        Copy-Item -LiteralPath $script:result.prebuilt.fixture_path `
            -Destination $fixtureExe
        Copy-Item -LiteralPath $script:result.prebuilt.helper_path `
            -Destination $helperDll
        $script:result.prebuilt.copied_to_run = $true
        $script:result.prebuilt.run_fixture_path = $fixtureExe
        $script:result.prebuilt.run_helper_path = $helperDll
    }
    else {
        $compiler = (Resolve-Path -LiteralPath (
            Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).Path
        $cscCompiler = (Resolve-Path -LiteralPath $Csc -ErrorAction Stop).Path
        $presentationFramework =
            Resolve-FrameworkAssembly $cscCompiler 'PresentationFramework.dll'
        $presentationCore =
            Resolve-FrameworkAssembly $cscCompiler 'PresentationCore.dll'
        $windowsBase =
            Resolve-FrameworkAssembly $cscCompiler 'WindowsBase.dll'
        $systemXaml =
            Resolve-FrameworkAssembly $cscCompiler 'System.Xaml.dll'
        $targetFlags = & (
            Join-Path $source 'windows\native\windows-target-flags.ps1')
        $oldPath = $env:PATH
        try {
            $env:PATH = (Split-Path -Parent $compiler) + ';' + $oldPath
            $native = Invoke-InputHostProcess -FilePath $compiler -Arguments @(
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
            ) -Name 'compile-native' -WorkingDirectory $runDir `
                -StdoutPath (Join-Path $runDir 'compile-native.stdout.txt') `
                -StderrPath (Join-Path $runDir 'compile-native.stderr.txt') `
                -TimeoutMs 120000
            $script:result.native_compile = $native
            Require-Runner (-not $native.timed_out -and
                -not $native.drain_timed_out -and
                [string]::IsNullOrEmpty($native.error_reason) -and
                $native.exit_code -eq 0) (
                'Native helper compilation failed.')

            $managed = Invoke-InputHostProcess -FilePath $cscCompiler -Arguments @(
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
            ) -Name 'compile-managed' -WorkingDirectory $runDir `
                -StdoutPath (Join-Path $runDir 'compile-managed.stdout.txt') `
                -StderrPath (Join-Path $runDir 'compile-managed.stderr.txt') `
                -TimeoutMs 120000
            $script:result.managed_compile = $managed
            Require-Runner (-not $managed.timed_out -and
                -not $managed.drain_timed_out -and
                [string]::IsNullOrEmpty($managed.error_reason) -and
                $managed.exit_code -eq 0) (
                'Managed fixture compilation failed.')

            $script:result.compiler = $compiler
            $script:result.csc = $cscCompiler
            $script:result.managed_framework_references = @(
                $presentationFramework,
                $presentationCore,
                $windowsBase,
                $systemXaml
            )
        }
        finally {
            $env:PATH = $oldPath
        }
    }
    $script:result.fixture_sha256 = Get-InputHostSha256 -Path $fixtureExe
    $script:result.helper_sha256 = Get-InputHostSha256 -Path $helperDll
    if (-not [string]::IsNullOrWhiteSpace($PrebuiltDirectory)) {
        Require-Runner ($script:result.fixture_sha256 -ceq
            $script:result.prebuilt.fixture_sha256) (
            'Copied prebuilt fixture SHA changed.')
        Require-Runner ($script:result.helper_sha256 -ceq
            $script:result.prebuilt.helper_sha256) (
            'Copied prebuilt helper SHA changed.')
        $prebuiltReceiptPath = Join-Path $runDir 'prebuilt-receipt.json'
        [IO.File]::WriteAllText(
            $prebuiltReceiptPath,
            ($script:result.prebuilt | ConvertTo-Json -Depth 6),
            $utf8)
        $script:result.prebuilt_receipt = $prebuiltReceiptPath
    }

    $fixtureJson = Join-Path $runDir 'fixture-result.json'
    $fixtureArguments = @(
        '--mode real'
        ('--result-path "' + $fixtureJson + '"')
        ('--guest-output-root "' + $output + '"')
        ('--host-kind ' + $HostKind)
        ('--expected-dll-sha256 ' + $ExpectedDllSha256)
        ('--expected-send-count ' + ($expectedKeys.Count * 2))
        ('--sequence ' + $Sequence)
        ('--key-interval-ms ' + $KeyIntervalMs)
        ('--profile-entry ' + $ProfileEntry)
        ('--focus-scenario ' + $FocusScenario)
        ('--timeout-ms ' + $TimeoutMs)
    )
    if ($WpfFocusedViewReady) {
        $fixtureArguments += '--wpf-focused-view-ready'
    }
    if ($PrepareMicrosoftBopomofo) {
        $fixtureArguments += '--prepare-ms-bopomofo'
    }
    $fixtureProcess = Invoke-TimedFixture $fixtureExe $fixtureArguments `
        $runDir ($TimeoutMs + 10000)
    $script:result.fixture_process = $fixtureProcess
    Require-Runner (Test-Path -LiteralPath $fixtureJson -PathType Leaf) (
        'Fixture did not produce result JSON.')
    $fixture = Read-StrictUtf8Json $fixtureJson
    $script:result.fixture_result = $fixtureJson
    $script:result.fixture_run_id = $fixture.run_id
    $script:result.fixture_outcome = $fixture.outcome
    $script:result.fixture_error_reason = $fixture.error_reason
    $script:result.fixture_true_os_input = $fixture.true_os_input
    Require-Runner ($fixture.schema -ceq 'liukai-input-host-run-v1') (
        'Fixture schema mismatch.')
    Require-Runner ($fixture.mode -ceq 'real') 'Fixture mode mismatch.'
    Require-Runner ($fixture.requested_host_kind -ceq $HostKind) (
        'Fixture requested host kind mismatch.')
    Require-Runner ($fixture.actual_host_kind -ceq $HostKind) (
        'Fixture actual host kind mismatch.')
    Require-Runner ($fixture.sequence -ceq $Sequence) (
        'Fixture sequence mismatch.')
    Require-Runner ($fixture.profile_entry -ceq $ProfileEntry) (
        'Fixture profile entry mismatch.')
    Require-Runner ($fixture.focus_scenario -ceq $FocusScenario) (
        'Fixture focus scenario mismatch.')
    Require-Runner ($fixture.wpf_readiness_mode -ceq $script:result.wpf_readiness_mode) (
        'Fixture WPF readiness mode mismatch.')
    if ($WpfFocusedViewReady) {
        $script:result.focused_view_readiness = $fixture.focused_view_readiness
        Require-Runner ($fixture.focused_view_readiness.ready -eq $true -and
            $fixture.focused_view_readiness.current_stable_ms -ge 250 -and
            $fixture.focused_view_readiness.sample_count -gt 1) (
            'Focused WPF view did not settle before input.')
    }
    Require-Runner ($fixture.timeout_ms -eq $TimeoutMs) (
        'Fixture timeout mismatch.')
    Require-Runner ($fixture.key_interval_ms -eq $KeyIntervalMs) (
        'Fixture key interval mismatch.')
    Require-Runner ($fixtureProcess.exit_code -eq 0) (
        "Fixture process exited $($fixtureProcess.exit_code): $($fixture.error_reason)")
    Require-Runner ($fixture.outcome -ceq 'PASS') (
        "Fixture did not pass: $($fixture.error_reason)")
    Require-Runner ($fixture.true_os_input -ceq 'COVERED') (
        'Fixture did not cover true OS input.')
    Require-Runner (-not $fixture.timed_out) 'Fixture reported a timeout.'
    Require-Runner ($fixture.host_proof.actual_host_kind -ceq $HostKind) (
        'Fixture host proof actual kind mismatch.')
    if ($HostKind -ceq 'winforms_textbox') {
        Require-Runner ($fixture.control_type -ceq
            'System.Windows.Forms.TextBox') (
            'Fixture control is not an ordinary TextBox.')
        Require-Runner ($fixture.control_type_exact -eq $true) (
            'Fixture control type is derived or substituted.')
        Require-Runner ($fixture.editor_ime_mode_configured -ceq 'Inherit') (
            'Editor configured ImeMode is not Inherit.')
        Require-Runner ($fixture.parent_ime_mode_configured -ceq 'Inherit') (
            'Parent configured ImeMode is not Inherit.')
        Require-Runner (
            $fixture.host_proof.winforms_control_type_exact -eq $true -and
            $fixture.host_proof.winforms_control_type -ceq
                'System.Windows.Forms.TextBox' -and
            $fixture.host_proof.winforms_editor_ime_mode -ceq 'Inherit' -and
            $fixture.host_proof.winforms_parent_ime_mode -ceq 'Inherit') (
            'Ordinary host runtime proof mismatch.')
        Require-Runner ($fixture.editor_hwnd_independent -eq $true -and
            $fixture.editor_hwnd_kind -ceq 'independent_win32_edit') (
            'Ordinary editor HWND was not independently identified.')
    }
    elseif ($HostKind -ceq 'richedit50w') {
        $expectedMsftEdit = [IO.Path]::Combine(
            [Environment]::SystemDirectory,
            'msftedit.dll')
        Require-Runner (
            $fixture.host_proof.richedit_native_hwnd_present -eq $true -and
            $fixture.host_proof.richedit_system_module_loaded -eq $true -and
            [IO.Path]::GetFullPath(
                $fixture.host_proof.richedit_system_module_path) -ieq
                [IO.Path]::GetFullPath($expectedMsftEdit) -and
            $fixture.host_proof.native_class_readback_present -eq $true -and
            $fixture.host_proof.native_class_name -ceq 'RICHEDIT50W' -and
            $fixture.host_proof.edit_style_write_observed -eq $true -and
            $fixture.host_proof.edit_style_write_uses_only_ses_usectf -eq $true -and
            $fixture.host_proof.edit_style_readback_present -eq $true -and
            (([uint32]$fixture.host_proof.edit_style_readback -band
                [uint32]0x00010000) -eq [uint32]0x00010000) -and
            $fixture.host_proof.edit_style_readback_has_ses_usectf -eq $true) (
            'RichEdit native class/module/SES_USECTF proof mismatch.')
        Require-Runner ($fixture.editor_hwnd_independent -eq $true -and
            $fixture.editor_hwnd_kind -ceq 'native_richedit50w') (
            'RichEdit native HWND was not independently identified.')
    }
    else {
        Require-Runner ($fixture.control_type -ceq
            'System.Windows.Controls.TextBox' -and
            $fixture.control_type_exact -eq $true -and
            $fixture.top_level_type -ceq 'System.Windows.Window') (
            'Fixture editor is not an exact WPF TextBox.')
        Require-Runner (
            $fixture.host_proof.wpf_application_run_observed -eq $true -and
            $fixture.host_proof.wpf_application_exact -eq $true -and
            $fixture.host_proof.wpf_window_exact -eq $true -and
            $fixture.host_proof.wpf_textbox_exact -eq $true -and
            $fixture.host_proof.wpf_dispatcher_timer_on_window_dispatcher -eq $true -and
            $fixture.host_proof.wpf_dispatcher_timer_interval_ms -eq $KeyIntervalMs -and
            $fixture.host_proof.wpf_interop_wrapper_present -eq $false -and
            $fixture.host_proof.wpf_hwnd_source_present -eq $true -and
            $fixture.host_proof.wpf_hwnd_source_handle -ceq
                $fixture.window_hwnd -and
            $fixture.host_proof.wpf_editor_is_keyboard_focused_element -eq $true -and
            $fixture.host_proof.wpf_editor_is_keyboard_focused -eq $true -and
            $fixture.host_proof.wpf_native_foreground_owns_window -eq $true) (
            'WPF runtime object/Dispatcher/HwndSource/focus proof mismatch.')
        Require-Runner ($fixture.editor_hwnd_independent -eq $false -and
            $fixture.editor_hwnd_kind -ceq
                'hwndsource_containing_window' -and
            $fixture.editor_containing_hwnd -ceq $fixture.window_hwnd -and
            $fixture.editor_hwnd -ceq $fixture.window_hwnd) (
            'WPF containing HWND was mislabeled as an independent editor HWND.')
    }
    Require-Runner ($fixture.caps_lock_on_at_start -is [bool]) (
        'Fixture CapsLock state is missing.')
    $expectedText = switch ($Sequence) {
        'basic' { ([char]0x4e2d).ToString() + ([char]0x5c0d).ToString() + ([char]0x5638).ToString() }
        'long_english' { if ($fixture.caps_lock_on_at_start) { 'ABCDEFGHIJK' } else { 'abcdefghijk' } }
        'homophone' { ([char]0x8766).ToString() }
        'phonetic' { ([char]0x778e).ToString() }
        'shift_english' { if ($fixture.caps_lock_on_at_start) { 'ABC' } else { 'abc' } }
    }
    Require-Runner ($fixture.expected_text -ceq $expectedText) (
        'Fixture expected text changed.')
    Require-Runner ($fixture.actual_text -ceq $expectedText) (
        'Fixture actual control text did not match.')
    Require-Runner ($fixture.expected_dll_sha256 -ceq $ExpectedDllSha256) (
        'Fixture expected DLL hash mismatch.')
    Require-Runner ($fixture.actual_dll_sha256 -ceq $ExpectedDllSha256) (
        'Loaded DLL hash mismatch.')
    Require-Runner ([IO.Path]::IsPathRooted($fixture.actual_dll_path)) (
        'Loaded DLL path is not absolute.')
    Require-Runner ([IO.Path]::GetFileName($fixture.actual_dll_path) -ieq
        'BoshiamyTsf.dll') 'Loaded module is not BoshiamyTsf.dll.'
    Require-Runner ($fixture.loaded_dll_count -eq 1) (
        'Loaded BoshiamyTsf.dll count is not unique.')
    Require-Runner (@($fixture.loaded_modules).Count -eq 1) (
        'Loaded module evidence count is not one.')
    Require-Runner ($fixture.expected_service_clsid -ceq
        '{5d7c4291-2b34-4ce8-8a11-39627105c42e}') (
        'Fixture expected service CLSID mismatch.')
    Require-Runner ($fixture.actual_service_clsid -ceq
        $fixture.expected_service_clsid) 'Actual service CLSID mismatch.'
    Require-Runner ($fixture.expected_profile_guid -ceq
        '{7254a21f-6eb1-4217-a42c-c27301175d90}') (
        'Fixture expected profile GUID mismatch.')
    Require-Runner ($fixture.actual_profile_guid -ceq
        $fixture.expected_profile_guid) 'Actual profile GUID mismatch.'
    Require-Runner ($fixture.expected_language -eq 0x0404 -and
        $fixture.actual_language -eq 0x0404) 'Profile language mismatch.'
    Require-Runner ($fixture.expected_send_count -eq ($expectedKeys.Count * 2) -and
        $fixture.actual_send_count -eq ($expectedKeys.Count * 2)) 'SendInput count mismatch.'

    Require-Runner ($fixture.window_hwnd -match '^0x[0-9a-f]+$' -and
        $fixture.editor_hwnd -match '^0x[0-9a-f]+$') (
        'Missing window/editor or containing HWND.')
    Require-Runner ($fixture.focus.readiness.editor_focused -eq $true -and
        $fixture.focus.readiness.foreground_owns_editor_host -eq $true) (
        'Initial focus/readiness evidence mismatch.')
    Require-Runner ($fixture.focus.readiness.editor_top_level_hwnd -ceq
        $fixture.focus.readiness.foreground_hwnd) (
        'Foreground boolean did not identify the editor host top-level window.')
    Require-Runner ($fixture.focus.after_input.editor_focused -eq $true -and
        $fixture.focus.after_input.foreground_owns_editor_host -eq $true) (
        'Final focus evidence mismatch.')
    if ($fixture.focus.focus_click_attempted -eq $true) {
        Require-Runner ($fixture.focus.focus_click_attempt.sent_count -eq 3 -and
            $fixture.focus.focus_click_attempt.expected_sent_count -eq 3 -and
            $fixture.focus.focus_click_attempt.win32_error -eq 0 -and
            $fixture.focus.focus_click_attempt.send_input_called -eq $true -and
            $fixture.focus.focus_click_attempt.reason -ceq 'send_input_complete') (
            'Required TextBox focus click did not send all three mouse events.')
        Require-Runner (
            $fixture.focus.focus_click_attempt.before.editor_focused -eq $true -and
            $fixture.focus.focus_click_attempt.before.foreground_owns_editor_host -eq $false) (
            'TextBox focus click was not limited to missing foreground.')
        Require-Runner (
            $fixture.focus.focus_click_attempt.form_visible -eq $true -and
            $fixture.focus.focus_click_attempt.editor_visible -eq $true -and
            $fixture.focus.focus_click_attempt.window_minimized -eq $false -and
            $fixture.focus.focus_click_attempt.editor_width -gt 0 -and
            $fixture.focus.focus_click_attempt.editor_height -gt 0) (
            'TextBox focus click visibility/size evidence is incomplete.')
        Require-Runner (
            $fixture.focus.focus_click_attempt.point_in_virtual_screen -eq $true -and
            $fixture.focus.focus_click_attempt.window_at_point_hwnd -ceq
                $fixture.editor_hwnd -and
            $fixture.focus.focus_click_attempt.editor_hwnd -ceq
                $fixture.editor_hwnd) (
            'Focus click point was not owned by the actual editor surface HWND.')
        if ($HostKind -ceq 'wpf_textbox') {
            Require-Runner (
                $fixture.focus.focus_click_attempt.editor_hwnd_independent -eq $false -and
                $fixture.focus.focus_click_attempt.editor_hwnd_kind -ceq
                    'hwndsource_containing_window' -and
                $fixture.focus.focus_click_attempt.point_owned_by_surface_target -eq $true) (
                'WPF focus click did not target the real editor-containing HWND.')
        }
        else {
            Require-Runner (
                $fixture.focus.focus_click_attempt.editor_hwnd_independent -eq $true -and
                $fixture.focus.focus_click_attempt.point_owned_by_editor -eq $true) (
                'Focus click did not target the independent native editor HWND.')
        }
        Require-Runner (
            $fixture.focus.focus_click_attempt.point_owned_by_process -eq $true -and
            $fixture.focus.focus_click_attempt.window_at_point_pid -eq
                $fixture.pid -and
            $fixture.focus.focus_click_attempt.process_id -eq $fixture.pid) (
            'TextBox focus click point was not owned by the fixture process.')
        Require-Runner (
            $null -ne $fixture.focus.focus_click_attempt.started_monotonic_ns -and
            $null -ne $fixture.focus.focus_click_attempt.finished_monotonic_ns -and
            $fixture.focus.focus_click_attempt.finished_monotonic_ns -ge
                $fixture.focus.focus_click_attempt.started_monotonic_ns) (
            'TextBox focus click monotonic timing is invalid.')
    }
    if ($FocusScenario -ceq 'focus_away_back') {
        Require-Runner ($fixture.focus.away_focus_observed -eq $true) (
            'Focus-away transition was not observed.')
        Require-Runner ($fixture.focus.away_editor_focused -eq $false) (
            'Editor remained focused during the away transition.')
        Require-Runner ($fixture.focus.away_focus_hwnd -ceq
            $fixture.focus.away_target_hwnd) (
            'Focus-away HWND did not identify the away target.')
    }

    $profileRequest = $fixture.profile.request
    if ($ProfileEntry -ceq 'default_or_hotkey') {
        Require-Runner ($profileRequest.called -eq $false -and
            $profileRequest.status -ceq 'not_called') (
            'Default/hotkey entry unexpectedly called ActivateProfile.')
        Require-Runner ($profileRequest.manager_before.status -ceq 'not_called' -and
            $profileRequest.manager_after.status -ceq 'not_called') (
            'Default/hotkey manager observations are not marked not_called.')
    }
    else {
        Require-Runner ($profileRequest.called -eq $true -and
            $profileRequest.status -ceq 'called' -and
            $fixture.profile.activate_flags -eq 0) (
            'ActivateProfile layer did not use exactly flags 0.')
        Require-Runner ($profileRequest.hresult -eq 0) (
            'ActivateProfile(flags=0) did not return S_OK.')
        Require-Runner ($profileRequest.manager_before.status -ceq 'observed' -and
            $profileRequest.manager_after.status -ceq 'observed') (
            'ActivateProfile manager observations are missing.')
    }
    Require-Runner ($fixture.profile.active_at_readiness.has_value -eq $true -and
        $fixture.profile.active_at_readiness.matches_expected -eq $true) (
        'Actual active profile was not ready before input.')
    Require-Runner ($fixture.profile.final.has_value -eq $true -and
        $fixture.profile.final.matches_expected -eq $true) (
        'Actual active profile changed by completion.')
    Require-Runner ($fixture.manager.status -ceq 'observed') (
        'Readiness manager observation is missing.')

    $sendEvents = @($fixture.send.events)
    Require-Runner ($sendEvents.Count -eq $expectedKeys.Count) (
        'Sequence key-pair count mismatch.')
    [uint32]$recordedSendCount = 0
    for ($keyIndex = 0; $keyIndex -lt $sendEvents.Count; ++$keyIndex) {
        $keyEvent = $sendEvents[$keyIndex]
        Require-Runner ($keyEvent.key -ceq $expectedKeys[$keyIndex]) (
            "Sequence key $keyIndex mismatch.")
        Require-Runner ($keyEvent.scan_code -ne 0) (
            "Sequence key $keyIndex has no scan code.")
        Require-Runner ($keyEvent.down.flags -eq 0x0008 -and
            $keyEvent.up.flags -eq 0x000a) (
            "Sequence key $keyIndex did not use scan-code down/up flags.")
        $recordedSendCount += [uint32]$keyEvent.down.sent_count
        $recordedSendCount += [uint32]$keyEvent.up.sent_count
    }
    Require-Runner ($recordedSendCount -eq ($expectedKeys.Count * 2)) (
        'SendInput per-event evidence does not total 18.')
    Require-Runner ($fixture.send.finished_monotonic_ns -ge
        $fixture.send.started_monotonic_ns -and
        $fixture.send.duration_monotonic_ns -ge 0) (
        'SendInput monotonic timing is invalid.')

    $script:result.true_os_input = 'COVERED'
    $script:result.actual_host_kind = $fixture.actual_host_kind
    $script:result.outcome = 'PASS'
    $script:result.error_reason = $null
    Complete-Run 0
}
catch {
    $script:result.outcome = 'FAIL'
    $script:result.error_reason = $_.Exception.Message
    $script:result.exception_type = $_.Exception.GetType().FullName
    if (Test-Path -LiteralPath (Join-Path $runDir 'fixture-result.json')) {
        try {
            $failedFixture = Read-StrictUtf8Json (
                Join-Path $runDir 'fixture-result.json')
            $script:result.fixture_outcome = $failedFixture.outcome
            $script:result.fixture_error_reason = $failedFixture.error_reason
            $script:result.fixture_true_os_input =
                $failedFixture.true_os_input
            if ($script:result.true_os_input -cne
                'UNKNOWN_PROCESS_TIMEOUT') {
                if ($failedFixture.true_os_input -ceq 'ATTEMPTED') {
                    $script:result.true_os_input = 'ATTEMPTED'
                }
                elseif ($failedFixture.true_os_input -cne 'COVERED') {
                    $script:result.true_os_input =
                        $failedFixture.true_os_input
                }
                else {
                    $script:result.true_os_input = 'NOT_COVERED'
                }
            }
        }
        catch {
            $script:result.fixture_json_error = $_.Exception.Message
        }
    }
    Complete-Run 1
}
