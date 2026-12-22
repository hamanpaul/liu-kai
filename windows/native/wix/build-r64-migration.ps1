param(
    [Parameter(Mandatory=$true)][string]$WixExe,
    [Parameter(Mandatory=$true)][string]$R64Msi,
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$WorkDir
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\wix-common.ps1"
$original = Resolve-Existing $R64Msi
Assert-Build ((Get-Sha256 $original) -ceq 'a5be4848ae645562473936bdd7c0bb1ae44bb8a3371c140cbe19321834b4a51e') `
    'R64 MSI is not the pinned GitHub release.'
$work = [IO.Path]::GetFullPath($WorkDir)
Assert-Build (-not (Test-Path -LiteralPath $work)) 'Migration work directory already exists.'
[IO.Directory]::CreateDirectory($work) | Out-Null
$wix = Resolve-Existing $WixExe
Invoke-Native 'R64 MSI extraction failed.' {
    & $wix msi decompile $original -o "$work\decompiled.wxs" -x "$work\payload"
}
[xml]$xml = Get-Content -LiteralPath "$work\decompiled.wxs" -Raw -Encoding UTF8
$files = @{}
foreach ($node in $xml.SelectNodes("//*[local-name()='File' and @Name]")) {
    $name = $node.GetAttribute('Name')
    $id = $node.GetAttribute('Id')
    Assert-Build (-not $files.ContainsKey($name) -and $id -match '^[A-Za-z0-9_.]+$') 'Unexpected R64 file mapping.'
    $files[$name] = "$work\payload\File\$id"
}
Build-UserContext (Resolve-Existing $ToolchainBin) $work '0.0.0-dev.20261030.r64.x64' $files 'patched-context.dll' `
    'R64 migration action compilation failed.'
$updated = "$work\r64-patched.msi"
Copy-Item -LiteralPath $original -Destination "$work\r64-original.msi"
Copy-Item -LiteralPath $original -Destination $updated
$installer = New-Object -ComObject WindowsInstaller.Installer
$db = $installer.OpenDatabase($updated, 1)
$columns = '(`Action`, `Condition`, `Sequence`)'
$statements = @(
    "INSERT INTO ``Property`` (``Property``, ``Value``) VALUES ('MSIRESTARTMANAGERCONTROL', 'DisableShutdown')"
    'INSERT INTO `Registry` (`Registry`, `Root`, `Key`, `Name`, `Value`, `Component_`) VALUES (' +
        "'LiuKaiSafeRetire', 2, 'Software\LiuKai\MSI\{7E8341DC-CE5A-4A3A-A6BC-2C5E70FEFC39}', " +
        "'SafeRetire', '1', 'InstallIdentity')"
    'INSERT INTO `LaunchCondition` (`Condition`, `Description`) VALUES (' +
        "'NOT RollbackDisabled', 'Windows Installer rollback must be enabled.')"
    foreach ($move in @('CollectRemovalFailure', 2593), @('UndoRemoval', 2594), @('RemoveRegistration', 2595)) {
        $action, $sequence = $move
        "UPDATE ``InstallExecuteSequence`` SET ``Sequence`` = $sequence WHERE ``Action`` = '$action'"
    }
    foreach ($added in @('UndoRetireFiles', 17665, 2596), @('RetireFiles', 17409, 2597),
        @('CommitRetireFiles', 17921, 2598)) {
        $action, $type, $sequence = $added
        'INSERT INTO `CustomAction` (`Action`, `Type`, `Source`, `Target`) VALUES (' +
            "'$action', $type, 'UserContext', '$action')"
        "INSERT INTO ``InstallExecuteSequence`` $columns VALUES ('$action', 'REMOVE=`"ALL`"', $sequence)"
    }
)
foreach ($statement in $statements) { $db.OpenView($statement).Execute() }
$view = $db.OpenView("UPDATE ``Binary`` SET ``Data`` = ? WHERE ``Name`` = 'UserContext'")
$record = $installer.CreateRecord(1)
$record.SetStream(1, "$work\patched-context.dll")
$view.Execute($record)
$db.Commit()
# The patch build opens the same file, so every COM reference has to be gone.
$view = $record = $db = $null
[GC]::Collect()
[GC]::WaitForPendingFinalizers()
Invoke-LayoutTest $updated 'Patched R64 MSI safety validation failed.' '-Installable', '-LegacyMigration'
$patch = "$work\r64-migration.msp"
Invoke-Native 'R64 migration patch build failed.' {
    & $wix build -dcl high -bindpath $work -out $patch "$PSScriptRoot\r64-migration-patch.wxs"
}
Write-Output $patch
