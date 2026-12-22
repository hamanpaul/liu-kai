param(
    [Parameter(Mandatory=$true)][string]$WixExe,
    [Parameter(Mandatory=$true)][string]$Bundle,
    [Parameter(Mandatory=$true)][string]$Msi,
    [string]$Patch,
    [Parameter(Mandatory=$true)][string]$GuardDll,
    [Parameter(Mandatory=$true)][string]$ExtractDir
)
$ErrorActionPreference = 'Stop'
# PowerShell 7, which wix-common.ps1 requires, also decodes ICO files consistently.
. "$PSScriptRoot\wix-common.ps1"
$wix = Resolve-Existing $WixExe
$bundlePath = Resolve-Existing $Bundle
$msiPath = Resolve-Existing $Msi
$extract = [IO.Path]::GetFullPath($ExtractDir)
$baDir = "$extract-ba"
Assert-Build (-not (Test-Path -LiteralPath $extract)) 'Extraction directory already exists; choose a new directory.'
& $wix msi validate $msiPath
Assert-Build ($LASTEXITCODE -eq 0) "MSI validation failed: $LASTEXITCODE"
& $wix burn extract $bundlePath -o $extract -oba $baDir
Assert-Build ($LASTEXITCODE -eq 0) "Burn extraction failed: $LASTEXITCODE"
$resources = @(
    , @("$windowsRoot\assets\liukai-installer-logo.png", 'logo.png', 'Embedded installer UI logo differs from source.')
    , @("$PSScriptRoot\install-notice.rtf", 'license.rtf', 'Embedded installation notice differs from source.')
    , @("$PSScriptRoot\ui\rtf-theme.xml", 'thm.xml', 'Embedded installer theme differs from the shared source.')
    , @("$PSScriptRoot\ui\zh-TW.wxl", 'thm.wxl', 'Embedded installer localization differs from the shared source.')
    , @("$PSScriptRoot\ui\LICENSE.TXT", 'wix-theme-license.txt',
        'Embedded WiX theme license differs from the shared source.')
)
foreach ($resource in $resources) {
    $source, $embedded, $message = $resource
    Assert-Build ((Get-Sha256 $source) -ceq (Get-Sha256 "$baDir\$embedded")) $message
}
& "$PSScriptRoot\..\tests\wix-installer-ui-tests.ps1" -BaDir $baDir
$guard = & "$PSScriptRoot\..\tests\wix-installer-guard-payload-tests.ps1" -BaDir $baDir `
    -ExpectedGuardDll (Resolve-Existing $GuardDll) | Out-String | ConvertFrom-Json
Assert-Build $guard.guard_payload_verified 'Installer guard payload verification did not pass.'
function Assert-Embedded([string]$Path, [string]$Kind) {
    $hash = Get-Sha256 $Path
    $found = @(Get-ChildItem -LiteralPath $extract -File -Recurse |
        Where-Object { (Get-Sha256 $_.FullName) -ceq $hash })
    Assert-Build ($found.Count -eq 1) "Embedded $Kind hash match count was $($found.Count), expected one."
}
Assert-Embedded $msiPath 'MSI'
if ($Patch) {
    Assert-Embedded $Patch 'R64 migration patch'
    [xml]$manifest = Get-Content -LiteralPath "$baDir\manifest.xml" -Raw
    # Chain order, then the property that makes each package safe to migrate.
    $chain = @($manifest.SelectNodes("//*[local-name()='Chain']/*") | ForEach-Object { "$($_.LocalName) $($_.Id)" })
    Assert-Build (($chain -join ',') -ceq 'MspPackage R64Migration,MsiPackage LiuKaiMsi') `
        'Unexpected Burn migration chain order.'
    foreach ($property in @('R64Migration', 'MSIRESTARTMANAGERCONTROL', 'DisableShutdown'),
        @('LiuKaiMsi', 'LIUKAIBUNDLEUPGRADE', '1')) {
        $node = $manifest.SelectSingleNode(("//*[local-name()='Chain']/*[@Id='{0}']/*[local-name()='MsiProperty' " +
            "and @Id='{1}' and @Value='{2}']") -f $property)
        Assert-Build ($null -ne $node) 'Missing Burn migration safety properties.'
    }
    $targets = @($manifest.SelectNodes("//*[local-name()='PatchTargetCode']"))
    Assert-Build ($targets.Count -eq 1 -and $targets[0].TargetCode -ceq '{7ED30030-AC1F-4E13-87F8-5648D0B84C38}') `
        'Unexpected R64 migration patch target.'
}
Add-Type -AssemblyName System.Drawing
$left = [Drawing.Icon]::new("$windowsRoot\assets\liukai.ico", 32, 32).ToBitmap()
$right = [Drawing.Icon]::ExtractAssociatedIcon($bundlePath).ToBitmap()
Assert-Build ($left.Size -eq $right.Size) 'Bundle icon dimensions differ.'
for ($x = 0; $x -lt $left.Width; $x++) {
    for ($y = 0; $y -lt $left.Height; $y++) {
        Assert-Build ($left.GetPixel($x, $y) -eq $right.GetPixel($x, $y)) `
            'Bundle icon pixels differ from the project icon.'
    }
}
[pscustomobject]@{msi_sha256=Get-Sha256 $msiPath; msi_validated=$true; embedded_msi_verified=$true;
    icon_32px_verified=$true; notice_verified=$true; ui_theme_verified=$true; ui_localization_verified=$true;
    ui_license_verified=$true; ui_logo_verified=$true; guard_payload_verified=$true; guard_sha256=$guard.sha256} |
    ConvertTo-Json
