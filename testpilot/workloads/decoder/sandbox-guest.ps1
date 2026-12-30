$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
$product = 'C:\Program Files\LiuKai'
if ($env:USERNAME -cne 'WDAGUtilityAccount' -or $PSScriptRoot -ine 'C:\Packet' -or (Test-Path $product)) {
    throw 'Requires an empty Windows Sandbox.'
}
Start-Transcript -Path C:\Results\guest.log
function Assert-Hash([string]$Path, [string]$Expected) {
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ine $Expected) { throw "Unexpected hash: $Path" }
}
function Invoke-Setup([string]$Path, [string]$Operation, [string]$Stage, [int[]]$ExitCodes = @(0,3010)) {
    $p = Start-Process $Path -ArgumentList "/$Operation /quiet /norestart /log C:\Results\$Stage.log" -WorkingDirectory $env:TEMP -WindowStyle Hidden -PassThru
    $null = $p.Handle
    # A failed upgrade can include two MSI policy checks, for install and recovery.
    if (!$p.WaitForExit(360000)) { throw "Timed out: $Stage" }
    if ($p.ExitCode -notin $ExitCodes) { throw "$Stage failed: $($p.ExitCode)" }
}
function Assert-UpgradeStages([string]$Path, [string[]]$Stages) {
    $log = Get-Content -LiteralPath $Path -Raw
    $start = 0
    foreach ($stage in $Stages) {
        $pos = $log.IndexOf($stage, $start, [StringComparison]::Ordinal)
        if ($pos -lt 0) { throw "Missing or out-of-order stage in ${Path}: $stage" }
        $start = $pos + $stage.Length
    }
}
function Get-TableDeletes {
    # REG_MULTI_SZ can include empty destinations (deletes). Read both
    # queues without PowerShell's registry-provider array conversion.
    $manager = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM\CurrentControlSet\Control\Session Manager')
    $scheduled = @()
    try {
        foreach ($name in 'PendingFileRenameOperations','PendingFileRenameOperations2') {
            $pairs = $manager.GetValue($name)
            if ($null -eq $pairs) { continue }
            if ($pairs -isnot [string[]] -or $pairs.Count % 2) { throw "Malformed $name" }
            for ($i = 0; $i -lt $pairs.Count; $i += 2) {
                $source = $pairs[$i]
                if ($source -notlike '*\dictionary.tsv') { continue }
                "$name $source -> $($pairs[$i + 1])" | Add-Content C:\Results\table-queue.log
                if ($pairs[$i + 1]) { throw 'Unexpected table rename.' }
                # The sandbox also reports the native delete form *1\??\C:\...
                foreach ($prefix in @('*1\??\', '\??\', '\\?\')) {
                    if ($source.StartsWith($prefix, [StringComparison]::Ordinal)) {
                        $source = $source.Substring($prefix.Length)
                        break
                    }
                }
                $scheduled += [IO.Path]::GetFullPath($source)
            }
        }
    } finally { $manager.Close() }
    return $scheduled
}
function Test-Input([string]$name, [string]$dll, [string]$editor, [string]$sequence, [string]$focus) {
    $runner = 'C:\Packet\windows\native\tests\run-input-sandbox-tests.ps1'
    $dir = "C:\Results\$name"
    $opts = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$runner,
        '-SourceRoot','C:\Packet','-PacketRoot','C:\Packet','-PrebuiltDirectory','C:\Packet',
        '-OutputRoot',$dir,'-ExpectedDllSha256',$dll,'-HostKind',$editor,'-Sequence',$sequence,
        '-FocusScenario',$focus,'-KeyIntervalMs','40','-TimeoutMs','20000')
    if ($editor -eq 'wpf_textbox') { $opts += '-WpfFocusedViewReady' }
    $child = Start-Process powershell.exe -ArgumentList $opts -WindowStyle Hidden -PassThru -WorkingDirectory $env:TEMP -RedirectStandardOutput "$dir.out" -RedirectStandardError "$dir.err"
    # Retain the Windows PowerShell 5 process handle through exit-code readback.
    $null = $child.Handle
    if (!$child.WaitForExit(45000)) { throw "Timed out: $name" }
    if ($child.ExitCode -ne 0) { throw "Input failed: $name, exit $($child.ExitCode)" }
    $report = Get-Content "$dir\input-host-*\runner-result.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($report.outcome -cne 'PASS' -or $report.true_os_input -cne 'COVERED') { throw "Missing OS evidence: $name" }
}
function Test-UpgradeRollback {
    $failure = Join-Path $env:TEMP 'rollback.exe'
    Copy-Item C:\Packet\rollback.exe -Destination $failure
    Assert-Hash $failure $expected.rollback
    Invoke-Setup $failure install rollback @(1603, 0x80070643)
    $log = 'C:\Results\rollback_000_LiuKaiMsi.log'
    Assert-UpgradeStages $log @('upgrade-view-ready', 'base-registration-committed',
        'FailAfterRegistration returned actual error code 1603', 'upgrade-view-removed')
    $queued = @(Get-TableDeletes)
    if ((Test-Path "$runtime\dictionary.tsv") -or $queued -contains "$runtime\dictionary.tsv" -or $queued -contains $oldTable) {
        throw 'Upgrade table or its reboot cleanup survived rollback.'
    }
    Assert-Hash $oldTable $oldHash
    Assert-Hash $oldDll $oldDllHash
    Test-Input 'rollback-basic' $oldDllHash 'winforms_textbox' 'basic' 'steady'
}
$expected = Get-Content C:\Packet\expected.json -Raw | ConvertFrom-Json
$upgrade = $expected.PSObject.Properties.Name -contains 'previous'
$runtime = Join-Path $product "versions\$($expected.version)\x64"
if ($upgrade) {
    $previous = Join-Path $env:TEMP 'previous.exe'
    Copy-Item C:\Packet\previous.exe -Destination $previous
    Assert-Hash $previous $expected.previous
    Invoke-Setup $previous install previous
    $oldTable = "$product\versions\0.1.6\x64\dictionary.tsv"
    $oldHash = (Get-FileHash $oldTable).Hash
    $oldDll = Join-Path (Split-Path $oldTable) 'BoshiamyTsf.dll'
    $oldDllHash = (Get-FileHash $oldDll).Hash.ToLowerInvariant()
    Test-UpgradeRollback
}
$setup = Join-Path $env:TEMP 'setup.exe'
Copy-Item C:\Packet\setup.exe -Destination $setup
Assert-Hash $setup $expected.setup
Invoke-Setup $setup install install
Assert-Hash "$runtime\BoshiamyTsf.dll" $expected.dll
Assert-Hash "$runtime\dictionary.a2" $expected.image
if ($upgrade) {
    if (Test-Path $oldTable) { throw 'Old runtime was not retired.' }
    Assert-Hash "$runtime\dictionary.tsv" $oldHash
    Assert-UpgradeStages 'C:\Results\install_000_LiuKaiMsi.log' @('upgrade-view-ready', 'base-registration-committed', 'upgrade-view-scheduled')
    $scheduled = @(Get-TableDeletes)
    if ($scheduled -notcontains "$runtime\dictionary.tsv" -or $scheduled -contains $oldTable) {
        throw 'Unexpected reboot cleanup for the legacy table.'
    }
} elseif (Test-Path "$runtime\dictionary.tsv") { throw 'Unexpected second dictionary.' }
$passed = @()
foreach ($editor in 'winforms_textbox','richedit50w','wpf_textbox') {
    $sequences = @('basic')
    if ($editor -eq 'winforms_textbox') { $sequences += 'long_english','homophone','phonetic','shift_english','shift_after_focus' }
    foreach ($item in $sequences) {
        $sequence = $item
        $focus = 'steady'
        if ($item -eq 'shift_after_focus') { $sequence = 'shift_english'; $focus = 'focus_away_back' }
        $name = "$editor-$sequence-$focus"
        Test-Input $name $expected.dll $editor $sequence $focus
        $passed += $name
    }
}
if ($upgrade) {
    Invoke-Setup $setup uninstall uninstall
    if (Test-Path $product) { throw 'Runtime remains after uninstall.' }
}
@{verified=$expected; passed=$passed; upgraded_and_removed=$upgrade} | ConvertTo-Json -Depth 4 | Set-Content C:\Results\result.json -Encoding UTF8
Stop-Transcript
