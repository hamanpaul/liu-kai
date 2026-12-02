param([Parameter(Mandatory=$true)][string]$ToolchainBin,
      [Parameter(Mandatory=$true)][string]$WorkDir,
      [ValidateSet('stale-composition-only','focus-switch-only','focus-roundtrip-only','host-terminated-focus-only','settings-reload-focus-switch-only')]
      [string]$Scenario='stale-composition-only')
$ErrorActionPreference='Stop'
$flags = & (Join-Path $PSScriptRoot '../windows-target-flags.ps1')
$compiler=Join-Path (Resolve-Path -LiteralPath $ToolchainBin).Path 'g++.exe'
$work=[IO.Path]::GetFullPath($WorkDir)
if(Test-Path -LiteralPath $work){throw 'Test directory already exists.'}
[IO.Directory]::CreateDirectory($work)|Out-Null
$source=Join-Path $PSScriptRoot 'tsf_uiless_input_tests.cpp'
$exe=Join-Path $work 'tsf_stale_composition_tests.exe'
& $compiler @flags -std=c++17 -O2 -static -municode $source `
    -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi -o $exe
if($LASTEXITCODE -ne 0){throw 'TSF stale composition fixture compilation failed.'}

$sandbox=Join-Path $work ('tsf-uiless-fixture-'+$Scenario+'-'+[Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($sandbox)|Out-Null
$test=Join-Path $sandbox 'test.exe'
Copy-Item -LiteralPath $exe -Destination $test
$hash=(Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
if((Get-FileHash -LiteralPath $test -Algorithm SHA256).Hash -cne $hash){
    throw 'Fixture executable copy mismatch.'
}
$stdout=Join-Path $sandbox 'stdout.txt'
$stderr=Join-Path $sandbox 'stderr.txt'
$arguments='"'+$sandbox+'" --'+$Scenario
$child=Start-Process -FilePath $test -ArgumentList $arguments -WorkingDirectory $sandbox `
    -WindowStyle Hidden -Wait -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
$output=if(Test-Path -LiteralPath $stdout){Get-Content -LiteralPath $stdout -Raw}else{''}
if($null -eq $output){$output=''}
$failure=if(Test-Path -LiteralPath $stderr){Get-Content -LiteralPath $stderr -Raw}else{''}
$expected=if($Scenario -ceq 'settings-reload-focus-switch-only'){
    'Settings reload focus-switch fixture consumed Shift+Comma consistently'
}elseif($Scenario -ceq 'host-terminated-focus-only'){
    'Host-terminated focus fixture committed only the new document input'
}elseif($Scenario -ceq 'focus-switch-only'){
    'Focus-switch fixture committed only the new document input'
}elseif($Scenario -ceq 'focus-roundtrip-only'){
    'Focus roundtrip fixture preserved original document roots'
}else{
    'Cross-context composition fixture kept a new key in its own context'
}
if($child.ExitCode -ne 0 -or $output.Trim() -cne $expected){
    throw ('TSF context boundary fixture failed: '+$failure)
}
[pscustomobject]@{
    fixture=$Scenario
    source_sha256=(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
    executable_sha256=$hash.ToLowerInvariant()
    test_sandbox=$sandbox
    result=$output.Trim()
}|ConvertTo-Json
