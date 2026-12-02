param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$WorkDir
)
$ErrorActionPreference='Stop'
$native=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$flags=& (Join-Path $native 'windows-target-flags.ps1')
$bin=(Resolve-Path -LiteralPath $ToolchainBin).Path
$compiler=(Resolve-Path -LiteralPath (Join-Path $bin 'g++.exe')).Path
$work=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
if(Test-Path -LiteralPath $work){throw 'Contract work directory already exists.'}
[IO.Directory]::CreateDirectory($work)|Out-Null
$oldPath=$env:PATH
try {
    $env:PATH=$bin+';'+$oldPath
    $results=@()
    foreach($name in @('activation-contract','test-manager','language-bar')) {
        $contract=$name -ceq 'activation-contract'
        $prefix=if($contract){'tsf-contract-fixture-'}
            elseif($name -ceq 'test-manager'){'tsf-test-manager-fixture-'}
            else{'tsf-language-fixture-'}
        $fixture=Join-Path $work ($prefix+[Guid]::NewGuid().ToString('N'))
        [IO.Directory]::CreateDirectory($fixture)|Out-Null
        $source=if($contract){'tsf_activation_contract_tests.cpp'}
            elseif($name -ceq 'test-manager'){'tsf_test_manager_tests.cpp'}
            else{'tsf_language_bar_tests.cpp'}
        $executableName=if($contract){'tsf-contract-fixture-test.exe'}else{'test.exe'}
        $exe=Join-Path $fixture $executableName
        $extra=@()
        if($contract){$extra+=@('-municode')}
        & $compiler @flags -std=c++17 -O2 -static @extra `
            (Join-Path $PSScriptRoot $source) `
            -lole32 -loleaut32 -luuid -lgdi32 -ladvapi32 -lbcrypt -lshlwapi -o $exe
        if($LASTEXITCODE -ne 0){throw "Contract compilation failed: $name"}
        $pi=New-Object Diagnostics.ProcessStartInfo
        $pi.FileName=$exe;$pi.WorkingDirectory=$fixture
        $pi.Arguments=if($contract){'"'+$fixture.TrimEnd([char[]]@('\'))+'"'}else{''}
        $pi.UseShellExecute=$false;$pi.CreateNoWindow=$true
        $pi.RedirectStandardOutput=$true;$pi.RedirectStandardError=$true
        $pi.EnvironmentVariables['LOCALAPPDATA']=Join-Path $fixture 'local-app-data'
        $child=[Diagnostics.Process]::Start($pi);$null=$child.Handle
        $stdout=$child.StandardOutput.ReadToEndAsync()
        $stderr=$child.StandardError.ReadToEndAsync()
        if(-not $child.WaitForExit(45000)){$child.Kill();throw "Owned contract fixture timed out: $name"}
        [IO.File]::WriteAllText((Join-Path $fixture 'stdout.txt'),$stdout.Result,[Text.UTF8Encoding]::new($false))
        [IO.File]::WriteAllText((Join-Path $fixture 'stderr.txt'),$stderr.Result,[Text.UTF8Encoding]::new($false))
        if($child.ExitCode -ne 0){throw "Contract fixture failed: $name`n$($stdout.Result)`n$($stderr.Result)"}
        $results+=@([pscustomobject]@{
            fixture=$name;compile_exit=0;test_exit=$child.ExitCode;directory=$fixture
            scope=if($contract){'Service activation with owned mock COM managers'}
                elseif($name -ceq 'test-manager'){'Owned key manager lifetime, identity and preserved keys'}
                else{'Simulated key manager with real TSF edits and language bar'}
            actual_windows_key_delivery_tested=$false
        })
    }
    $results|ConvertTo-Json
} finally {$env:PATH=$oldPath}
