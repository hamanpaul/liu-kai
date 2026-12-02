param([Parameter(Mandatory=$true)][string]$ToolchainBin,
      [Parameter(Mandatory=$true)][string]$WorkDir)
$ErrorActionPreference='Stop'
$windowsTargetFlags = & (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$bin=(Resolve-Path -LiteralPath $ToolchainBin).Path
$compiler=(Resolve-Path -LiteralPath (Join-Path $bin 'g++.exe')).Path
$work=[IO.Path]::GetFullPath($WorkDir)
if(Test-Path -LiteralPath $work){throw 'Test directory already exists.'}
[IO.Directory]::CreateDirectory($work)|Out-Null
$results=@()
$oldPath=$env:PATH
try {
    $env:PATH=$bin+';'+$oldPath
    foreach($enabled in 0,1) {
        $name='tsf_activation_diagnostics_tests_'+$enabled
        $exe=Join-Path $work ($name+'.exe')
        & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
            ("-DLIUKAI_TSF_COLD_START_DIAGNOSTICS=$enabled") `
            (Join-Path $PSScriptRoot 'tsf_activation_diagnostics_tests.cpp') `
            -lole32 -loleaut32 -luuid -o $exe
        $compileExit=$LASTEXITCODE
        if($compileExit -ne 0){throw "Activation diagnostic test compilation failed (enabled=$enabled, exit=$compileExit)."}
        $output=& $exe
        $testExit=$LASTEXITCODE
        if($testExit -ne 0){throw "Activation diagnostic test failed (enabled=$enabled, exit=$testExit)."}
        $results+=[pscustomobject]@{
            diagnostic_enabled=$enabled
            surface='recorder'
            compile_exit=$compileExit
            test_exit=$testExit
            output=($output|Out-String).Trim()
        }
    }
    foreach($enabled in 0,1) {
        $name='tsf_uiless_input_diagnostics_'+$enabled
        $built=Join-Path $work ($name+'.exe')
        & $compiler @windowsTargetFlags -std=c++17 -O2 -static -municode `
            ("-DLIUKAI_TSF_COLD_START_DIAGNOSTICS=$enabled") `
            (Join-Path $PSScriptRoot 'tsf_uiless_input_tests.cpp') `
            -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi `
            -o $built
        $compileExit=$LASTEXITCODE
        if($compileExit -ne 0){throw "UI-less activation diagnostic integration compilation failed (enabled=$enabled, exit=$compileExit)."}
        $sandbox=Join-Path $work ('tsf-uiless-fixture-integration-'+$enabled+'-'+[Guid]::NewGuid().ToString('N'))
        [IO.Directory]::CreateDirectory($sandbox)|Out-Null
        $test=Join-Path $sandbox 'test.exe'
        Copy-Item -LiteralPath $built -Destination $test
        $dictionary=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..\assets\dictionary.tsv')).Path
        $stdout=Join-Path $sandbox 'stdout.txt';$stderr=Join-Path $sandbox 'stderr.txt'
        $child=Start-Process -FilePath $test `
            -ArgumentList @('"'+$sandbox+'"','"'+$dictionary+'"') `
            -WindowStyle Hidden -Wait -PassThru `
            -RedirectStandardOutput $stdout -RedirectStandardError $stderr
        $testExit=$child.ExitCode
        $output=if(Test-Path -LiteralPath $stdout){Get-Content -LiteralPath $stdout -Raw}else{''}
        if($null -eq $output){$output=''}
        if($testExit -ne 0){
            $failure=if(Test-Path -LiteralPath $stderr){Get-Content -LiteralPath $stderr -Raw}else{''}
            throw "UI-less activation diagnostic integration failed (enabled=$enabled, exit=$testExit): $failure"
        }
        $results+=[pscustomobject]@{
            diagnostic_enabled=$enabled
            surface='service'
            compile_exit=$compileExit
            test_exit=$testExit
            output=$output.Trim()
        }
    }
    $failedName='tsf-uiless-fixture-failed-activation-'+[Guid]::NewGuid().ToString('N')
    $failedSandbox=Join-Path $work $failedName
    [IO.Directory]::CreateDirectory($failedSandbox)|Out-Null
    $failedTest=Join-Path $failedSandbox 'test.exe'
    Copy-Item -LiteralPath (Join-Path $work 'tsf_uiless_input_diagnostics_1.exe') `
        -Destination $failedTest
    $failedStdout=Join-Path $failedSandbox 'stdout.txt'
    $failedStderr=Join-Path $failedSandbox 'stderr.txt'
    $oldFailureMode=$env:LIUKAI_TSF_TEST_FAILED_ACTIVATION
    try {
        $env:LIUKAI_TSF_TEST_FAILED_ACTIVATION='1'
        $failedChild=Start-Process -FilePath $failedTest `
            -ArgumentList @('"'+$failedSandbox+'"') `
            -WindowStyle Hidden -Wait -PassThru `
            -RedirectStandardOutput $failedStdout `
            -RedirectStandardError $failedStderr
    } finally {$env:LIUKAI_TSF_TEST_FAILED_ACTIVATION=$oldFailureMode}
    $failedTestExit=$failedChild.ExitCode
    $failedOutput=if(Test-Path -LiteralPath $failedStdout){
        Get-Content -LiteralPath $failedStdout -Raw}else{''}
    if($null -eq $failedOutput){$failedOutput=''}
    if($failedTestExit -ne 0){
        $failure=if(Test-Path -LiteralPath $failedStderr){
            Get-Content -LiteralPath $failedStderr -Raw}else{''}
        throw "Failed-activation diagnostic control failed (exit=$failedTestExit): $failure"
    }
    $results+=[pscustomobject]@{
        diagnostic_enabled=1
        surface='failed-activation'
        compile_exit=0
        test_exit=$failedTestExit
        output=$failedOutput.Trim()
    }
    $conversionBuilt=Join-Path $work 'tsf_conversion_diagnostics.exe'
    & $compiler @windowsTargetFlags -std=c++17 -O2 -static `
        '-DLIUKAI_TSF_COLD_START_DIAGNOSTICS=1' `
        (Join-Path $PSScriptRoot 'tsf_conversion_tests.cpp') `
        -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi `
        -o $conversionBuilt
    $conversionCompileExit=$LASTEXITCODE
    if($conversionCompileExit -ne 0){throw "TSF conversion diagnostic integration compilation failed (exit=$conversionCompileExit)."}
    $conversionSandbox=Join-Path $work ('tsf-conversion-diagnostics-'+[Guid]::NewGuid().ToString('N'))
    $conversionLocal=Join-Path $conversionSandbox 'local-app-data'
    [IO.Directory]::CreateDirectory($conversionLocal)|Out-Null
    $conversionTest=Join-Path $conversionSandbox 'test.exe'
    Copy-Item -LiteralPath $conversionBuilt -Destination $conversionTest
    $conversionOut=Join-Path $conversionSandbox 'stdout.txt'
    $conversionErr=Join-Path $conversionSandbox 'stderr.txt'
    $oldLocalAppData=$env:LOCALAPPDATA
    try {
        $env:LOCALAPPDATA=$conversionLocal
        $conversionChild=Start-Process -FilePath $conversionTest -WindowStyle Hidden `
            -Wait -PassThru -RedirectStandardOutput $conversionOut `
            -RedirectStandardError $conversionErr
    } finally {$env:LOCALAPPDATA=$oldLocalAppData}
    $conversionOutput=if(Test-Path -LiteralPath $conversionOut){Get-Content -LiteralPath $conversionOut -Raw}else{''}
    if($null -eq $conversionOutput){$conversionOutput=''}
    $conversionTestExit=$conversionChild.ExitCode
    if($conversionTestExit -ne 0){
        $failure=if(Test-Path -LiteralPath $conversionErr){Get-Content -LiteralPath $conversionErr -Raw}else{''}
        throw "TSF conversion diagnostic integration failed (exit=$conversionTestExit): $failure"
    }
    $summaries=@(Get-ChildItem -LiteralPath $conversionLocal -Recurse -File -Filter 'tsf-cold-start-summary-v1-*.json')
    if($summaries.Count -ne 1){throw 'TSF conversion diagnostic did not produce one process summary.'}
    $summary=Get-Content -LiteralPath $summaries[0].FullName -Raw | ConvertFrom-Json
    if($summary.inheritedOpenOrder -eq 0 -or $summary.inheritedConversionOrder -eq 0 -or
       $summary.inheritedOpenValue -ne 0 -or $summary.inheritedConversionValue -ne 1 -or
       $summary.modeEnglishTransitionTotal -lt 1 -or
       $summary.modeEnglishTransitionOrder -eq 0 -or
       $summary.modeFullwidthTransitionTotal -lt 1 -or
       $summary.modeFullwidthTransitionOrder -eq 0){
        throw 'TSF conversion diagnostic omitted inherited mode evidence.'
    }
    $results+=[pscustomobject]@{
        diagnostic_enabled=1
        surface='inheritance'
        compile_exit=$conversionCompileExit
        test_exit=$conversionTestExit
        output=$conversionOutput.Trim()
        summary_path=$summaries[0].FullName
    }
    $results|ConvertTo-Json
} finally {$env:PATH=$oldPath}
