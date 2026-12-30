param([Parameter(Mandatory)][string]$Dist, [Parameter(Mandatory)][string]$OutputDir,
      [Parameter(Mandatory)][string]$RuntimeVersion)
$ErrorActionPreference = 'Stop'
$windows = (Resolve-Path "$PSScriptRoot\..\..\..\windows").Path
$wix = "$Dist\wix"
# Preserve the MSI and EXE under test. Only the temporary fixture gets a
# deferred SID check with no CustomActionData, just before InstallFinalize.
$msi = Join-Path $OutputDir 'LiuKai.msi'
Copy-Item -LiteralPath "$wix\LiuKai.msi" -Destination $msi
$installer = New-Object -ComObject WindowsInstaller.Installer
$db = $installer.OpenDatabase($msi, 1)
$view = $db.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property`` = 'ProductVersion'")
$view.Execute()
$row = $view.Fetch()
$version = $row.StringData(1)
[void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($row)
$view.Close()
[void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($view)
foreach ($sql in @(
    "INSERT INTO ``CustomAction`` (``Action``, ``Type``, ``Source``, ``Target``) VALUES ('FailAfterRegistration', 17409, 'UserContext', 'ValidateUserContext')"
    "INSERT INTO ``InstallExecuteSequence`` (``Action``, ``Condition``, ``Sequence``) VALUES ('FailAfterRegistration', 'NOT Installed AND WIX_UPGRADE_DETECTED AND LIUKAIPREVIOUSTABLE', 6599)"
)) {
    $view = $db.OpenView($sql)
    $view.Execute()
    $view.Close()
    [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($view)
}
$db.Commit()
[void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($db)
# Burn, not a standalone MSI, runs the related 0.1.6 bundle on rollback.
& $env:WIX_EXE build -arch x64 -dcl high -ext $env:WIX_BAL -d "BundleVersion=$version" -d "RuntimeVersion=$RuntimeVersion" `
    -d "MsiPath=$msi" -d "GuardDll=$wix\LiuKaiInstallerGuard.dll" -d "R64Patch=$wix\r64-migration\r64-migration.msp" `
    -d "IconPath=$windows\assets\liukai.ico" -d "LogoPath=$windows\assets\liukai-installer-logo.png" `
    -d "LicensePath=$windows\native\wix\install-notice.rtf" -o "$OutputDir\rollback.exe" `
    "$windows\native\wix\bundle-migration.wxs"
if ($LASTEXITCODE) { throw 'Could not build the rollback fixture.' }
