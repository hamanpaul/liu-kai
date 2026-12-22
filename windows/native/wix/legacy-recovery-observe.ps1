# Collect state for the legacy orphan guard; no writes or cleanup are performed.
. "$PSScriptRoot\legacy-owner-marker.ps1"
. "$PSScriptRoot\legacy-recovery-backup.ps1"
$legacyProfileParent = 'Software\Microsoft\CTF\TIP\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\LanguageProfile\0x00000404'
$legacyMarkerParent = 'Software\LiuKai\Installer\{5D7C4291-2B34-4CE8-8A11-39627105C42E}'
$legacyProfile = "$legacyProfileParent\{7254A21F-6EB1-4217-A42C-C27301175D90}"
function Open-LegacyHive([string]$Hive) { [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, 'Registry64') }

# The snapshot fingerprint covers the state as JSON, so receipts written by
# earlier releases depend on the name and order of every field here and below.
function Get-LegacyCommonState([string]$Cli, [string]$HistoryProbe, [string]$ExpectedUserSid) {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $status = & $Cli '--status' '--machine-com-x64' 2>&1 | Out-String
    $statusExit = $LASTEXITCODE
    $status = $status | ConvertFrom-Json
    $history = & $HistoryProbe 2>&1 | Out-String
    $historyExit = $LASTEXITCODE
    $history = $history | ConvertFrom-Json
    if ($history.kind -cne 'liukai-history-preflight-v1') { throw 'Unrecognized transaction history report.' }
    $installRoot = [IO.Path]::GetFullPath("$env:ProgramFiles\LiuKai")
    $removalReceipt = "WuGai-$(Get-LegacyTextHash $installRoot.ToLowerInvariant()).json"
    return [ordered]@{
        IsElevated=([Security.Principal.WindowsPrincipal]$identity).IsInRole(
            [Security.Principal.WindowsBuiltInRole]::Administrator)
        UserSid=$identity.User.Value
        ExpectedUserSid=$ExpectedUserSid
        HistoryExit=$historyExit
        HistoryInspection=$history.machine_history
        LegacyHistoryInspection=$history.legacy_history
        PendingFileRemoval=Test-Path -LiteralPath "$env:ProgramFiles\.wugai-uninstall-file-recovery\$removalReceipt"
        PendingMaintenancePublication=Test-Path -LiteralPath "$installRoot.maintenance.publish.json"
        InstallRootExists=Test-Path -LiteralPath $installRoot
        MaintenanceRootExists=Test-Path -LiteralPath "$installRoot.maintenance"
        StatusExit=$statusExit
        Status=$status
    }
}
function Get-LegacyRecoveryState {
    param([Parameter(Mandatory=$true)][string]$Cli,
          [Parameter(Mandatory=$true)][string]$HistoryProbe,
          [Parameter(Mandatory=$true)][string]$ExpectedUserSid)
    $state = Get-LegacyCommonState $Cli $HistoryProbe $ExpectedUserSid
    $hkcu = Open-LegacyHive 'CurrentUser'
    $profileKey = $hkcu.OpenSubKey($legacyProfile)
    $markerKey = $hkcu.OpenSubKey("$legacyMarkerParent\Profile")
    try {
        if ($null -eq $profileKey -or $null -eq $markerKey) {
            throw 'Expected user profile or ownership marker missing.'
        }
        $profileNames = @($profileKey.GetValueNames())
        $markerNames = @($markerKey.GetValueNames())
        if ($profileNames.Count -ne 1 -or $markerNames.Count -ne 1) { throw 'Unexpected registry value count.' }
        $record = $markerKey.GetValue('Record')
        if ($record -isnot [byte[]]) { throw 'Invalid owner marker.' }
        $owner = Read-LegacyOwnerMarker $record
        $state += [ordered]@{
            ProfileSubkeys=$profileKey.SubKeyCount
            ProfileValueCount=$profileNames.Count
            ProfileValueName=$profileNames[0]
            ProfileValueKind=$profileKey.GetValueKind('Enable').ToString()
            ProfileEnable=$profileKey.GetValue('Enable')
            MarkerSubkeys=$markerKey.SubKeyCount
            MarkerValueCount=$markerNames.Count
            MarkerValueName=$markerNames[0]
            MarkerValueKind=$markerKey.GetValueKind('Record').ToString()
            MarkerOwner=$owner.Owner
            MarkerIcon=$owner.Icon
            MarkerEnabled=$owner.Enabled
            MarkerEncodingValid=$true
            MarkerBytes=[Convert]::ToBase64String($record)
            ExpectedIcon="$env:ProgramFiles\LiuKai\shared\branding.dll"
        }
        return [pscustomobject]$state
    } finally { foreach ($key in $profileKey, $markerKey, $hkcu) { if ($key) { $key.Dispose() } } }
}

# Read-only state for interrupted-backup restoration; unlike initial recovery,
# either user leaf may already be absent. Never creates a registry key.
function Get-LegacyResumeState {
    param([Parameter(Mandatory=$true)][string]$Cli, [Parameter(Mandatory=$true)][string]$HistoryProbe,
          [Parameter(Mandatory=$true)][string]$ExpectedUserSid)
    $state = Get-LegacyCommonState $Cli $HistoryProbe $ExpectedUserSid
    $state.MachineProfileExists = $null -ne (Open-LegacyHive 'LocalMachine').OpenSubKey($legacyProfile)
    return [pscustomobject]$state
}
