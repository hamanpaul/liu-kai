# Shared, side-effect-free definitions for publishing and removing the uninstall entry.
$script:WuGaiOwner = 'LiuKai-TSF-v1'
$script:WuGaiMaintenanceFiles = 'Uninstall.exe', 'maintenance.json'
$script:WuGaiVersionPattern = '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$'
function Assert-WuGai([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
function Get-WuGaiHash([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-WuGaiTextHash([string]$Text) {
    $stream = [IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes($Text))
    (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Test-WuGaiHashes([object[]]$Values) {
    @($Values | Where-Object { $_ -cnotmatch '^[0-9a-f]{64}$' }).Count -eq 0
}
function Read-WuGaiJson([string]$Path) { Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json }
function Test-WuGaiInside([string]$Path, [string]$Root) { "$Path\".StartsWith("$Root\", 'OrdinalIgnoreCase') }
function Get-WuGaiCurrentSid { [Security.Principal.WindowsIdentity]::GetCurrent().User.Value }
function Assert-WuGaiPlainItem($Item, [switch]$Tree) {
    Assert-WuGai (-not ($Item.Attributes -band 'ReparsePoint')) "Reparse point is not supported: $($Item.FullName)"
    if (-not $Tree -or -not $Item.PSIsContainer) { return }
    foreach ($child in Get-ChildItem -LiteralPath $Item.FullName -Force) { Assert-WuGaiPlainItem $child -Tree }
}
function Assert-WuGaiNoReparse([string]$Path, [switch]$Tree) {
    $full = [IO.Path]::GetFullPath($Path)
    for ($cursor = $full; $cursor; $cursor = [IO.Path]::GetDirectoryName($cursor)) {
        if (Test-Path -LiteralPath $cursor) { Assert-WuGaiPlainItem (Get-Item -LiteralPath $cursor -Force) }
    }
    if ($Tree -and (Test-Path -LiteralPath $full)) { Assert-WuGaiPlainItem (Get-Item -LiteralPath $full -Force) -Tree }
}
function Get-WuGaiMaintenancePaths([string]$InstallRoot, [string]$UserSid) {
    Assert-WuGai ([IO.Path]::IsPathRooted($InstallRoot)) 'An absolute installation root is required.'
    $root = [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\')
    Assert-WuGai ($root -ceq $InstallRoot.TrimEnd('\') -and $root -ne [IO.Path]::GetPathRoot($root).TrimEnd('\') -and
        $root -notmatch '[\x00-\x1f"]') 'Invalid installation root.'
    Assert-WuGaiNoReparse $root
    $key = Get-WuGaiTextHash $root.ToLowerInvariant()
    $maintenance = "$root.maintenance"
    [pscustomobject]@{UserSid=$UserSid; InstallRoot=$root; MaintenanceRoot=$maintenance;
        Executable="$maintenance\Uninstall.exe"; Receipt="$maintenance.publish.json";
        RegistryPath="Software\Microsoft\Windows\CurrentVersion\Uninstall\WuGai-$key";
        Parent=(Split-Path -Parent $maintenance); Leaf=(Split-Path -Leaf $maintenance)}
}
function Get-WuGaiOwnPaths([string]$InstallRoot, [string]$ExpectedUserSid) {
    Assert-WuGai ((Get-WuGaiCurrentSid) -ceq $ExpectedUserSid) 'Windows account changed.'
    Get-WuGaiMaintenancePaths $InstallRoot $ExpectedUserSid
}
function New-WuGaiSibling($Paths, [string]$Kind) {
    "$($Paths.MaintenanceRoot).$Kind-$([Guid]::NewGuid().ToString('N'))"
}
# $Action reads $base from this scope.
function Use-WuGaiAppsRegistry([scriptblock]$Action) {
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser', 'Registry64')
    try { & $Action } finally { $base.Dispose() }
}
function Read-WuGaiAppsEntry($Paths) {
    Use-WuGaiAppsRegistry {
        $key = $base.OpenSubKey($Paths.RegistryPath, $false)
        if (-not $key) { return $null }
        try {
            Assert-WuGai ($key.SubKeyCount -eq 0 -and $key.ValueCount -le 32) 'Unexpected uninstall registry contents.'
            $entry = @{}
            foreach ($name in $key.GetValueNames()) {
                $entry[$name] = $key.GetValue($name, $null, 'DoNotExpandEnvironmentNames')
            }
            return $entry
        } finally { $key.Dispose() }
    }
}
function Write-WuGaiAppsEntry($Paths, $Entry) {
    Use-WuGaiAppsRegistry {
        $key = $base.CreateSubKey($Paths.RegistryPath)
        try {
            foreach ($name in $Entry.Keys) {
                $key.SetValue($name, $Entry[$name], $(if ($Entry[$name] -is [int]) { 'DWord' } else { 'String' }))
            }
        } finally { $key.Dispose() }
    }
}
function Remove-WuGaiAppsEntry($Paths) {
    Use-WuGaiAppsRegistry { $base.DeleteSubKeyTree($Paths.RegistryPath, $false) }
}
function Get-WuGaiUninstallCommand($Paths) {
    "`"$($Paths.Executable)`" --uninstall --install-root `"$($Paths.InstallRoot)`" --expected-sid $($Paths.UserSid)"
}
function Assert-WuGaiAppsEntry($Paths, $Entry) {
    Assert-WuGai ($null -eq $Entry -or ($Entry.WuGaiOwner -ceq $script:WuGaiOwner -and
        $Entry.WuGaiUserSid -ceq $Paths.UserSid -and $Entry.InstallLocation -ceq $Paths.InstallRoot -and
        $Entry.UninstallString -ceq (Get-WuGaiUninstallCommand $Paths))) `
        'Uninstall entry belongs to another installation or has changed.'
}
function Test-WuGaiRecord($Record, [string]$Format, $Paths) {
    $Record.format -ceq $Format -and $Record.owner -ceq $script:WuGaiOwner -and
        $Record.user_sid -ceq $Paths.UserSid -and $Record.install_root -ceq $Paths.InstallRoot
}
function Test-WuGaiMaintenanceFile($File) {
    -not $File.PSIsContainer -and $File.Name -cin $script:WuGaiMaintenanceFiles
}
# $Messages: not a directory, unexpected contents, wrong identity. An absent
# hash means that a -Partial directory lacks that file.
function Read-WuGaiMaintenanceDirectory($Paths, [string]$Directory, [string[]]$Messages,
                                        [switch]$Optional, [switch]$Partial) {
    Assert-WuGaiNoReparse $Directory -Tree
    if ($Optional -and -not (Test-Path -LiteralPath $Directory)) { return $null }
    Assert-WuGai (Test-Path -LiteralPath $Directory -PathType Container) $Messages[0]
    $hashes = @{}
    foreach ($file in Get-ChildItem -LiteralPath $Directory -Force) {
        Assert-WuGai (Test-WuGaiMaintenanceFile $file) $Messages[1]
        $hashes[$file.Name] = Get-WuGaiHash $file.FullName
    }
    $setupHash = $hashes['Uninstall.exe']
    $complete = $hashes.Count -eq 2
    Assert-WuGai ($complete -or $Partial) $Messages[1]
    $record = $null
    if ($complete) {
        $record = Read-WuGaiJson (Join-Path $Directory 'maintenance.json')
        Assert-WuGai ((Test-WuGaiRecord $record 'wugai-uninstaller-v1' $Paths) -and
            $record.maintenance_root -ceq $Paths.MaintenanceRoot -and
            $record.version -match $script:WuGaiVersionPattern -and $setupHash -ceq $record.setup_sha256) $Messages[2]
    }
    [pscustomobject]@{Record=$record; Complete=$complete; SetupHash=$setupHash;
        ManifestHash=$hashes['maintenance.json']}
}
function Read-WuGaiMaintenance([string]$InstallRoot, [string]$ExpectedUserSid) {
    $paths = Get-WuGaiMaintenancePaths $InstallRoot $ExpectedUserSid
    Assert-WuGai ($ExpectedUserSid -match '^S-1-\d+(?:-\d+)+$') 'Invalid expected Windows account.'
    (Read-WuGaiMaintenanceDirectory $paths $paths.MaintenanceRoot -Optional -Messages `
        'Maintenance path is not a directory.', 'Unknown maintenance files; retained.',
        'Maintenance ownership or hash mismatch.').Record
}
function Get-WuGaiMaintenanceImage($Paths, [string]$Directory) {
    Read-WuGaiMaintenanceDirectory $Paths $Directory 'Maintenance backup is missing.',
        'Unknown or incomplete maintenance backup.', 'Maintenance backup ownership or hash mismatch.'
}
function Get-WuGaiMaintenanceSubset($Paths, [string]$Directory) {
    Read-WuGaiMaintenanceDirectory $Paths $Directory -Optional -Partial -Messages `
        'Maintenance transaction path is not a directory.', 'Unknown maintenance transaction contents; retained.',
        'Maintenance backup ownership or hash mismatch.'
}
function Test-WuGaiRecordedImage($Image, [string]$SetupHash, [string]$ManifestHash) {
    $null -ne $Image -and $Image.SetupHash -cin $null, $SetupHash -and $Image.ManifestHash -cin $null, $ManifestHash
}
function Remove-WuGaiCreatedTree([string]$Path, [string]$ExpectedParent, [string]$ExpectedLeaf) {
    $absolute = [IO.Path]::GetFullPath($Path)
    Assert-WuGai ((Split-Path -Parent $absolute) -ceq $ExpectedParent -and
        (Split-Path -Leaf $absolute) -ceq $ExpectedLeaf) 'Unsafe maintenance cleanup target.'
    Assert-WuGaiNoReparse $absolute -Tree
    if (Test-Path -LiteralPath $absolute) { Remove-Item -LiteralPath $absolute -Recurse -Force }
}
function ConvertTo-WuGaiEntry($Entry) {
    if ($null -eq $Entry) { return $null }
    $live = $Entry -is [Collections.IDictionary]
    $result = @{}
    foreach ($item in $(if ($live) { $Entry.GetEnumerator() } else { $Entry.PSObject.Properties })) {
        $value = $item.Value
        # PowerShell 7 deserializes JSON integers as Int64. Publication
        # records were validated as DWORDs before serialization; restore
        # their Int32 representation without accepting QWORDs read from the
        # live registry.
        if ($value -is [long] -and -not $live) { $value = $value -as [int] }
        Assert-WuGai ($value -is [string] -or $value -is [int]) 'Unsupported uninstall registry value type.'
        $result[$item.Name] = $value
    }
    return $result
}
function Test-WuGaiEntryValue($Entry, [string]$Name, $Value) {
    $null -ne $Entry -and $Entry.ContainsKey($Name) -and $Entry[$Name].GetType() -eq $Value.GetType() -and
        $Entry[$Name] -ceq $Value
}
function Test-WuGaiEntriesEqual($Left, $Right) {
    $a = ConvertTo-WuGaiEntry $Left
    $b = ConvertTo-WuGaiEntry $Right
    if ($null -eq $a -or $null -eq $b) { return $null -eq $a -and $null -eq $b }
    $a.Count -eq $b.Count -and @($a.Keys | Where-Object { -not (Test-WuGaiEntryValue $b $_ $a[$_]) }).Count -eq 0
}
function Assert-WuGaiEntryTransition($Current, $Before, $After) {
    $currentEntry, $beforeEntry, $afterEntry = $Current, $Before, $After | ForEach-Object { ConvertTo-WuGaiEntry $_ }
    if ($null -eq $currentEntry) { return }
    foreach ($name in $currentEntry.Keys) {
        Assert-WuGai ((Test-WuGaiEntryValue $beforeEntry $name $currentEntry[$name]) -or
            (Test-WuGaiEntryValue $afterEntry $name $currentEntry[$name])) `
            'Uninstall registry changed outside the recorded transaction; retained.'
    }
}
# Replaces $Current by $Entry; either may be absent.
function Reset-WuGaiAppsEntry($Paths, $Current, $Entry, [string]$Message) {
    if ($null -ne $Current) { Remove-WuGaiAppsEntry $Paths }
    if ($Entry) { Write-WuGaiAppsEntry $Paths $Entry }
    Assert-WuGai (Test-WuGaiEntriesEqual (Read-WuGaiAppsEntry $Paths) $Entry) $Message
}
# Returns the owned maintenance record and its live uninstall entry.
function Read-WuGaiPublication($Paths) {
    $record = Read-WuGaiMaintenance $Paths.InstallRoot $Paths.UserSid
    $entry = Read-WuGaiAppsEntry $Paths
    Assert-WuGaiAppsEntry $Paths $entry
    Assert-WuGai (-not $entry -or $null -ne $record) 'Uninstall entry has no owned maintenance files.'
    return $record, $entry
}
function Copy-WuGaiMaintenanceFiles([string]$From, [string]$To) {
    foreach ($name in $script:WuGaiMaintenanceFiles) {
        if (-not (Test-Path -LiteralPath "$To\$name")) { Copy-WuGaiFile "$From\$name" "$To\$name" }
    }
}
# Lifecycle CLI report whose results, and any further named fields, are all zero.
function Test-WuGaiReport($Report, [string[]]$ZeroFields = @()) {
    $Report.kind -ceq 'windows-installer-lifecycle' -and
        @('operation', 'cleanup', 'readback' + $ZeroFields | Where-Object { $Report.$_ -ne 0 }).Count -eq 0
}
# Rows by relative path, and every parent directory of theirs under a trailing slash.
function Get-WuGaiInventoryIndex($Files) {
    $index = @{}
    foreach ($row in $Files) {
        $path = [string]$row.relative_path
        Assert-WuGai ($path -match '^(?!/)(?!.*(\.\.|//|/$))[A-Za-z0-9._/-]+$' -and (Test-WuGaiHashes $row.sha256) -and
            $row.bytes -ge 0 -and -not $index.ContainsKey($path)) 'Invalid uninstall inventory.'
        $index[$path] = $row
        while ($path.Contains('/')) {
            $path = $path.Substring(0, $path.LastIndexOf('/'))
            $index["$path/"] = $true
        }
    }
    return $index
}
function Test-WuGaiInventoryItem($Index, [string]$Relative, $Item) {
    if ($Item.PSIsContainer) { return $Index.ContainsKey("$Relative/") }
    $row = $Index[$Relative]
    $null -ne $row -and $Item.Length -eq $row.bytes -and (Get-WuGaiHash $Item.FullName) -ceq $row.sha256
}
function Copy-WuGaiFile([string]$From, [string]$To) {
    [IO.Directory]::CreateDirectory((Split-Path -Parent $To)) | Out-Null
    Copy-Item -LiteralPath $From -Destination $To
}
function Restore-WuGaiMaintenanceBackup([string]$InstallRoot, [string]$ExpectedUserSid,
                                        [string]$BackupRoot, $AppsEntry) {
    $paths = Get-WuGaiOwnPaths $InstallRoot $ExpectedUserSid
    $target = $paths.MaintenanceRoot
    $backup = [IO.Path]::GetFullPath($BackupRoot).TrimEnd('\')
    Assert-WuGai (-not (Test-WuGaiInside $backup $target) -and -not (Test-WuGaiInside $target $backup)) `
        'Maintenance backup overlaps its restore destination.'
    $image = Get-WuGaiMaintenanceImage $paths $backup
    $entry = ConvertTo-WuGaiEntry $AppsEntry
    Assert-WuGaiAppsEntry $paths $entry
    Assert-WuGai (-not $entry -or $entry.DisplayVersion -ceq $image.Record.version) `
        'Maintenance backup version and uninstall entry differ.'
    $changed = 'Changed maintenance files cannot be overwritten during recovery.'
    $existing = Read-WuGaiMaintenanceDirectory $paths $target -Optional -Partial -Messages `
        'Maintenance restore destination is not a directory.', $changed, $changed
    $hashes = $image.SetupHash, $image.ManifestHash
    Assert-WuGai (-not $existing -or (Test-WuGaiRecordedImage $existing @hashes)) $changed
    $currentEntry = Read-WuGaiAppsEntry $paths
    Assert-WuGaiEntryTransition $currentEntry $entry $null
    Copy-WuGaiMaintenanceFiles $backup $target
    $restored = Get-WuGaiMaintenanceImage $paths $target
    Assert-WuGai (Test-WuGaiRecordedImage $restored @hashes) 'Maintenance backup restore verification failed.'
    # The current entry is a verified subset of $entry, so it is written over.
    if ($entry) { $currentEntry = $null }
    Reset-WuGaiAppsEntry $paths $currentEntry $entry 'Uninstall entry restoration failed.'
}
function Write-WuGaiPublicationReceipt([string]$Path, $Receipt) {
    Assert-WuGaiNoReparse $Path
    $bytes = [Text.Encoding]::UTF8.GetBytes(($Receipt | ConvertTo-Json -Depth 8))
    $stream = [IO.File]::Open($Path, 'CreateNew', 'Write', 'Read')
    try {
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush($true)
    } finally { $stream.Dispose() }
}
function Recover-WuGaiMaintenancePublication([string]$InstallRoot, [string]$ExpectedUserSid, [switch]$Rollback) {
    $paths = Get-WuGaiOwnPaths $InstallRoot $ExpectedUserSid
    if (-not (Test-Path -LiteralPath $paths.Receipt)) { return }
    Assert-WuGaiNoReparse $paths.Receipt
    $receiptHash = Get-WuGaiHash $paths.Receipt
    $receipt = Read-WuGaiJson $paths.Receipt
    $old = $receipt.old_setup_sha256, $receipt.old_manifest_sha256
    $new = $receipt.new_setup_sha256, $receipt.new_manifest_sha256
    $leaf = '^' + [Regex]::Escape($paths.Leaf) + '\.{0}-[0-9a-f]{{32}}$'
    $valid = (Test-WuGaiRecord $receipt 'wugai-maintenance-publication-v1' $paths) -and
        $receipt.maintenance_root -ceq $paths.MaintenanceRoot -and $receipt.old_present -is [bool] -and
        $receipt.stage_leaf -cmatch ($leaf -f 'stage') -and $receipt.previous_leaf -cmatch ($leaf -f 'previous') -and
        (Test-WuGaiHashes $new)
    Assert-WuGai $valid 'Invalid maintenance publication receipt; retained.'
    if ($receipt.old_present) {
        Assert-WuGai (Test-WuGaiHashes $old) 'Invalid previous maintenance identity.'
    } else {
        Assert-WuGai (-not $old[0] -and -not $old[1] -and $null -eq $receipt.old_apps) `
            'Unexpected previous maintenance identity.'
    }
    $stage = Join-Path $paths.Parent $receipt.stage_leaf
    $previous = Join-Path $paths.Parent $receipt.previous_leaf
    $oldEntry = ConvertTo-WuGaiEntry $receipt.old_apps
    $newEntry = ConvertTo-WuGaiEntry $receipt.new_apps
    Assert-WuGaiAppsEntry $paths $oldEntry
    Assert-WuGai ($null -ne $newEntry) 'Publication receipt has no new uninstall entry.'
    Assert-WuGaiAppsEntry $paths $newEntry
    $currentEntry = Read-WuGaiAppsEntry $paths
    Assert-WuGaiEntryTransition $currentEntry $oldEntry $newEntry
    $current, $staged, $kept = $paths.MaintenanceRoot, $stage, $previous |
        ForEach-Object { Get-WuGaiMaintenanceSubset $paths $_ }
    Assert-WuGai (-not $staged -or (Test-WuGaiRecordedImage $staged @new)) 'Publication stage changed; retained.'
    Assert-WuGai (-not $kept -or ($receipt.old_present -and (Test-WuGaiRecordedImage $kept @old))) `
        'Previous maintenance changed; retained.'
    $isNew = Test-WuGaiRecordedImage $current @new
    $isOld = $receipt.old_present -and (Test-WuGaiRecordedImage $current @old)
    Assert-WuGai (-not $current -or $isNew -or $isOld) 'Published maintenance changed; retained.'
    $oldInPlace = $isOld -and $current.Complete
    if ($Rollback -or -not ($isNew -and $current.Complete -and (Test-WuGaiEntriesEqual $currentEntry $newEntry))) {
        Assert-WuGai (-not $receipt.old_present -or $oldInPlace -or $kept.Complete) `
            'Previous maintenance cannot be proven; retained.'
        if (-not $oldInPlace) {
            if ($current) {
                Assert-WuGai $isNew 'Partially changed previous maintenance cannot be removed.'
                Remove-WuGaiCreatedTree $paths.MaintenanceRoot $paths.Parent $paths.Leaf
            }
            if ($receipt.old_present) {
                [IO.Directory]::Move($previous, $paths.MaintenanceRoot)
                $kept = $null
            }
        }
        Reset-WuGaiAppsEntry $paths $currentEntry $oldEntry 'Publication registry rollback failed.'
    }
    if ($staged) { Remove-WuGaiCreatedTree $stage $paths.Parent $receipt.stage_leaf }
    if ($kept) { Remove-WuGaiCreatedTree $previous $paths.Parent $receipt.previous_leaf }
    Assert-WuGai ((Get-WuGaiHash $paths.Receipt) -ceq $receiptHash) 'Publication receipt changed during recovery.'
    Remove-Item -LiteralPath $paths.Receipt -Force
}
function Publish-WuGaiUninstaller([string]$SetupPath, [string]$InstallRoot,
                                  [string]$Version, [string]$ExpectedUserSid) {
    $paths = Get-WuGaiOwnPaths $InstallRoot $ExpectedUserSid
    $root = $paths.InstallRoot
    $target = $paths.MaintenanceRoot
    Recover-WuGaiMaintenancePublication $root $ExpectedUserSid
    Assert-WuGai ($Version -match $script:WuGaiVersionPattern) 'Invalid release version.'
    Assert-WuGai (Test-Path -LiteralPath $SetupPath -PathType Leaf) `
        'Setup executable is unavailable for the uninstall entry.'
    Assert-WuGaiNoReparse $SetupPath
    Assert-WuGai (Test-Path -LiteralPath $root -PathType Container) 'Installation is absent.'
    Assert-WuGai ([IO.File]::ReadAllText("$root\.liukai-owner") -ceq "liukai-owner-v1`n$script:WuGaiOwner`n") `
        'Installation owner mismatch.'
    $installed = [IO.File]::ReadAllText("$root\.liukai-install-state")
    Assert-WuGai ($installed -match "(?m)^current=$([Regex]::Escape($Version))\r?$") 'Installed version mismatch.'
    $old, $oldEntry = Read-WuGaiPublication $paths
    $hash = Get-WuGaiHash $SetupPath
    $stage = New-WuGaiSibling $paths 'stage'
    $previous = New-WuGaiSibling $paths 'previous'
    $stageLeaf = Split-Path -Leaf $stage
    $commitVerified = $false
    $command = Get-WuGaiUninstallCommand $paths
    $entry = [ordered]@{WuGaiOwner=$script:WuGaiOwner; WuGaiUserSid=$ExpectedUserSid; InstallLocation=$root;
        DisplayName='WuGai'; DisplayVersion=$Version; UninstallString=$command;
        QuietUninstallString="$command --silent"; NoModify=1; NoRepair=1}
    Assert-WuGai (-not (Test-Path -LiteralPath $stage) -and -not (Test-Path -LiteralPath $previous)) `
        'Maintenance staging collision.'
    [IO.Directory]::CreateDirectory($stage) | Out-Null
    try {
        Copy-Item -LiteralPath $SetupPath -Destination "$stage\Uninstall.exe"
        Assert-WuGai ((Get-WuGaiHash "$stage\Uninstall.exe") -ceq $hash) 'Setup changed while copying.'
        $record = [ordered]@{format='wugai-uninstaller-v1'; owner=$script:WuGaiOwner;
            user_sid=$ExpectedUserSid; install_root=$root; maintenance_root=$target;
            version=$Version; setup_sha256=$hash}
        [IO.File]::WriteAllText("$stage\maintenance.json", ($record | ConvertTo-Json))
        $receipt = [ordered]@{format='wugai-maintenance-publication-v1'; owner=$script:WuGaiOwner;
            user_sid=$ExpectedUserSid; install_root=$root; maintenance_root=$target; stage_leaf=$stageLeaf;
            previous_leaf=(Split-Path -Leaf $previous); old_present=($null -ne $old);
            old_setup_sha256=[string]$old.setup_sha256;
            old_manifest_sha256=$(if ($old) { Get-WuGaiHash "$target\maintenance.json" } else { '' });
            new_setup_sha256=$hash; new_manifest_sha256=(Get-WuGaiHash "$stage\maintenance.json");
            old_apps=$oldEntry; new_apps=$entry}
        # A flushed receipt precedes either rename; a later run can classify
        # exact old/new images without trusting an arbitrary cleanup path.
        Write-WuGaiPublicationReceipt $paths.Receipt $receipt
        if ($old) { [IO.Directory]::Move($target, $previous) }
        [IO.Directory]::Move($stage, $target)
        Write-WuGaiAppsEntry $paths $entry
        $readback = Read-WuGaiAppsEntry $paths
        Assert-WuGai ($null -ne $readback -and $readback.DisplayVersion -ceq $Version -and
            $readback.QuietUninstallString -ceq $entry.QuietUninstallString) `
            'Uninstall registry publication readback failed.'
        Assert-WuGaiAppsEntry $paths $readback
        $verified = Read-WuGaiMaintenance $root $ExpectedUserSid
        $commitVerified = $true
        Recover-WuGaiMaintenancePublication $root $ExpectedUserSid
        return $verified
    } catch {
        $failure = $_
        if (Test-Path -LiteralPath $paths.Receipt) {
            try {
                Recover-WuGaiMaintenancePublication $root $ExpectedUserSid -Rollback:(-not $commitVerified)
            } catch {
                $retained = "recovery evidence was retained at $($paths.Receipt)"
                throw "Maintenance publication failed and ${retained}: $($_.Exception.Message)"
            }
        }
        throw $failure
    } finally {
        if (-not (Test-Path -LiteralPath $paths.Receipt)) { Remove-WuGaiCreatedTree $stage $paths.Parent $stageLeaf }
    }
}
function Remove-WuGaiMaintenance([string]$InstallRoot, [string]$ExpectedUserSid) {
    $paths = Get-WuGaiOwnPaths $InstallRoot $ExpectedUserSid
    $target = $paths.MaintenanceRoot
    Recover-WuGaiMaintenancePublication $paths.InstallRoot $ExpectedUserSid
    $record, $entry = Read-WuGaiPublication $paths
    if (-not $record) { return }
    $backup = New-WuGaiSibling $paths 'remove'
    $leaf = Split-Path -Leaf $backup
    Assert-WuGai (-not (Test-Path -LiteralPath $backup)) 'Maintenance removal backup collision.'
    try {
        Copy-WuGaiMaintenanceFiles $target $backup
        $before = Get-WuGaiMaintenanceImage $paths $target
        $saved = Get-WuGaiMaintenanceImage $paths $backup
        Assert-WuGai (Test-WuGaiRecordedImage $before $saved.SetupHash $saved.ManifestHash) `
            'Maintenance removal backup mismatch.'
    } catch {
        $failure = $_
        try {
            Assert-WuGaiNoReparse $backup -Tree
            if (Test-Path -LiteralPath $backup) {
                foreach ($file in Get-ChildItem -LiteralPath $backup -Force) {
                    Assert-WuGai (Test-WuGaiMaintenanceFile $file) 'Unknown removal backup files must be retained.'
                }
            }
            Remove-WuGaiCreatedTree $backup $paths.Parent $leaf
        } catch {
            throw "Maintenance backup preparation failed; partial backup retained at ${backup}: $($_.Exception.Message)"
        }
        throw $failure
    }
    try {
        Remove-WuGaiCreatedTree $target $paths.Parent $paths.Leaf
        if ($entry) { Remove-WuGaiAppsEntry $paths }
        Assert-WuGai (-not (Test-Path -LiteralPath $target) -and -not (Read-WuGaiAppsEntry $paths)) `
            'Uninstall entry cleanup incomplete.'
    } catch {
        $failure = $_
        try { Restore-WuGaiMaintenanceBackup $paths.InstallRoot $ExpectedUserSid $backup $entry }
        catch { throw "Maintenance removal failed; verified backup retained at ${backup}: $($_.Exception.Message)" }
        Remove-WuGaiCreatedTree $backup $paths.Parent $leaf
        throw $failure
    }
    Remove-WuGaiCreatedTree $backup $paths.Parent $leaf
}
