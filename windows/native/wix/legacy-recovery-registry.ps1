# Narrow registry leaf primitives. Callers must hold the product lifecycle locks,
# verify current-user/machine state, retain a durable backup, and pass a handle
# to the exact verified parent. No recursive deletion or parent removal.
function Test-LegacyRegistryLeaf {
    param([Parameter(Mandatory=$true)]$Parent, [Parameter(Mandatory=$true)][string]$Leaf,
          [Parameter(Mandatory=$true)][string]$ValueName, [Parameter(Mandatory=$true)][string]$Kind,
          [Parameter(Mandatory=$true)]$Value)
    if ($Leaf -match '[\\/]' -or $Leaf -in '.', '..') { throw 'Invalid registry leaf.' }
    $key = $Parent.OpenSubKey($Leaf)
    if ($null -eq $key) { return 'absent' }
    try {
        $names = @($key.GetValueNames())
        if ($key.SubKeyCount -ne 0 -or $names.Count -ne 1 -or $names[0] -cne $ValueName -or
            $key.GetValueKind($ValueName).ToString() -cne $Kind) { return 'different' }
        $actual = $key.GetValue($ValueName)
        $same = if ($Kind -ceq 'Binary') {
            $Value -is [byte[]] -and [Convert]::ToBase64String($actual) -ceq [Convert]::ToBase64String($Value)
        } else { $Kind -ceq 'DWord' -and $actual -eq $Value }
        if ($same) { return 'matches' }
        return 'different'
    } finally { $key.Dispose() }
}
function Remove-LegacyRegistryLeafIfUnchanged {
    param($Parent, [string]$Leaf, [string]$ValueName, [string]$Kind, $Value)
    if ((Test-LegacyRegistryLeaf @PSBoundParameters) -cne 'matches') { throw 'Registry leaf changed before deletion.' }
    $Parent.DeleteSubKey($Leaf)
    if ((Test-LegacyRegistryLeaf @PSBoundParameters) -cne 'absent') { throw 'Registry leaf deletion not verified.' }
}
function Restore-LegacyRegistryLeafIfUnchanged {
    param($Parent, [string]$Leaf, [string]$ValueName, [string]$Kind, $Value)
    $state = Test-LegacyRegistryLeaf @PSBoundParameters
    if ($state -ceq 'matches') { return }
    if ($state -cne 'absent') { throw 'Registry leaf changed; refusing to overwrite.' }
    $key = $Parent.CreateSubKey($Leaf)
    if ($null -eq $key) { throw 'Cannot restore registry leaf.' }
    try {
        if ($key.SubKeyCount -ne 0 -or $key.ValueCount -ne 0) { throw 'Registry leaf appeared during restoration.' }
        $key.SetValue($ValueName, $Value, $Kind)
        $key.Flush()
    } finally { $key.Dispose() }
    if ((Test-LegacyRegistryLeaf @PSBoundParameters) -cne 'matches') { throw 'Registry leaf restoration not verified.' }
}
