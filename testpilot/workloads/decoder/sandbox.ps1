param([Parameter(Mandatory)][string]$Packet, [Parameter(Mandatory)][string]$Guest)
$ErrorActionPreference = 'Stop'
$wsb = (Resolve-Path -LiteralPath $env:LIUKAI_WSB).Path
if ($wsb -ine "$env:LOCALAPPDATA\Microsoft\WindowsApps\wsb.exe") { throw 'Expected Windows Sandbox CLI.' }
$list = & $wsb list --raw | ConvertFrom-Json
if ($LASTEXITCODE -or $null -eq $list.WindowsSandboxEnvironments -or $list.WindowsSandboxEnvironments.Count) {
    throw 'Need an empty Windows Sandbox inventory.'
}
if ((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory * 1KB -lt 40GB -or (Get-PSDrive D).Free -lt 120GB) {
    throw 'Insufficient headroom for an isolated Windows Sandbox.'
}
$id = [guid]::NewGuid().ToString()
$read = [Security.SecurityElement]::Escape($Packet)
$write = [Security.SecurityElement]::Escape($Guest)
$config = "<Configuration><vGPU>Disable</vGPU><Networking>Disable</Networking><ClipboardRedirection>Disable</ClipboardRedirection><MemoryInMB>4096</MemoryInMB><MappedFolders>" +
    "<MappedFolder><HostFolder>$read</HostFolder><SandboxFolder>C:\Packet</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>" +
    "<MappedFolder><HostFolder>$write</HostFolder><SandboxFolder>C:\Results</SandboxFolder><ReadOnly>false</ReadOnly></MappedFolder>" +
    "</MappedFolders></Configuration>"
Set-Content -LiteralPath (Join-Path (Split-Path $Guest) 'sandbox-id.txt') -Value $id
$started = & $wsb start --id $id --config $config --raw | ConvertFrom-Json
if ($LASTEXITCODE -or $started.Id -ne $id) { throw 'Sandbox start failed.' }
try {
    Start-Process -FilePath $wsb -WindowStyle Hidden -ArgumentList @('connect','--id',$id)
    $ready = $false
    for ($i = 0; $i -lt 45; ++$i) {
        Start-Sleep -Seconds 2
        $probe = & $wsb exec --id $id --run-as ExistingLogin --command 'powershell.exe -NoProfile -Command "if (-not (Get-Process explorer -ErrorAction Ignore)) { exit 1 }"' --raw 2>$null
        if ($LASTEXITCODE -eq 0 -and ($probe | ConvertFrom-Json).ExitCode -eq 0) { $ready = $true; break }
    }
    if (!$ready) { throw 'Sandbox desktop did not become ready.' }
    $command = 'powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File C:\Packet\guest.ps1'
    $result = & $wsb exec --id $id --run-as ExistingLogin --command $command --raw | ConvertFrom-Json
    if ($LASTEXITCODE -or $result.ExitCode -ne 0) { throw 'See sandbox guest logs.' }
} finally {
    & $wsb stop --id $id --raw
    if ($LASTEXITCODE) { throw "Failed to stop owned sandbox $id." }
}
