# Concrete storage adapter for the recovery coordinator. The application that
# constructs it must first validate paths and acquire BOTH product locks.
# The observer and postcheck must execute in the initiating user's environment.
. "$PSScriptRoot\legacy-recovery-backup.ps1"
. "$PSScriptRoot\legacy-recovery-registry.ps1"
function Get-LegacyStateFingerprint($State) { Get-LegacyTextHash ($State | ConvertTo-Json -Depth 20 -Compress) }
function Write-LegacyRecoveryOutcome($Receipt, [string]$Outcome) {
    if (-not (Test-LegacyRecoveryBackup $Receipt)) { throw 'Backup verification failed before outcome.' }
    $path = "$($Receipt.Path).$Outcome"
    Write-LegacyDurableFile $path "$($Receipt.Sha256)`n"
    if ([IO.File]::ReadAllText($path).Trim() -cne $Receipt.Sha256) { throw 'Outcome readback failed.' }
}
function New-LegacyRecoveryStore {
    param([Parameter(Mandatory=$true)]$ProfileParent, [Parameter(Mandatory=$true)]$MarkerParent,
          [Parameter(Mandatory=$true)][string]$BackupRoot, [Parameter(Mandatory=$true)][scriptblock]$Observer,
          [Parameter(Mandatory=$true)][scriptblock]$Postcheck,
          [scriptblock]$ResumeScope = { $false })
    # The two registry leaves of a snapshot, as arguments of the leaf functions.
    $profileLeaf = { param($Snapshot)
        @{Parent=$ProfileParent; Leaf='{7254A21F-6EB1-4217-A42C-C27301175D90}'; ValueName='Enable'; Kind='DWord'
            Value=[int]$Snapshot.ProfileEnable}
    }.GetNewClosure()
    $markerLeaf = { param($Snapshot)
        @{Parent=$MarkerParent; Leaf='Profile'; ValueName='Record'; Kind='Binary'
            Value=[Convert]::FromBase64String($Snapshot.MarkerBytes)}
    }.GetNewClosure()
    $bothAre = { param($Snapshot, $State)
        foreach ($leaf in (& $profileLeaf $Snapshot), (& $markerLeaf $Snapshot)) {
            if ((Test-LegacyRegistryLeaf @leaf) -cne $State) { return $false }
        }
        return $true
    }.GetNewClosure()
    return @{
        ReadState = $Observer
        Fingerprint = { param($s) Get-LegacyStateFingerprint $s }
        SaveDurableBackup = { param($s, $fp)
            New-LegacyRecoveryBackup -Root $BackupRoot -Snapshot $s -Fingerprint $fp
        }.GetNewClosure()
        VerifyBackup = { param($r, $fp) (Test-LegacyRecoveryBackup $r) -and $r.Fingerprint -ceq $fp }
        RemoveProfileIfUnchanged = { param($s)
            $leaf = & $profileLeaf $s
            Remove-LegacyRegistryLeafIfUnchanged @leaf
        }.GetNewClosure()
        RemoveMarkerIfUnchanged = { param($s)
            $leaf = & $markerLeaf $s
            Remove-LegacyRegistryLeafIfUnchanged @leaf
        }.GetNewClosure()
        VerifyAbsent = { param($s) (& $bothAre $s 'absent') -and (& $Postcheck) }.GetNewClosure()
        MarkComplete = { param($r) Write-LegacyRecoveryOutcome $r 'complete' }
        RestoreIfUnchanged = { param($r)
            if (-not (Test-LegacyRecoveryBackup $r)) { throw 'Cannot restore an unverified backup.' }
            $snapshot = (Read-LegacyJson $r.Path).snapshot
            foreach ($leaf in (& $profileLeaf $snapshot), (& $markerLeaf $snapshot)) {
                Restore-LegacyRegistryLeafIfUnchanged @leaf
            }
        }.GetNewClosure()
        VerifyRestored = { param($r)
            (Test-LegacyRecoveryBackup $r) -and (& $bothAre (Read-LegacyJson $r.Path).snapshot 'matches') -and
                (Get-LegacyStateFingerprint (& $Observer)) -ceq $r.Fingerprint
        }.GetNewClosure()
        MarkRestored = { param($r) Write-LegacyRecoveryOutcome $r 'restored' }
        ReadReceipt = { param($r)
            if (-not (Test-LegacyRecoveryBackup $r)) { throw 'Unverified receipt.' }
            $snapshot = (Read-LegacyJson $r.Path).snapshot
            Assert-LegacyProfileRecoveryPreconditions $snapshot
            if ((Get-LegacyStateFingerprint $snapshot) -cne $r.Fingerprint) {
                throw 'Recovery snapshot fingerprint mismatch.'
            }
            $state = 'prepared'
            $outcomes = @('complete', 'restored' | Where-Object { Test-Path -LiteralPath "$($r.Path).$_" })
            if ($outcomes.Count -gt 1) { throw 'Conflicting recovery outcome files.' }
            if ($outcomes) {
                $state = $outcomes[0]
                $path = "$($r.Path).$state"
                if (-not (Test-LegacyPlainItem $path $false) -or
                    [IO.File]::ReadAllText($path).Trim() -cne $r.Sha256) { throw 'Invalid recovery outcome file.' }
            }
            [pscustomobject]@{State=$state; Fingerprint=$r.Fingerprint; Snapshot=$snapshot}
        }
        VerifyRecoveryScope = $ResumeScope
    }
}

# Enumerate a dedicated, trusted receipt folder. A prepared record indicates a
# possible interruption and must be resolved before a new mutation begins.
function Get-LegacyRecoveryPendingReceipts {
    param([Parameter(Mandatory=$true)][string]$Root, [Parameter(Mandatory=$true)]$Store)
    $files = @(Get-ChildItem -LiteralPath $Root -Force)
    foreach ($file in $files) {
        if (-not (Test-LegacyPlainItem $file.FullName $false)) { throw 'Unexpected recovery evidence type.' }
    }
    $known = @()
    foreach ($file in $files) {
        if ($file.Name -cnotmatch '^[0-9a-f]{32}-([0-9a-f]{64})\.json$') { continue }
        $receipt = [pscustomobject]@{Path=$file.FullName; Sha256=$Matches[1]
            Fingerprint=(Read-LegacyJson $file.FullName).fingerprint}
        $document = & $Store.ReadReceipt $receipt
        $known += $file.Name, "$($file.Name).complete", "$($file.Name).restored"
        if ($document.State -ceq 'prepared') { $receipt }
    }
    foreach ($file in $files) {
        if ($file.Name -notin $known) { throw "Unexpected recovery evidence: $($file.Name)" }
    }
}
