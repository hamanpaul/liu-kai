# Pure preconditions for the narrowly scoped legacy-profile recovery.
# This file never changes the registry or filesystem.

# Every expected field must be present with that exact value; an unknown ($null)
# observation never counts as the safe one.
function Test-LegacyFields($Actual, [Parameter(Mandatory=$true)][hashtable]$Expected) {
    foreach ($name in $Expected.Keys) { if ($Actual.$name -cne $Expected[$name]) { return $false } }
    return $true
}
# Checks shared by both entry points. A message replaces the specific reasons.
function Assert-LegacyContext($State, [string]$Message) {
    $reason = 'The elevated interactive user identity is not verified.'
    $verified = $State.IsElevated -eq $true -and $State.UserSid -and $State.UserSid -ceq $State.ExpectedUserSid
    foreach ($check in @('The legacy machine transaction history is not verified.',
            @{HistoryExit=0; HistoryInspection=0; LegacyHistoryInspection=0}),
        @('An interrupted legacy recovery receipt exists.',
            @{PendingFileRemoval=$false; PendingMaintenancePublication=$false}),
        @('Legacy installation files are still present.',
            @{InstallRootExists=$false; MaintenanceRootExists=$false})) {
        if (-not $verified) { break }
        $reason, $expected = $check
        $verified = Test-LegacyFields $State $expected
    }
    if (-not $verified) { throw $(if ($Message) { $Message } else { $reason }) }
}
# A leftover profile makes the CLI exit with 1 and report ERROR_REVISION_MISMATCH.
function Test-LegacyStatus($State, [bool]$Leftover) {
    $result = if ($Leftover) { 2147943706 } else { 0 }
    $State.StatusExit -eq [int]$Leftover -and
        (Test-LegacyFields $State.Status @{readback=$result; profile_registry_absence_result=$result})
}
function Test-LegacyInactive($Status) {
    Test-LegacyFields $Status @{kind='windows-installer-lifecycle'; scope='user-and-machine-com-x64'; operation=0
        cleanup=0; profile_present_result=0; profile_present=$false; all_categories_result=0; all_categories_count=0}
}
# Verifies all seven resources and returns the ownership flag of the profile,
# the only one that an orphan may still own.
function Get-LegacyProfileOwnership($Status, [string]$ProfileMessage) {
    $resources = @($Status.resources)
    if ($resources.Count -ne 7) { throw 'Unexpected registration resource count.' }
    foreach ($name in 'com_x64', 'com_x86', 'keyboard_category', 'system_tray_category', 'ui_element_category',
        'com-machine-x64', 'profile') {
        $entry = @($resources | Where-Object { $_.name -ceq $name })
        $isProfile = $name -ceq 'profile'
        if ($entry.Count -ne 1 -or -not (Test-LegacyFields $entry[0] @{read_result=0; present=$false}) -or
            (-not $isProfile -and $entry[0].lifecycle_owned -ne $false)) {
            throw $(if ($isProfile) { $ProfileMessage } else { "Unexpected registration resource: $name" })
        }
    }
    return $entry[0].lifecycle_owned
}
function Assert-LegacyProfileRecoveryPreconditions {
    param([Parameter(Mandatory=$true)]$State)
    Assert-LegacyContext $State
    if (-not (Test-LegacyInactive $State.Status) -or -not (Test-LegacyStatus $State $true)) {
        throw 'The TSF and raw-profile observations do not match the verified orphan case.'
    }
    $message = 'The profile ownership marker is not verified.'
    if ((Get-LegacyProfileOwnership $State.Status $message) -ne $true) { throw $message }
    if ($State.ProfileEnable -notin 0, 1 -or -not (Test-LegacyFields $State @{ProfileSubkeys=0; ProfileValueCount=1
        ProfileValueName='Enable'; ProfileValueKind='DWord'})) {
        throw 'The user profile leaf contains unexpected data.'
    }
    if ($State.MarkerEnabled -notin 0, 1 -or -not (Test-LegacyFields $State @{MarkerSubkeys=0; MarkerValueCount=1
        MarkerValueName='Record'; MarkerValueKind='Binary'; MarkerOwner='LiuKai-TSF-v1'
        MarkerIcon=$State.ExpectedIcon; MarkerEncodingValid=$true})) {
        throw 'The ownership marker is not the expected product record.'
    }
}

# Used only when restoring an interrupted, verified backup. Registry leaves may
# already be absent, so ownership of the snapshot and exact-value matching are
# independently verified by the receipt reader and conditional restore adapter.
function Assert-LegacyResumePreconditions {
    param([Parameter(Mandatory=$true)]$State)
    $message = 'Recovery context is not verified.'
    Assert-LegacyContext $State $message
    if ($State.MachineProfileExists -ne $false) { throw $message }
    if (-not (Test-LegacyInactive $State.Status)) { throw 'Unexpected TSF recovery state.' }
    if (-not (Test-LegacyStatus $State $false) -and -not (Test-LegacyStatus $State $true)) {
        throw 'The status report is incomplete or unexpected.'
    }
    $message = 'Unexpected profile state.'
    if ((Get-LegacyProfileOwnership $State.Status $message) -isnot [bool]) { throw $message }
}
