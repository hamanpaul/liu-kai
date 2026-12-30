param([Parameter(Mandatory=$true)][string]$Msi,[switch]$Installable,[switch]$LegacyMigration)
$ErrorActionPreference='Stop'
$path=(Resolve-Path -LiteralPath $Msi).Path
$db=(New-Object -ComObject WindowsInstaller.Installer).OpenDatabase($path,0)
$view=$db.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property`` = 'MSIRESTARTMANAGERCONTROL'");$view.Execute();$rm=$view.Fetch()
if(-not $rm -or $rm.StringData(1) -cne 'DisableShutdown'){throw 'Installer must not automatically shut down applications.'}
if(-not $LegacyMigration){
  $view=$db.OpenView("SELECT ``Value`` FROM ``Property`` WHERE ``Property`` = 'SecureCustomProperties'");$view.Execute();$secure=$view.Fetch()
  if(-not $secure -or 'LIUKAIBUNDLEUPGRADE' -cnotin $secure.StringData(1).Split(';') -or 'LIUKAISAFEREMOVAL' -cnotin $secure.StringData(1).Split(';') -or 'LIUKAIDOCTORCAPABLE' -cnotin $secure.StringData(1).Split(';')){throw 'Upgrade safety properties must be secure.'}
}
$view=$db.OpenView('SELECT `FileName` FROM `File`');$view.Execute();$actual=@()
while($row=$view.Fetch()){$parts=$row.StringData(1).Split('|');$actual+= $parts[$parts.Length-1]}
$expected=@('LiuKaiInstaller.exe','LiuKaiRegister.exe','branding.dll','package-manifest.json','BoshiamyTsf.dll','LiuKaiLookup.exe','LiuKaiSettings.exe','dictionary.a2','readings.tsv','recommended-codes.tsv','recommended-codes-source.json','phonetic-candidates.tsv','phonetic-candidates-source.json','THIRD_PARTY_NOTICES.md','recover-legacy-profile.ps1','legacy-prepared-root.ps1','legacy-recovery-policy.ps1','legacy-recovery-observe.ps1','legacy-recovery-transaction.ps1','legacy-recovery-adapter.ps1','legacy-recovery-backup.ps1','legacy-recovery-registry.ps1','legacy-owner-marker.ps1','legacy-history-probe.exe','collect-install-diagnostics.ps1')
# The R64 migration patch only updates its uninstall action. Its original
# payload must retain the TSV, while every newly built MSI must contain A2.
if($LegacyMigration){$expected[$expected.IndexOf('dictionary.a2')]='dictionary.tsv'}
else{$expected+='overflow.a2'}
if($actual.Count -ne $expected.Count -or @($actual|Select-Object -Unique).Count -ne $expected.Count){throw 'Unexpected MSI file count or duplicate names.'}
foreach($name in $expected){if($name -cnotin $actual){throw "Expected MSI payload file missing: $name"}}
$view=$db.OpenView('SELECT `Condition` FROM `LaunchCondition`');$view.Execute();$conditions=@()
while($row=$view.Fetch()){$conditions += $row.StringData(1)}
if($Installable){$expectedCount=if($LegacyMigration){3}else{4};if($conditions.Count -ne $expectedCount -or 'VersionNT64' -cnotin $conditions -or 'NOT WIX_DOWNGRADE_DETECTED' -cnotin $conditions -or 'NOT RollbackDisabled' -cnotin $conditions){throw 'Installable test package must require 64-bit Windows and rollback.'};if(-not $LegacyMigration -and 'Installed OR NOT WIX_UPGRADE_DETECTED OR (LIUKAIBUNDLEUPGRADE = "1" AND LIUKAISAFEREMOVAL = "1")' -cnotin $conditions){throw 'Direct MSI upgrades must require the bundle.'}}
elseif('0' -cnotin $conditions){throw 'Development package must be blocked from installation until TSF and rollback are complete.'}
if($Installable -and -not $LegacyMigration){
  $installer=New-Object -ComObject WindowsInstaller.Installer;$session=$installer.OpenPackage($path,1)
  $guard='Installed OR NOT WIX_UPGRADE_DETECTED OR (LIUKAIBUNDLEUPGRADE = "1" AND LIUKAISAFEREMOVAL = "1")'
  $session.Property('Installed')='';$session.Property('WIX_UPGRADE_DETECTED')='{7ED30030-AC1F-4E13-87F8-5648D0B84C38}'
  $session.Property('LIUKAIBUNDLEUPGRADE')='1';$session.Property('LIUKAISAFEREMOVAL')=''
  if($session.EvaluateCondition($guard) -ne 0){throw 'Unverified old product must not upgrade.'}
  $session.Property('LIUKAISAFEREMOVAL')='1'
  if($session.EvaluateCondition($guard) -ne 1){throw 'Verified old product should upgrade through bundle.'}
  $session.Property('LIUKAIBUNDLEUPGRADE')=''
  if($session.EvaluateCondition($guard) -ne 0){throw 'Direct MSI must not upgrade an installed product.'}
  $session.Property('WIX_UPGRADE_DETECTED')=''
  if($session.EvaluateCondition($guard) -ne 1){throw 'Clean install should be allowed.'}
}

$view=$db.OpenView('SELECT * FROM `CustomAction`');$view.Execute();$actions=@{}
while($row=$view.Fetch()){$actions[$row.StringData(1)]=@($row.IntegerData(2),$row.StringData(3),$row.StringData(4))}
foreach($case in @(@('CollectInstallFailure',17729,'CollectFailure'),@('CollectRemovalFailure',17729,'CollectFailure'),@('CaptureUserContext',1),@('PrepareFreshRegistration',1),@('ValidateUserContext',17409),@('RollbackFresh',17665),@('RecoverLegacyOrphan',17409),@('RegisterFresh',17409),@('PrepareRemoval',1),@('UndoRemoval',17665),@('RemoveRegistration',17409),@('UndoRetireFiles',17665),@('RetireFiles',17409),@('CommitRetireFiles',17921))){
  $name=$case[0]
  if(-not $actions.ContainsKey($name) -or $actions[$name][0] -ne $case[1] -or $actions[$name][1] -cne 'UserContext' -or $actions[$name][2] -cne $(if($case.Count -eq 3){$case[2]}else{$name})){throw "Invalid user context action: $name"}
}
if(-not $LegacyMigration){
  foreach($case in @(@('UndoDoctorStopForUpgrade',17729,'ResumeDoctorAfterUpgrade'),@('StopDoctorForUpgrade',17409),@('UndoDoctorStopForRemoval',17729,'ResumeDoctorAfterUpgrade'),@('StopDoctorForRemoval',17409),@('ResumeDoctorAfterUpgrade',17985))){
    $name=$case[0]
    if(-not $actions.ContainsKey($name) -or $actions[$name][0] -ne $case[1] -or $actions[$name][1] -cne 'UserContext' -or $actions[$name][2] -cne $(if($case.Count -eq 3){$case[2]}else{$name})){throw "Invalid Doctor user context action: $name"}
  }
}
$view=$db.OpenView('SELECT * FROM `InstallExecuteSequence`');$view.Execute();$sequence=@{}
while($row=$view.Fetch()){$sequence[$row.StringData(1)]=[pscustomobject]@{condition=$row.StringData(2);order=$row.IntegerData(3)}}
if(-not $LegacyMigration){
  # The sequence alone cannot distinguish deferred work from commit-only work.
  foreach($case in @(@('UndoUpgradeView',17665),@('CreateUpgradeView',17409),@('CommitUpgradeView',17921))){
    $name=$case[0]
    if($actions[$name][0] -ne $case[1] -or $actions[$name][1] -cne 'UserContext' -or $actions[$name][2] -cne $name -or
       $sequence[$name].condition -cne 'NOT Installed AND WIX_UPGRADE_DETECTED AND LIUKAIPREVIOUSTABLE'){
      throw "Invalid upgrade compatibility action: $name"
    }
  }
  if(-not ($sequence['RecoverLegacyOrphan'].order -lt $sequence['UndoUpgradeView'].order -and
           $sequence['UndoUpgradeView'].order -lt $sequence['CreateUpgradeView'].order -and
           $sequence['CreateUpgradeView'].order -lt $sequence['RegisterFresh'].order -and
           $sequence['RegisterFresh'].order -lt $sequence['CommitUpgradeView'].order -and
           $sequence['CommitUpgradeView'].order -lt $sequence['InstallFinalize'].order)){throw 'Invalid upgrade compatibility order.'}
}
if(-not ($sequence['InstallInitialize'].order -lt $sequence['CaptureUserContext'].order -and $sequence['CaptureUserContext'].order -lt $sequence['PrepareFreshRegistration'].order -and $sequence['PrepareFreshRegistration'].order -lt $sequence['ValidateUserContext'].order -and $sequence['ValidateUserContext'].order -lt $sequence['RollbackFresh'].order -and $sequence['InstallFiles'].order -lt $sequence['CollectInstallFailure'].order -and $sequence['CollectInstallFailure'].order -lt $sequence['RollbackFresh'].order -and $sequence['RollbackFresh'].order -lt $sequence['RecoverLegacyOrphan'].order -and $sequence['RecoverLegacyOrphan'].order -lt $sequence['RegisterFresh'].order -and $sequence['RegisterFresh'].order -lt $sequence['InstallFinalize'].order)){throw 'Invalid registration action order.'}
if(-not $LegacyMigration){
  if(-not ($sequence['RegisterFresh'].order -lt $sequence['ResumeDoctorAfterUpgrade'].order -and $sequence['ResumeDoctorAfterUpgrade'].order -lt $sequence['InstallFinalize'].order)){throw 'Invalid Doctor resume action order.'}
  if($sequence['ResumeDoctorAfterUpgrade'].condition -cne 'NOT Installed AND WIX_UPGRADE_DETECTED AND LIUKAIDOCTORCAPABLE = "1"'){throw 'Invalid Doctor resume action condition.'}
}
if(-not ($sequence['PrepareFreshRegistration'].order -lt $sequence['CreateFolders'].order -and $sequence['PrepareFreshRegistration'].order -lt $sequence['InstallFiles'].order -and $sequence['PrepareFreshRegistration'].order -lt $sequence['WriteRegistryValues'].order)){throw 'Fresh-install preflight must precede MSI directory, file and registry writes.'}
foreach($name in @('CaptureUserContext','PrepareFreshRegistration','ValidateUserContext','CollectInstallFailure','RollbackFresh','RecoverLegacyOrphan','RegisterFresh')){if($sequence[$name].condition -cne 'NOT Installed'){throw "Invalid registration action condition: $name"}}
if(-not ($sequence['InstallInitialize'].order -lt $sequence['PrepareRemoval'].order -and $sequence['PrepareRemoval'].order -lt $sequence['CollectRemovalFailure'].order -and $sequence['CollectRemovalFailure'].order -lt $sequence['UndoRemoval'].order -and $sequence['UndoRemoval'].order -lt $sequence['RemoveRegistration'].order -and $sequence['RemoveRegistration'].order -lt $sequence['RemoveRegistryValues'].order -and $sequence['RemoveRegistration'].order -lt $sequence['RemoveFiles'].order)){throw 'Invalid removal action order.'}
if(-not $LegacyMigration){
  if(-not ($sequence['PrepareRemoval'].order -lt $sequence['UndoDoctorStopForUpgrade'].order -and $sequence['UndoDoctorStopForUpgrade'].order -lt $sequence['StopDoctorForUpgrade'].order -and $sequence['StopDoctorForUpgrade'].order -lt $sequence['CollectRemovalFailure'].order -and $sequence['PrepareRemoval'].order -lt $sequence['UndoDoctorStopForRemoval'].order -and $sequence['UndoDoctorStopForRemoval'].order -lt $sequence['StopDoctorForRemoval'].order -and $sequence['StopDoctorForRemoval'].order -lt $sequence['CollectRemovalFailure'].order)){throw 'Invalid Doctor stop action order.'}
  foreach($name in @('UndoDoctorStopForUpgrade','StopDoctorForUpgrade')){if($sequence[$name].condition -cne 'REMOVE="ALL" AND UPGRADINGPRODUCTCODE'){throw "Invalid Doctor upgrade stop condition: $name"}}
  foreach($name in @('UndoDoctorStopForRemoval','StopDoctorForRemoval')){if($sequence[$name].condition -cne 'REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE'){throw "Invalid Doctor removal stop condition: $name"}}
}
if(-not ($sequence['RemoveRegistration'].order -lt $sequence['UndoRetireFiles'].order -and $sequence['UndoRetireFiles'].order -lt $sequence['RetireFiles'].order -and $sequence['RetireFiles'].order -lt $sequence['CommitRetireFiles'].order -and $sequence['CommitRetireFiles'].order -lt $sequence['RemoveFiles'].order)){throw 'Invalid retired file action order.'}
foreach($name in @('PrepareRemoval','CollectRemovalFailure','UndoRemoval','RemoveRegistration','UndoRetireFiles','RetireFiles','CommitRetireFiles')){if($sequence[$name].condition -cne 'REMOVE="ALL"'){throw "Invalid removal action condition: $name"}}
$view=$db.OpenView('SELECT `Root`, `Key`, `Name`, `Value`, `Component_` FROM `Registry`');$view.Execute();$identity=@{}
while($row=$view.Fetch()){
  if($row.StringData(5) -ceq 'InstallIdentity'){
    if($row.IntegerData(1) -ne 2 -or $row.StringData(2) -cne 'Software\LiuKai\MSI\{7E8341DC-CE5A-4A3A-A6BC-2C5E70FEFC39}'){throw 'Unexpected installation identity registry location.'}
    $identity[$row.StringData(3)]=$row.StringData(4)
  }
}
if($identity['SafeRetire'] -cne '1' -or $identity['Owner'] -cne 'LiuKai-TSF-v1' -or $identity['Token'] -cne '[LIUKAIINSTALLTOKEN]' -or $identity['Sid'] -cne '[LIUKAIINSTALLSID]' -or $identity['ManifestSha256'] -cnotmatch '^[0-9a-f]{64}$' -or !$identity['Version'] -or $identity.Count -ne $(if($LegacyMigration){6}else{7}) -or (-not $LegacyMigration -and $identity['DoctorLifecycle'] -cne '1')){throw 'Invalid MSI identity metadata.'}
$view=$db.OpenView('SELECT `Property`, `Signature_` FROM `AppSearch`');$view.Execute();$search=@{}
while($row=$view.Fetch()){$search[$row.StringData(1)]=$row.StringData(2)}
if($search['LIUKAIINSTALLTOKEN'] -cne 'FindInstallToken' -or $search['LIUKAIINSTALLSID'] -cne 'FindInstallSid' -or (-not $LegacyMigration -and $search['LIUKAIDOCTORCAPABLE'] -cne 'FindDoctorCapable')){throw 'Missing MSI identity lookups.'}
if(-not $LegacyMigration -and $search['LIUKAISAFEREMOVAL'] -cne 'FindSafeRemoval'){throw 'Missing safe removal marker lookup.'}
if($Installable){"product_layout_files_verified=$($actual.Count);installable_test_requires_x64=true"}else{"product_layout_files_verified=$($actual.Count);development_install_blocked=true"}
