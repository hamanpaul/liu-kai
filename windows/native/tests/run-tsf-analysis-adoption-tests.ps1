param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [string]$Case=''
)
$ErrorActionPreference='Stop'
$flags=& (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$bin=(Resolve-Path -LiteralPath $ToolchainBin).Path
$compiler=(Resolve-Path -LiteralPath (Join-Path $bin 'g++.exe')).Path
$work=[IO.Path]::GetFullPath($WorkDir)
if(Test-Path -LiteralPath $work){throw 'Analysis adoption work directory already exists.'}
[IO.Directory]::CreateDirectory($work)|Out-Null
$exe=Join-Path $work 'tsf_analysis_adoption_tests.exe'
$oldPath=$env:PATH
try {
    $env:PATH=$bin+';'+$oldPath
    & $compiler @flags -std=c++17 -O2 -static -municode `
        (Join-Path $PSScriptRoot 'tsf_analysis_adoption_tests.cpp') `
        -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi `
        -o $exe
    $compileExit=$LASTEXITCODE
    if($compileExit -ne 0){
        throw "TSF analysis adoption test compilation failed: $compileExit"
    }
    $sandbox=Join-Path $work (
        'tsf-analysis-adoption-'+[Guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($sandbox)|Out-Null
    $test=Join-Path $sandbox 'test.exe'
    Copy-Item -LiteralPath $exe -Destination $test
    $stdout=Join-Path $sandbox 'stdout.txt'
    $stderr=Join-Path $sandbox 'stderr.txt'
    $arguments=@('"'+$sandbox+'"')
    if($Case){$arguments+=('"'+$Case+'"')}
    $child=Start-Process -FilePath $test `
        -ArgumentList $arguments `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr
    $output=if(Test-Path -LiteralPath $stdout){
        Get-Content -LiteralPath $stdout -Raw}else{''}
    if($null -eq $output){$output=''}
    $failure=if(Test-Path -LiteralPath $stderr){
        Get-Content -LiteralPath $stderr -Raw}else{''}
    if($child.ExitCode -ne 0){
        throw "TSF analysis adoption tests failed: $failure"
    }
    [pscustomobject]@{
        compile_exit=$compileExit
        test_exit=$child.ExitCode
        sandbox=$sandbox
        output=$output.Trim()
    }|ConvertTo-Json
} finally {$env:PATH=$oldPath}
