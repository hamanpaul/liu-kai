param(
    [Parameter(Mandatory=$true)][string]$BundleRoot,
    [string]$InstallRoot = (Join-Path $env:ProgramFiles 'LiuKai'),
    [switch]$Execute,
    [string]$ExpectedUserSid = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'maintenance.ps1')
. (Join-Path $PSScriptRoot 'uninstall-file-recovery.ps1')

function ConvertFrom-WuGaiModuleProcessList([string[]]$Lines) {
    # The localized "no matching tasks" message is not quoted.
    $Lines | Where-Object { $_.StartsWith('"') } | ConvertFrom-Csv -Header Name, Id, Modules | ForEach-Object {
        Assert-WuGai ($_.Id -match '^[1-9][0-9]*$' -and $_.Name -notmatch '^\s*$') 'Invalid process inventory.'
        [pscustomobject]@{Name=$_.Name; Id=[int]$_.Id}
    } | Select-Object -Unique Name, Id
}
function Get-WuGaiModuleProcessCandidates {
    $lines = @(& "$env:SystemRoot\System32\tasklist.exe" /m BoshiamyTsf.dll /fo csv /nh)
    Assert-WuGai ($LASTEXITCODE -eq 0) 'Could not inspect processes using the input method DLL.'
    ConvertFrom-WuGaiModuleProcessList $lines
}
function Get-WuGaiProcessModulePaths([int]$ProcessId) {
    $process = Get-Process -Id $ProcessId -ErrorAction Stop
    try { ($process.Modules | Where-Object ModuleName -ieq 'BoshiamyTsf.dll').FileName }
    finally { $process.Dispose() }
}
function Get-WuGaiMappedModuleUsers([string[]]$DllPaths) {
    Assert-WuGai ($DllPaths.Count -gt 0) 'No installed input method DLL was identified.'
    $targets = foreach ($path in $DllPaths) {
        Assert-WuGai ([IO.Path]::IsPathRooted($path) -and [IO.Path]::GetFileName($path) -ieq 'BoshiamyTsf.dll') `
            'Invalid input method DLL path.'
        [IO.Path]::GetFullPath($path)
    }
    foreach ($candidate in @(Get-WuGaiModuleProcessCandidates)) {
        try {
            $observed = @(Get-WuGaiProcessModulePaths $candidate.Id | Where-Object { $_ } |
                ForEach-Object { [IO.Path]::GetFullPath($_) })
            if ($observed.Count -eq 0) { throw 'The reported module was not visible during inspection.' }
            if (-not ($observed | Where-Object { $_ -in $targets })) { continue }
            $inspection = 'matched'
        } catch {
            # A disappearing or inaccessible process must not be assumed safe.
            $inspection = 'unavailable'
        }
        [pscustomobject]@{Name=$candidate.Name; Id=$candidate.Id; Inspection=$inspection}
    }
}
function Assert-WuGaiModuleNotMapped($Plan, [string]$Root) {
    $dllPaths = @(@($Plan.files.relative_path) -match '(^|/)BoshiamyTsf\.dll$' |
        ForEach-Object { "$Root\$($_.Replace('/','\'))" })
    $users = @(Get-WuGaiMappedModuleUsers $dllPaths | ForEach-Object { "$($_.Name) (PID $($_.Id), $($_.Inspection))" })
    Assert-WuGai ($users.Count -eq 0) ("The input method DLL may still be loaded by: $($users -join ', '). " +
        'Close or restart these programs and retry; no registrations were removed.')
}

$releaseMutex = $null
$releaseLockHeld = $false
$fileRemovalStarted = $false
$removalReceipt = $null
try {
    $bundle = (Resolve-Path -LiteralPath $BundleRoot).Path
    Assert-WuGaiNoReparse $bundle -Tree
    $release = Read-WuGaiJson "$bundle\release-manifest.json"
    Assert-WuGai ($release.format -ceq 'liukai-release-v1' -and $release.architecture -ceq 'x64' -and
        $release.registration_scope -ceq 'user-and-machine-com-x64-v1') 'Unsupported uninstall bundle.'
    foreach ($row in $release.files) {
        Assert-WuGai ($row.path -match '^(?!/)(?!.*\.\.)[A-Za-z0-9._/-]+$') 'Invalid release path.'
        $file = Get-Item -LiteralPath "$bundle\$($row.path)"
        Assert-WuGai ((Get-WuGaiHash $file.FullName) -ceq $row.sha256 -and $file.Length -eq $row.bytes) `
            "Uninstall bundle mismatch: $($row.path)"
    }
    # Separate from the native engine's mutex: child CLIs must remain able to
    # acquire their own lock while this wrapper owns the complete release flow.
    $releaseMutex = [Threading.Mutex]::new($false, 'Global\WuGai-ReleaseLifecycle-v1')
    try { $releaseLockHeld = $releaseMutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $releaseLockHeld = $true }
    Assert-WuGai $releaseLockHeld 'Another WuGai installation or removal is in progress.'
    $sid = Get-WuGaiCurrentSid
    Assert-WuGai (-not $ExpectedUserSid -or $sid -ceq $ExpectedUserSid) 'Windows account changed during elevation.'
    $paths = Get-WuGaiOwnPaths $InstallRoot $sid
    $root = $paths.InstallRoot
    $cli = "$bundle\package\LiuKaiInstaller.exe"
    Assert-WuGai (-not (Test-WuGaiInside $cli $root) -and -not (Test-WuGaiInside $cli $paths.MaintenanceRoot)) `
        'Uninstall engine must run outside the directories being removed.'
    if ($Execute) {
        $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
        Assert-WuGai ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) `
            'Run the uninstaller as administrator using the original Windows account.'
        Recover-WuGaiMaintenancePublication $root $sid
        Recover-WuGaiInterruptedFileRemoval $root $sid $cli
    }
    $maintenance = Read-WuGaiMaintenance $root $sid
    $entry = ConvertTo-WuGaiEntry (Read-WuGaiAppsEntry $paths)
    Assert-WuGaiAppsEntry $paths $entry
    Assert-WuGai (-not $entry -or $null -ne $maintenance) 'Uninstall entry has no owned maintenance payload.'
    $planned = Invoke-WuGaiUninstallCli $cli @('--plan-uninstall-package', $root)
    $plan = Assert-WuGaiUninstallReport $planned $root $sid $false
    Assert-WuGaiUninstallInventory $root $plan
    if (-not $Execute) {
        $planned | ConvertTo-Json -Depth 20
        exit 0
    }

    # Identify loaded input-method DLLs before opening files exclusively, so
    # the user can see which applications need to release the DLL.
    Assert-WuGaiModuleNotMapped $plan $root

    # All backups and logs remain outside the installation and maintenance trees.
    $backupLeaf = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '-' + [Guid]::NewGuid().ToString('N')
    $backup = "$env:LOCALAPPDATA\LiuKai\uninstall-backups\$backupLeaf"
    $maintenanceBackup = "$backup\maintenance"
    Assert-WuGaiNoReparse $backup
    [IO.Directory]::CreateDirectory($backup) | Out-Null
    [IO.File]::WriteAllText("$backup\plan.json", ($planned | ConvertTo-Json -Depth 20))
    $copies = @($plan.files | ForEach-Object {
        $relative = $_.relative_path.Replace('/','\')
        [pscustomobject]@{From="$root\$relative"; To="$backup\package\$relative"; Hash=$_.sha256
            Failure='Uninstall backup verification failed.'}
    })
    if ($maintenance) {
        $maintenanceHashes = $maintenance.setup_sha256, (Get-WuGaiHash "$($paths.MaintenanceRoot)\maintenance.json")
        $copies += 0, 1 | ForEach-Object {
            $name = $script:WuGaiMaintenanceFiles[$_]
            [pscustomobject]@{From="$($paths.MaintenanceRoot)\$name"; To="$maintenanceBackup\$name"
                Hash=$maintenanceHashes[$_]; Failure='Maintenance backup mismatch.'}
        }
    }
    foreach ($copy in $copies) {
        $source = $copy.From
        Copy-WuGaiFile $source $copy.To
        Assert-WuGai ((Get-WuGaiHash $copy.To) -ceq $copy.Hash) $copy.Failure
        # Stop before registration changes if an application holds a payload open.
        [IO.File]::Open($source,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None).Dispose()
    }
    # FileShare.None can succeed for an image mapped into a process, although
    # Windows will still reject its deletion. Check the exact installed DLL
    # paths before removing any registrations; the later rollback still guards
    # against an application loading a DLL after this observation.
    Assert-WuGaiModuleNotMapped $plan $root
    # Validate every recovery input and the receipt destination before any
    # registration is removed, so a bad backup cannot strand the user midway.
    $backupPlanHash = Get-WuGaiHash "$backup\plan.json"
    $null = Assert-WuGaiRemovalBackup $root $sid $backup $backupPlanHash
    if ($maintenance) {
        $image = Get-WuGaiMaintenanceImage $paths $maintenanceBackup
        Assert-WuGai (Test-WuGaiRecordedImage $image @maintenanceHashes) 'Maintenance backup changed before uninstall.'
    }
    $receiptPath = Get-WuGaiRemovalReceiptPath $root
    Assert-WuGaiNoReparse $receiptPath
    Assert-WuGai (-not (Test-Path -LiteralPath $receiptPath)) 'A prior file-removal recovery receipt still exists.'
    $removed = Invoke-WuGaiUninstallCli $cli @('--uninstall-package-registration', $root, '--diagnostic-trace') `
        "$backup\registration.json"
    $proof = Assert-WuGaiUninstallReport $removed $root $sid $true
    Assert-WuGai ($proof.inventory_fingerprint -ceq $plan.inventory_fingerprint -and
        $proof.manifest_sha256 -ceq $plan.manifest_sha256) `
        'Installation changed during uninstall; program files retained.'
    $statusArguments = '--status', '--machine-com-x64'
    Assert-WuGaiAbsentReport (Invoke-WuGaiUninstallCli $cli $statusArguments "$backup\status-before-file-removal.json")
    Assert-WuGaiUninstallInventory $root $plan
    # The protected receipt is durable before deletion starts. It binds the
    # already verified backup to this account and installation for recovery.
    $removalReceipt = Write-WuGaiRemovalReceipt -Root $root -Sid $sid -Backup $backup -AppsEntry $entry `
        -Maintenance $maintenance -ExpectedPlanHash $backupPlanHash `
        -ExpectedMaintenanceManifestHash $(if ($maintenance) { $maintenanceHashes[1] })
    # This exact absolute root was validated by the native owner/manifest reader
    # and the complete file/directory/hash inventory immediately above.
    $fileRemovalStarted = $true
    Remove-Item -LiteralPath $root -Recurse -Force
    Assert-WuGai (-not (Test-Path -LiteralPath $root)) `
        'Program file removal is incomplete; retain the uninstall entry and backup.'
    Remove-WuGaiMaintenance $root $sid
    Assert-WuGaiAbsentReport (Invoke-WuGaiUninstallCli $cli $statusArguments "$backup\status-final.json")
    Remove-WuGaiRemovalReceipt $root $removalReceipt.Hash
    $removalReceipt = $null
    [pscustomobject]@{kind='wugai-package-uninstall'; complete=$true; install_root=$root; backup=$backup;
        settings_preserved=$true; transaction_history_preserved=$true} | ConvertTo-Json
    Write-Output 'Uninstallation complete. User settings, backups, and transaction history were preserved.'
    exit 0
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    if ($fileRemovalStarted) {
        try {
            Restore-WuGaiUninstallFiles $root $plan "$backup\package"
            if ($maintenance) {
                $saved = $script:WuGaiMaintenanceFiles | ForEach-Object { Get-WuGaiHash "$maintenanceBackup\$_" }
                Assert-WuGai (-join $saved -ceq -join $maintenanceHashes) 'Maintenance backup changed after capture.'
                Restore-WuGaiMaintenanceBackup $root $sid $maintenanceBackup $entry
            }
            if ($null -ne $removalReceipt) { Remove-WuGaiRemovalReceipt $root $removalReceipt.Hash }
            [Console]::Error.WriteLine('Program files and the uninstall entry were restored for retry. ' +
                "Registrations remain removed. Backup: $backup")
        } catch {
            [Console]::Error.WriteLine("Automatic file restore stopped: $($_.Exception.Message). " +
                "Preserve the verified backup: $backup")
        }
    }
    exit 1
} finally {
    if ($releaseLockHeld) { $releaseMutex.ReleaseMutex() }
    if ($releaseMutex) { $releaseMutex.Dispose() }
}
