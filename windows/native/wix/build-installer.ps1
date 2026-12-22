param(
    [Parameter(Mandatory=$true)][string]$WixExe,
    [Parameter(Mandatory=$true)][string]$BalExtension,
    [Parameter(Mandatory=$true)][string]$SourceBundle,
    # build-disabled-prototype.ps1 passes an empty path: the MSI then keeps its
    # launch block and the bundle carries no migration patch.
    [Parameter(Mandatory=$true)][AllowEmptyString()][string]$R64Msi,
    [Parameter(Mandatory=$true)][string]$OutputDir,
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [string]$MsiVersion = '64.0.0',
    [switch]$PublishBuild
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\wix-common.ps1"
$installable = [bool]$R64Msi
$wix = Resolve-Existing $WixExe
$bal = Resolve-Existing $BalExtension
$bin = Resolve-Existing $ToolchainBin
$source = Resolve-Existing $SourceBundle
$wixVersion = (& $wix --version | Out-String).Trim()
Assert-Build ($LASTEXITCODE -eq 0 -and $wixVersion -cmatch '^6\.0\.2\+') 'WiX 6.0.2 is required for this prototype.'
$out = Resolve-NewPath $OutputDir 'Output directory already exists.' 'Output parent must exist.'
Assert-Build ($MsiVersion -cmatch '^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,5})$' -and [int]$Matches[1] -le 255 -and
    [int]$Matches[2] -le 255 -and [int]$Matches[3] -le 65535) `
    'MSI version must use the supported major.minor.build ranges.'
$release = Read-ReleaseManifest $source 'Invalid source release metadata.' 'Unsafe or duplicate source path.' `
    'Source manifest mismatch: '
$missing = 'package/manifest.json', 'package/LiuKaiInstaller.exe', 'LiuKaiRegister.exe' |
    Where-Object { $_ -notin $release.files.path }
Assert-Build (-not $missing) 'Release manifest does not bind required MSI inputs.'
$package = "$source\package"
$version = [string](Read-Json "$package\manifest.json").version
Assert-Build ($version -cmatch '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$' -and $version -ceq $release.version) `
    'Invalid runtime version.'
[IO.Directory]::CreateDirectory($out) | Out-Null
$guardDll = "$out\LiuKaiInstallerGuard.dll"
& "$PSScriptRoot\build-installer-guard.ps1" -ToolchainBin $bin -OutputFile $guardDll
$patch = ''
if ($installable) {
    $patch = "$out\r64-migration\r64-migration.msp"
    & "$PSScriptRoot\build-r64-migration.ps1" -WixExe $wix -R64Msi $R64Msi -ToolchainBin $bin `
        -WorkDir "$out\r64-migration"
}
$historyProbe = "$out\legacy-history-probe.exe"
Invoke-Native 'Legacy history probe compilation failed.' {
    & "$bin\g++.exe" @releaseFlags "$PSScriptRoot\legacy-history-probe.cpp" -lole32 -loleaut32 -luuid -ladvapi32 `
        -lbcrypt -lshlwapi -o $historyProbe
}
$payload = Get-MsiPayload $source $historyProbe
Build-UserContext $bin $out $version $payload 'user-context.dll' 'User context action compilation failed.'
function Invoke-WixBuild([string]$Failure, [string]$Output, [string]$Authoring, $Defines, [string[]]$Options) {
    $arguments = $Defines.Keys | ForEach-Object { '-d'; "$_=$($Defines[$_])" }
    Invoke-Native $Failure { & $wix build -arch x64 -dcl high @Options @arguments -o $Output $Authoring }
}
$authoring = "$PSScriptRoot\package.wxs"
$msi = "$out\LiuKai-development-disabled.msi"
if ($installable) {
    $msi = "$out\LiuKai.msi"
    $wxs = [IO.File]::ReadAllText($authoring)
    Assert-Build ($wxs.Contains('<Launch Condition="0"')) 'Development guard missing.'
    $authoring = "$out\build-package.wxs"
    [IO.File]::WriteAllText($authoring, $wxs.Replace('<Launch Condition="0"', '<Launch Condition="VersionNT64"'))
}
Invoke-WixBuild 'Prototype MSI build failed.' $msi $authoring @{
    MsiVersion=$MsiVersion; RuntimeVersion=$version; PayloadRoot=$package
    RegistrationTool=$payload['LiuKaiRegister.exe']
    RuntimeRoot="$package\versions\$version\x64"; UserContextDll="$out\user-context.dll"; SupportRoot=$PSScriptRoot
    LegacyHistoryProbe=$historyProbe; DiagnosticsScript=$payload['collect-install-diagnostics.ps1']
    ManifestSha256=Get-Sha256 $payload['package-manifest.json']
}
Invoke-LayoutTest $msi 'Prototype MSI layout check failed.' @(if ($installable) { '-Installable' })
& "$PSScriptRoot\verify-msi-payload.ps1" -WixExe $wix -Msi $msi -SourceBundle $source -HistoryProbe $historyProbe `
    -ActionDll "$out\user-context.dll" -ExtractDir "$out\msi-verification"
$setup = "$out\LiuKai-win-setup.exe"
$bundle = 'bundle.wxs'
$defines = @{
    BundleVersion=$MsiVersion; IconPath="$windowsRoot\assets\liukai.ico"; GuardDll=$guardDll; MsiPath=$msi
    LicensePath="$PSScriptRoot\install-notice.rtf"; LogoPath="$windowsRoot\assets\liukai-installer-logo.png"
}
if ($installable) {
    $bundle = 'bundle-migration.wxs'
    $defines += @{RuntimeVersion=$version; R64Patch=$patch}
}
Invoke-WixBuild 'Prototype Burn build failed.' $setup "$PSScriptRoot\$bundle" $defines '-ext', $bal
& "$PSScriptRoot\verify-bundle.ps1" -WixExe $wix -Bundle $setup -Msi $msi -Patch $patch -GuardDll $guardDll `
    -ExtractDir "$out\verification-extracted"
$kind = 'wix-release'
if (-not $installable) {
    $kind = 'wix-disabled-prototype'
    [IO.File]::WriteAllText("$out\DO-NOT-INSTALL.txt", 'Development prototype only. The MSI intentionally refuses ' +
        "installation; TSF lifecycle and rollback are not implemented.`r`n")
} elseif (-not $PublishBuild) {
    $kind = 'wix-test-candidate'
    [IO.File]::WriteAllText("$out\TEST-ONLY.txt", 'Test candidate only; do not distribute as a release.')
}
[pscustomobject]@{kind=$kind; runtime_version=$version; msi=$msi; setup=$setup; installable=$installable} |
    ConvertTo-Json
