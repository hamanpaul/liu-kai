# Shared validation and file-restoration helpers for install and uninstall.
# Dot-source maintenance.ps1 before loading this file.

function Assert-WuGaiUninstallReport($Report, [string]$Root, [string]$Sid, [bool]$Executed) {
    Assert-WuGai (Test-WuGaiReport $Report) `
        'Uninstall preflight/registration failed. Preserve the log and transaction history.'
    $proof = $Report.package_uninstall
    Assert-WuGai ($proof.schema_version -eq 1 -and $proof.executed -eq $Executed -and
        $proof.install_root -ceq $Root -and $proof.user_sid -ceq $Sid -and
        (Test-WuGaiHashes $proof.inventory_fingerprint, $proof.manifest_sha256) -and @($proof.files).Count -gt 0 -and
        (-not $Executed -or $proof.registrations_absent -eq $true)) 'Uninstall proof mismatch.'
    return $proof
}

# -Backup reads the same inventory from a copy outside the recorded root.
function Assert-WuGaiUninstallInventory([string]$Root, $Proof, [switch]$Backup) {
    $paths = Get-WuGaiMaintenancePaths $Root
    Assert-WuGai (($Backup -or $paths.InstallRoot -ceq $Proof.install_root) -and
        (Test-Path -LiteralPath $Root -PathType Container)) 'Uninstall root changed.'
    Assert-WuGaiNoReparse $Root -Tree
    $index = Get-WuGaiInventoryIndex $Proof.files
    [string[]]$names = $Proof.files.relative_path
    [Array]::Sort($names, [StringComparer]::Ordinal)
    $image = @("liukai-uninstall-inventory-v1`n") + ($names | ForEach-Object { "$_`t$($index[$_].sha256)`n" })
    Assert-WuGai ((Get-WuGaiTextHash (-join $image)) -ceq $Proof.inventory_fingerprint) `
        'Uninstall inventory fingerprint mismatch.'
    $items = @(Get-ChildItem -LiteralPath $Root -Recurse -Force | Sort-Object PSIsContainer)
    Assert-WuGai (@($items | Where-Object { -not $_.PSIsContainer }).Count -eq $names.Count) `
        'Installed files changed; nothing will be removed.'
    foreach ($item in $items) {
        $problem = if ($item.PSIsContainer) { 'Unknown installation directory' } else { 'Installed file changed' }
        $relative = $item.FullName.Substring($Root.Length + 1).Replace('\','/')
        Assert-WuGai (Test-WuGaiInventoryItem $index $relative $item) "${problem}: $relative"
    }
}

function Assert-WuGaiAbsentReport($Report) {
    $names = 'com_x64', 'com_x86', 'profile', 'keyboard_category', 'system_tray_category',
        'ui_element_category', 'com-machine-x64'
    Assert-WuGai ((Test-WuGaiReport $Report 'profile_present_result', 'profile_registry_absence_result',
        'all_categories_result', 'all_categories_count') -and $Report.profile_present -eq $false -and
        @($Report.resources).Count -eq $names.Count) 'Independent uninstall readback failed; program files retained.'
    $absent = $Report.resources | Where-Object { $_.name -cin $names -and $_.read_result -eq 0 -and
        $_.present -eq $false -and $_.lifecycle_owned -eq $false }
    Assert-WuGai (@($absent.name | Select-Object -Unique).Count -eq $names.Count) `
        'Registration is unknown or still exists; program files retained.'
}

function Invoke-WuGaiUninstallCli([string]$Cli, [string[]]$Arguments, [string]$LogPath = '') {
    $text = & $Cli @Arguments 2>&1 | Out-String
    $code = $LASTEXITCODE
    if ($LogPath) { [IO.File]::WriteAllText($LogPath, $text) }
    Write-Verbose $text
    if ($code -ne 0) {
        [Console]::Error.WriteLine($text)
        throw 'The uninstall engine stopped. Preserve its diagnostic output and backup.'
    }
    return ($text | ConvertFrom-Json)
}

# Remove-Item deletes whole files, so its failure can be retried by restoring
# missing files from the complete, verified backup. Never replace changed files
# or follow a junction while restoring an interrupted removal.
function Restore-WuGaiUninstallFiles([string]$Root, $Proof, [string]$BackupRoot) {
    $canonical = (Get-WuGaiMaintenancePaths $Root).InstallRoot
    Assert-WuGai ($canonical -ceq $Proof.install_root) 'Restore root mismatch.'
    $saved = [IO.Path]::GetFullPath($BackupRoot)
    Assert-WuGaiUninstallInventory $saved $Proof -Backup
    Assert-WuGaiNoReparse $canonical -Tree
    if (Test-Path -LiteralPath $canonical) {
        Assert-WuGai (Test-Path -LiteralPath $canonical -PathType Container) 'Restore target is not a directory.'
        $index = Get-WuGaiInventoryIndex $Proof.files
        foreach ($item in Get-ChildItem -LiteralPath $canonical -Recurse -Force) {
            $relative = $item.FullName.Substring($canonical.Length + 1).Replace('\','/')
            Assert-WuGai (Test-WuGaiInventoryItem $index $relative $item) `
                "$(if ($item.PSIsContainer) { 'Unknown directory' } else { 'Changed file' }) blocks restore."
        }
    }
    [IO.Directory]::CreateDirectory($canonical) | Out-Null
    foreach ($row in $Proof.files) {
        $relative = $row.relative_path.Replace('/','\')
        if (-not (Test-Path -LiteralPath "$canonical\$relative")) {
            Copy-WuGaiFile "$saved\$relative" "$canonical\$relative"
        }
    }
    Assert-WuGaiUninstallInventory $canonical $Proof
}

# The receipt is placed in Program Files, rather than next to the per-user
# backup. Its protected copy binds the backup to the account, exact root, and
# immutable plan hash. Only the backup contents named by that plan are used.
function Get-WuGaiRemovalReceiptPath([string]$InstallRoot) {
    $leaf = Split-Path -Leaf (Get-WuGaiMaintenancePaths $InstallRoot).RegistryPath
    $programFiles = [Environment]::GetFolderPath('ProgramFiles')
    Assert-WuGai ([IO.Path]::IsPathRooted($programFiles)) 'Program Files path is unavailable.'
    return "$programFiles\.wugai-uninstall-file-recovery\$leaf.json"
}
function Assert-WuGaiRemovalBackup([string]$Root, [string]$Sid, [string]$Backup, [string]$PlanHash) {
    Assert-WuGai (Test-WuGaiHashes $PlanHash) 'Invalid removal plan identity.'
    $base = [IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA 'LiuKai\uninstall-backups')).TrimEnd('\')
    $full = [IO.Path]::GetFullPath($Backup).TrimEnd('\')
    Assert-WuGai ($full -ceq $Backup.TrimEnd('\') -and
        (Split-Path -Parent $full).Equals($base, 'OrdinalIgnoreCase') -and
        (Split-Path -Leaf $full) -cmatch '^[0-9]{8}T[0-9]{6}Z-[0-9a-f]{32}$') 'Invalid uninstall backup location.'
    Assert-WuGaiNoReparse $full -Tree
    Assert-WuGai ((Get-WuGaiHash "$full\plan.json") -ceq $PlanHash) 'Uninstall backup plan changed.'
    $proof = Assert-WuGaiUninstallReport (Read-WuGaiJson "$full\plan.json") $Root $Sid $false
    Assert-WuGaiUninstallInventory "$full\package" $proof -Backup
    return [pscustomobject]@{Backup=$full; Proof=$proof}
}
function Write-WuGaiRemovalReceipt([string]$Root, [string]$Sid, [string]$Backup, $AppsEntry, $Maintenance,
                                  [string]$ExpectedPlanHash, [string]$ExpectedMaintenanceManifestHash = '') {
    $paths = Get-WuGaiOwnPaths $Root $Sid
    $saved = Assert-WuGaiRemovalBackup $paths.InstallRoot $Sid $Backup $ExpectedPlanHash
    $entry = ConvertTo-WuGaiEntry $AppsEntry
    Assert-WuGaiAppsEntry $paths $entry
    $image = $null
    if ($null -ne $Maintenance) {
        $image = Get-WuGaiMaintenanceImage $paths "$($saved.Backup)\maintenance"
        Assert-WuGai ($image.Record.version -ceq $Maintenance.version -and
            (Test-WuGaiRecordedImage $image $Maintenance.setup_sha256 $ExpectedMaintenanceManifestHash)) `
            'Maintenance backup differs from the owned uninstaller.'
        Assert-WuGai (-not $entry -or $entry.DisplayVersion -ceq $image.Record.version) `
            'Uninstall entry version differs from its backup.'
    } else {
        Assert-WuGai ($null -eq $entry -and -not $ExpectedMaintenanceManifestHash) `
            'Uninstall entry has no maintenance backup.'
    }
    $receipt = [ordered]@{format='wugai-uninstall-file-recovery-v1'; owner=$script:WuGaiOwner;
        install_root=$paths.InstallRoot; user_sid=$Sid; backup=$saved.Backup; plan_sha256=$ExpectedPlanHash;
        maintenance_present=($null -ne $image); maintenance_setup_sha256=[string]$image.SetupHash;
        maintenance_manifest_sha256=[string]$image.ManifestHash; apps_entry=$entry}
    $receiptPath = Get-WuGaiRemovalReceiptPath $paths.InstallRoot
    Assert-WuGaiNoReparse $receiptPath
    [IO.Directory]::CreateDirectory((Split-Path -Parent $receiptPath)) | Out-Null
    # A crash while serializing must not leave a partial final receipt. The
    # temporary file is flushed and then renamed within the protected folder;
    # deletion of installed files starts only after the rename succeeds.
    $temporary = "$receiptPath.pending-$([Guid]::NewGuid().ToString('N'))"
    try {
        Write-WuGaiPublicationReceipt $temporary $receipt
        [IO.File]::Move($temporary, $receiptPath)
    } finally {
        Assert-WuGaiNoReparse $temporary
        [IO.File]::Delete($temporary)
    }
    return [pscustomobject]@{Path=$receiptPath; Hash=(Get-WuGaiHash $receiptPath)}
}
function Remove-WuGaiRemovalReceipt([string]$Root, [string]$ExpectedHash) {
    $path = Get-WuGaiRemovalReceiptPath $Root
    Assert-WuGaiNoReparse $path
    Assert-WuGai ((Get-WuGaiHash $path) -ceq $ExpectedHash) 'Removal recovery receipt changed.'
    [IO.File]::Delete($path)
    Assert-WuGai (-not (Test-Path -LiteralPath $path)) 'Removal recovery receipt could not be removed.'
}
function Recover-WuGaiInterruptedFileRemoval([string]$InstallRoot, [string]$ExpectedUserSid, [string]$Cli) {
    $paths = Get-WuGaiOwnPaths $InstallRoot $ExpectedUserSid
    $root = $paths.InstallRoot
    $receiptPath = Get-WuGaiRemovalReceiptPath $root
    if (-not (Test-Path -LiteralPath $receiptPath)) { return }
    Assert-WuGaiNoReparse $receiptPath
    $receiptHash = Get-WuGaiHash $receiptPath
    $receipt = Read-WuGaiJson $receiptPath
    Assert-WuGai ((Test-WuGaiRecord $receipt 'wugai-uninstall-file-recovery-v1' $paths) -and
        $receipt.maintenance_present -is [bool]) 'Invalid removal recovery receipt.'
    $saved = Assert-WuGaiRemovalBackup $root $ExpectedUserSid $receipt.backup $receipt.plan_sha256
    $entry = ConvertTo-WuGaiEntry $receipt.apps_entry
    Assert-WuGaiAppsEntry $paths $entry
    $maintenanceBackup = "$($saved.Backup)\maintenance"
    $hashes = $receipt.maintenance_setup_sha256, $receipt.maintenance_manifest_sha256
    if ($receipt.maintenance_present) {
        Assert-WuGai (Test-WuGaiHashes $hashes) 'Invalid maintenance backup identity.'
        $image = Get-WuGaiMaintenanceImage $paths $maintenanceBackup
        Assert-WuGai (Test-WuGaiRecordedImage $image @hashes) 'Maintenance backup changed.'
        Assert-WuGai (-not $entry -or $entry.DisplayVersion -ceq $image.Record.version) `
            'Uninstall entry version changed.'
        Assert-WuGaiEntryTransition (Read-WuGaiAppsEntry $paths) $entry $null
        $current = Get-WuGaiMaintenanceSubset $paths $paths.MaintenanceRoot
        Assert-WuGai (-not $current -or (Test-WuGaiRecordedImage $current @hashes)) `
            'Changed maintenance files block recovery.'
    } else {
        Assert-WuGai ($null -eq $entry -and -not $hashes[0] -and -not $hashes[1]) `
            'Unexpected maintenance backup identity.'
        Assert-WuGai (-not (Test-Path -LiteralPath $paths.MaintenanceRoot) -and
            $null -eq (Read-WuGaiAppsEntry $paths)) 'Unexpected maintenance data blocks recovery.'
    }
    # Hold read-only handles so the per-user backup cannot be replaced between
    # verification and elevated restoration. Revalidate after acquiring every
    # handle; a pre-existing writer or a changed file stops recovery.
    $held = [Collections.Generic.List[IO.FileStream]]::new()
    try {
        $files = @('plan.json') + ($saved.Proof.files.relative_path | ForEach-Object { "package\$_" })
        if ($receipt.maintenance_present) {
            $files += $script:WuGaiMaintenanceFiles | ForEach-Object { "maintenance\$_" }
        }
        foreach ($name in $files) {
            $file = Join-Path $saved.Backup $name.Replace('/','\')
            Assert-WuGaiNoReparse $file
            $held.Add([IO.File]::Open($file, 'Open', 'Read', 'Read'))
        }
        $saved = Assert-WuGaiRemovalBackup $root $ExpectedUserSid $receipt.backup $receipt.plan_sha256
        if ($receipt.maintenance_present) {
            Assert-WuGai (Test-WuGaiRecordedImage (Get-WuGaiMaintenanceImage $paths $maintenanceBackup) @hashes) `
                'Maintenance backup changed.'
        }
        Assert-WuGai ((Get-WuGaiHash $receiptPath) -ceq $receiptHash) 'Removal recovery receipt changed.'
        Assert-WuGaiAbsentReport (Invoke-WuGaiUninstallCli $Cli @('--status', '--machine-com-x64'))
        Restore-WuGaiUninstallFiles $root $saved.Proof "$($saved.Backup)\package"
        if ($receipt.maintenance_present) {
            Restore-WuGaiMaintenanceBackup $root $ExpectedUserSid $maintenanceBackup $entry
        }
        Assert-WuGaiUninstallInventory $root $saved.Proof
        Remove-WuGaiRemovalReceipt $root $receiptHash
    } finally {
        foreach ($handle in $held) { $handle.Dispose() }
    }
}
