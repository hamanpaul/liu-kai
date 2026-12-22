# Decode a complete owner-marker binary without consulting or changing state.
function Read-LegacyOwnerMarker([byte[]]$Bytes) {
    $stream = [IO.MemoryStream]::new($Bytes)
    $reader = [IO.BinaryReader]::new($stream)
    if ($reader.ReadUInt32() -ne 1) { throw 'Unsupported marker version.' }
    $owner, $icon = 'owner', 'icon' | ForEach-Object {
        $length = $reader.ReadUInt32()
        if ($length -gt 32760 -or $length * 2 -gt $stream.Length - $stream.Position) { throw "Invalid $_ length." }
        [Text.Encoding]::Unicode.GetString($reader.ReadBytes($length * 2))
    }
    $enabled = $reader.ReadUInt32()
    if ($enabled -gt 1 -or $stream.Position -ne $stream.Length) { throw 'Invalid marker trailing data.' }
    return [pscustomobject]@{Owner=$owner; Icon=$icon; Enabled=$enabled}
}
