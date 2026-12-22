param([Parameter(Mandatory=$true)][string]$ReleaseRoot,
      [Parameter(Mandatory=$true)][string]$SetupName)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build-common.ps1"
$root = Resolve-Existing $ReleaseRoot
Assert-Build ($SetupName -match '^WuGai-[A-Za-z0-9._-]+-x64-Setup\.exe$') 'Invalid setup name.'
$bundle = "$root\bundle"
$setup = "$root\$SetupName"
$manifest = Read-Json "$bundle\release-manifest.json"
Assert-Build ($manifest.format -ceq 'liukai-release-v1' -and $manifest.architecture -ceq 'x64') `
    'Invalid release manifest.'
Assert-FileRows $bundle $manifest.files 'Unsafe or duplicate manifest path.' 'Bundle mismatch: '
function Assert-Stream([IO.Stream]$Stream, [string]$File, [string]$Message) {
    try { $actual = (Get-FileHash -InputStream $Stream -Algorithm SHA256).Hash } finally { $Stream.Dispose() }
    Assert-Build ($actual -ceq (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash) $Message
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead("$root\payload.zip")
try {
    Assert-Build ($zip.Entries.Count -eq $manifest.files.Count + 1) 'Unexpected ZIP entry count.'
    foreach ($entry in $zip.Entries) {
        $relative = $entry.FullName.Replace('\','/')
        Assert-Build ($relative -ceq 'release-manifest.json' -or $relative -in $manifest.files.path) `
            'Unexpected ZIP entry.'
        Assert-Stream $entry.Open() "$bundle\$relative" "ZIP mismatch: $relative"
    }
} finally { $zip.Dispose() }
$assembly = [Reflection.Assembly]::ReflectionOnlyLoadFrom($setup)
$resources = @{'payload.zip'="$root\payload.zip"; 'diagnostics.ps1'="$bundle\collect-install-diagnostics.ps1"}
foreach ($resource in $resources.Keys) {
    $stream = $assembly.GetManifestResourceStream($resource)
    Assert-Build ($null -ne $stream) "Missing resource: $resource"
    Assert-Stream $stream $resources[$resource] "Embedded resource mismatch: $resource"
}
$setupHash = Get-Sha256 $setup
Assert-Build ((Get-Content -LiteralPath "$root\SHA256SUMS.txt" -Raw).Trim() -ceq "$setupHash  $SetupName") `
    'Setup checksum file mismatch.'
[pscustomobject]@{version=$manifest.version; setup=$setup; sha256=$setupHash;
    payload_files=$manifest.files.Count; verified=$true} | ConvertTo-Json
