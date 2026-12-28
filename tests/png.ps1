# Read by the tests with `. png.ps1`: System.Drawing reads a picture on Windows only.

# Colours of an 8-bit grey, RGB or RGBA PNG without interlace, by 'x,y'.
function Read-Png([string]$Path) {
    $png = [IO.File]::ReadAllBytes($Path)
    $width = [int]$png[18] * 256 + $png[19]; $height = [int]$png[22] * 256 + $png[23]
    $channels = @{ 0 = 1; 2 = 3; 6 = 4 }[[int]$png[25]]
    if ($png[24] -ne 8 -or $null -eq $channels -or $png[28] -ne 0) { throw 'an 8-bit grey, RGB or RGBA PNG without interlace is expected' }
    $packed = [IO.MemoryStream]::new()
    for ($at = 8; $at -lt $png.Length; $at += 12 + $length) {
        $length = ([int]$png[$at] -shl 24) + ([int]$png[$at + 1] -shl 16) + ([int]$png[$at + 2] -shl 8) + $png[$at + 3]
        if ([Text.Encoding]::ASCII.GetString($png, $at + 4, 4) -eq 'IDAT') { $packed.Write($png, $at + 8, $length) }
    }
    $packed.Position = 0
    $lines = [IO.MemoryStream]::new()
    [IO.Compression.ZLibStream]::new($packed, [IO.Compression.CompressionMode]::Decompress).CopyTo($lines)
    $lines = $lines.ToArray()
    $stride = $width * $channels
    $above = [int[]]::new($stride)
    $pixels = @{}
    for ($y = 0; $y -lt $height; $y++) {
        $filter = $lines[$y * ($stride + 1)]
        $row = [int[]]::new($stride)
        for ($i = 0; $i -lt $stride; $i++) {
            $a = if ($i -ge $channels) { $row[$i - $channels] } else { 0 }
            $c = if ($i -ge $channels) { $above[$i - $channels] } else { 0 }
            $b = $above[$i]
            $guess = switch ($filter) {
                0 { 0 } 1 { $a } 2 { $b } 3 { ($a + $b) -shr 1 }
                4 { $p = $a + $b - $c; $pa = [Math]::Abs($p - $a); $pb = [Math]::Abs($p - $b); $pc = [Math]::Abs($p - $c)
                    if ($pa -le $pb -and $pa -le $pc) { $a } elseif ($pb -le $pc) { $b } else { $c } }
            }
            $row[$i] = ($lines[$y * ($stride + 1) + 1 + $i] + $guess) -band 0xFF
        }
        for ($x = 0; $x -lt $width; $x++) {
            $r = $row[$x * $channels]
            $g = if ($channels -ge 3) { $row[$x * $channels + 1] } else { $r }
            $b = if ($channels -ge 3) { $row[$x * $channels + 2] } else { $r }
            $alpha = if ($channels -eq 4) { $row[$x * $channels + 3] } else { 255 }
            $pixels["$x,$y"] = [Drawing.Color]::FromArgb($alpha, $r, $g, $b)
        }
        $above = $row
    }
    return @{ W = $width; H = $height; P = $pixels }
}
