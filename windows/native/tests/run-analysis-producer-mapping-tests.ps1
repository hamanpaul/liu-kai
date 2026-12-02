param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [Parameter(Mandatory=$true)]
    [ValidateSet(
        'pre-ensure-known-state',
        'producer-security-before-header',
        'collector-security-before-header',
        'existing-identity-unchanged',
        'existing-wrong-identity',
        'reserved-section-producer-rejected',
        'collector-wrong-identity-last-hr'
    )]
    [string]$Case
)
$ErrorActionPreference='Stop'
$flags=& (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$bin=(Resolve-Path -LiteralPath $ToolchainBin).Path
$compiler=(Resolve-Path -LiteralPath (Join-Path $bin 'g++.exe')).Path
$work=[IO.Path]::GetFullPath($WorkDir)
if(Test-Path -LiteralPath $work){throw 'Analysis producer mapping work directory already exists.'}
[IO.Directory]::CreateDirectory($work)|Out-Null
$exe=Join-Path $work 'analysis_producer_mapping_tests.exe'
$stdout=Join-Path $work 'stdout.txt'
$stderr=Join-Path $work 'stderr.txt'
$oldPath=$env:PATH
try {
    $env:PATH=$bin+';'+$oldPath
    & $compiler @flags -std=c++17 -O2 -static `
        (Join-Path $PSScriptRoot 'analysis_producer_mapping_tests.cpp') `
        -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi -luserenv `
        -o $exe
    $compileExit=$LASTEXITCODE
    if($compileExit -ne 0){
        [pscustomobject]@{
            case=$Case
            compile_exit=$compileExit
            test_exit=$null
            outcome='COMPILE_FAILED'
            work_dir=$work
            output=''
            failure=''
        }|ConvertTo-Json
        exit $compileExit
    }
    $child=Start-Process -FilePath $exe `
        -ArgumentList @('"'+$Case+'"') `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr
    $testExit=$child.ExitCode
    $output=if(Test-Path -LiteralPath $stdout){
        Get-Content -LiteralPath $stdout -Raw
    }else{''}
    if($null -eq $output){$output=''}
    $failure=if(Test-Path -LiteralPath $stderr){
        Get-Content -LiteralPath $stderr -Raw
    }else{''}
    if($null -eq $failure){$failure=''}
    [pscustomobject]@{
        case=$Case
        compile_exit=$compileExit
        test_exit=$testExit
        outcome=if($testExit -eq 0){
            'PASS'
        }elseif($testExit -eq 77){
            'NOT_COVERED'
        }else{
            'FAIL'
        }
        work_dir=$work
        output=$output.Trim()
        failure=$failure.Trim()
    }|ConvertTo-Json
    if($testExit -ne 0){exit $testExit}
} finally {$env:PATH=$oldPath}
