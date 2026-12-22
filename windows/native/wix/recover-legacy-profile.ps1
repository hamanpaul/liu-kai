param(
    [Parameter(Mandatory=$true)][string]$Cli,
    [Parameter(Mandatory=$true)][string]$CliSha256,
    [Parameter(Mandatory=$true)][string]$HistoryProbe,
    [Parameter(Mandatory=$true)][string]$HistorySha256,
    [Parameter(Mandatory=$true)][string]$ExpectedUserSid,
    [switch]$Execute,
    [string]$ResumeReceipt = '',
    [string]$PreparedVersion = '',
    [string]$PreparedManifestSha256 = '',
    [string]$PreparedExtraHashes = ''
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\legacy-prepared-root.ps1"
. "$PSScriptRoot\legacy-recovery-policy.ps1"
. "$PSScriptRoot\legacy-recovery-observe.ps1"
. "$PSScriptRoot\legacy-recovery-transaction.ps1"
. "$PSScriptRoot\legacy-recovery-adapter.ps1"
foreach ($probe in @($Cli, $CliSha256), @($HistoryProbe, $HistorySha256)) {
    $path, $hash = $probe
    if ($hash -cnotmatch '^[0-9a-f]{64}$' -or -not (Test-Path -LiteralPath $path -PathType Leaf) -or
        (Get-LegacyFileHash $path) -cne $hash) {
        throw 'A required diagnostic executable failed integrity verification.'
    }
}
$proof = $null
if ($PreparedVersion -or $PreparedManifestSha256 -or $PreparedExtraHashes) {
    if (-not $PreparedVersion -or -not $PreparedManifestSha256 -or -not $PreparedExtraHashes) {
        throw 'Prepared MSI proof is incomplete.'
    }
    $root = [IO.Path]::GetFullPath("$env:ProgramFiles\LiuKai")
    $proof = @{Root=$root; Version=$PreparedVersion; ManifestSha256=$PreparedManifestSha256
        ExtraHashes=ConvertFrom-PreparedMsiExtraHashes $PreparedExtraHashes}
    if (-not [IO.Path]::GetFullPath($Cli).Equals("$root\LiuKaiInstaller.exe", 'OrdinalIgnoreCase') -or
        -not [IO.Path]::GetFullPath($HistoryProbe).Equals("$root\support\legacy-history-probe.exe",
            'OrdinalIgnoreCase') -or
        $proof.ExtraHashes['support/legacy-history-probe.exe'] -cne $HistorySha256) {
        throw 'Prepared MSI helper identity mismatch.'
    }
}
$tools = @{Cli=$Cli; HistoryProbe=$HistoryProbe; ExpectedUserSid=$ExpectedUserSid}
# The running MSI has already written its own verified files to the install root;
# only then does an existing root not count as a legacy installation.
$adoptPreparedRoot = { param($State)
    if ($proof) {
        Assert-PreparedMsiRoot @proof | Out-Null
        $State.InstallRootExists = $false
    }
    return $State
}.GetNewClosure()
$observer = { & $adoptPreparedRoot (Get-LegacyRecoveryState @tools) }.GetNewClosure()
if ($ResumeReceipt) {
    if (-not $Execute) { throw 'Explicit execution is required to restore a receipt.' }
} else {
    $initial = & $observer
    Assert-LegacyProfileRecoveryPreconditions $initial
    if (-not $Execute) {
        [pscustomobject]@{kind='liukai-legacy-recovery-plan'; user_sid=$initial.UserSid
            verified_preconditions=$true; executed=$false} | ConvertTo-Json
        exit 0
    }
}
$locks = New-Object 'System.Collections.Generic.List[System.Threading.Mutex]'
try {
    foreach ($name in 'Global\WuGai-ReleaseLifecycle-v1', 'Global\LiuKai-7254A21F-ProfileDisplayMetadata') {
        $mutex = New-Object Threading.Mutex($false, $name)
        try {
            if (-not $mutex.WaitOne(0)) { throw 'A related lifecycle operation is running.' }
        } catch [Threading.AbandonedMutexException] {
            $mutex.Dispose()
            throw 'A prior lifecycle operation was interrupted; preserve its evidence.'
        }
        $locks.Add($mutex)
    }
    $backup = [IO.Path]::GetFullPath($env:LOCALAPPDATA)
    $chainMessages = 'Expected a directory.', 'Directory path contains a reparse point.'
    Assert-LegacyDirectoryChain $backup @chainMessages
    foreach ($name in 'LiuKai', 'legacy-recovery-backups') {
        $backup = Join-Path $backup $name
        if (-not (Test-Path -LiteralPath $backup)) { [IO.Directory]::CreateDirectory($backup) | Out-Null }
        Assert-LegacyDirectoryChain $backup @chainMessages
    }
    $hkcu = Open-LegacyHive 'CurrentUser'
    $profileParent = $hkcu.OpenSubKey($legacyProfileParent, $true)
    $markerParent = $hkcu.OpenSubKey($legacyMarkerParent, $true)
    if ($null -eq $profileParent -or $null -eq $markerParent) {
        throw 'Verified registry parent is unavailable.'
    }
    $postcheck = {
        $report = & $Cli '--status' '--machine-com-x64' 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) { return $false }
        $report = $report | ConvertFrom-Json
        if (-not (Test-LegacyFields $report @{kind='windows-installer-lifecycle'; readback=0
            scope='user-and-machine-com-x64'; profile_registry_absence_result=0; profile_present=$false
            all_categories_result=0; all_categories_count=0}) -or @($report.resources).Count -ne 7) { return $false }
        $absent = @{read_result=0; present=$false; lifecycle_owned=$false}
        foreach ($item in $report.resources) { if (-not (Test-LegacyFields $item $absent)) { return $false } }
        $history = & $HistoryProbe 2>&1 | Out-String
        return $LASTEXITCODE -eq 0 -and (Test-LegacyFields ($history | ConvertFrom-Json) `
            @{kind='liukai-history-preflight-v1'; machine_history=0; legacy_history=0})
    }.GetNewClosure()
    $resumeScope = { param($Document)
        Assert-LegacyResumePreconditions (& $adoptPreparedRoot (Get-LegacyResumeState @tools))
        return Test-LegacyFields $Document.Snapshot @{UserSid=$ExpectedUserSid; ExpectedUserSid=$ExpectedUserSid}
    }.GetNewClosure()
    $store = New-LegacyRecoveryStore -ProfileParent $profileParent -MarkerParent $markerParent -BackupRoot $backup `
        -Observer $observer -Postcheck $postcheck -ResumeScope $resumeScope
    $pending = @(Get-LegacyRecoveryPendingReceipts -Root $backup -Store $store)
    if ($ResumeReceipt) {
        $requested = [IO.Path]::GetFullPath($ResumeReceipt)
        $selected = @($pending | Where-Object { $_.Path.Equals($requested, 'OrdinalIgnoreCase') })
        if ($selected.Count -ne 1) {
            throw 'The requested receipt is not a verified pending backup in the recovery directory.'
        }
        $result = Resume-LegacyRecoveryTransaction $store $selected[0]
        [pscustomobject]@{kind='liukai-legacy-recovery-resume'; user_sid=$ExpectedUserSid; result=$result
            backup=$selected[0].Path} | ConvertTo-Json
    } else {
        if ($pending.Count -ne 0) {
            throw 'An interrupted recovery requires explicit restoration before another cleanup.'
        }
        $receipt = Invoke-LegacyRecoveryTransaction $store
        [pscustomobject]@{kind='liukai-legacy-recovery'; user_sid=$ExpectedUserSid; complete=$true
            backup=$receipt.Path; sha256=$receipt.Sha256} | ConvertTo-Json
    }
} finally {
    $locks.Reverse()
    foreach ($mutex in $locks) {
        $mutex.ReleaseMutex()
        $mutex.Dispose()
    }
}
