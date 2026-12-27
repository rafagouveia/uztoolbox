param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# geometry.picture on the two boxes of the probe fixture (1 x 1 x 0.2 m, one above the other) and on a bar of 0.2 x 1 m with one bone and a clip,
# written here: at frame 1 the bar has fallen to its side.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.Drawing
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Text([string]$Name, [string]$Content) { $path = Join-Path $work $Name; [IO.File]::WriteAllText($path, $Content); return $path }
function Hash([string]$Name) { return (Get-FileHash -LiteralPath (Join-Path $work $Name)).Hash }
function Pixel([string]$Name, [int]$X, [int]$Y) {
    $picture = [System.Drawing.Bitmap]::new((Join-Path $work $Name))
    try { return $picture.GetPixel($X, $Y) } finally { $picture.Dispose() }
}
# A source document: the JSON is given with (Block type numbers) where an array stands.
$script:blocks = [IO.MemoryStream]::new()
function Block([string]$Type, [double[]]$Numbers) {
    $at = $script:blocks.Position
    foreach ($n in $Numbers) {
        [byte[]]$bytes = if ($Type -eq "f64") { [BitConverter]::GetBytes($n) } else { [BitConverter]::GetBytes([uint32]$n) }
        $script:blocks.Write($bytes, 0, $bytes.Length)
    }
    while ($script:blocks.Position % 8) { $script:blocks.WriteByte(0) }
    return @{ type = $Type; offset = $at; count = $Numbers.Count }
}
function Save-Document([string]$Name, $Scene) {
    $json = $Scene | ConvertTo-Json -Depth 16 -Compress
    while ([Text.Encoding]::UTF8.GetByteCount($json) % 8) { $json += ' ' }
    $bytes = [Text.Encoding]::UTF8.GetBytes($json)
    $path = Join-Path $work $Name
    [IO.File]::WriteAllBytes($path, [Text.Encoding]::ASCII.GetBytes('UZSOURCE') + [BitConverter]::GetBytes([uint64]$bytes.Length) + $bytes + $script:blocks.ToArray())
    $script:blocks = [IO.MemoryStream]::new()
    return $path
}
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    $boxes = Join-Path $work 'boxes.uzsource'
    function Picture([string]$Out, [string]$Scene, [string]$Cameras, [string[]]$Words) {
        return Op (@('geometry.picture', '--source', "input=$Scene", '--source', "cameras=$(Text "$Out.json" $Cameras)", '--output-dir', (Join-Path $work $Out), '--dome', '8') + $Words)
    }

    # A lens of 36 mm before a sensor of 36 mm shows 2 m at 2 m: the near side of the lower box is 100 pixels wide.
    $lens = '{"plain": {"eye": [0.5, -2, 0.1], "target": [0.5, 0, 0.1], "lens": 36, "size": [200, 200]}, "shifted": {"eye": [0.5, -2, 0.1], "target": [0.5, 0, 0.1], "lens": 36, "shift": [0.1, 0], "size": [200, 200]}, "far": {"azimuth": 0, "target": [0.5, 0.5, 0.45], "width": 2, "size": [200, 200]}}'
    Check ((Picture 'a' $boxes $lens @()) -eq 0) "the cameras run: $said"
    $rows = (Report 'a').summary.cameras
    Check (($rows.name -join ' ') -eq 'plain shifted far') 'the cameras keep the order of the file'
    Check ($rows[0].box[0] -eq 50 -and $rows[0].box[2] -eq 150 -and $rows[0].box[3] -eq 110) "a lens: $($rows[0].box)"
    Check ($rows[1].box[0] -eq 30 -and $rows[1].box[2] -eq 130 -and $rows[1].box[3] -eq 110) "a shift of a tenth: $($rows[1].box)"
    Check ($rows[2].covered_pixels -eq 4000) "a parallel camera, two bars of 100 x 20: $($rows[2].covered_pixels)"
    Check ((Picture 'b' $boxes $lens @('--threads', '3')) -eq 0 -and (Hash 'a/plain.png') -eq (Hash 'b/plain.png')) 'other threads, the same picture'

    $scene = [ordered]@{
        schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = 'Bar'
        materials = @(@{ name = 'Red'; base_color = @(1.0, 0.0, 0.0); roughness = 1.0; metallic = 0.0 })
        bones = @(@{ name = 'root'; parent = -1 }); rest = (Block 'f64' @(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1))
        meshes = @(@{ name = 'Bar'; positions = (Block 'f64' @(0, 0, 0, 0.2, 0, 0, 0.2, 0, 1, 0, 0, 1)); face_sizes = (Block 'u32' @(4)); corners = (Block 'u32' @(0, 1, 2, 3))
                materials = @(0); colors = @(); uv = @(); skin = @{ offsets = (Block 'u32' @(0, 1, 2, 3, 4)); bones = (Block 'u32' @(0, 0, 0, 0)); weights = (Block 'f64' @(1, 1, 1, 1)) } })
        clips = @(@{ name = 'fall'; fps = 30.0; frames = 1; translation = (Block 'f64' @(0, 0, 0, 0, 0, 0)); rotation = (Block 'f64' @(0, 0, 0, 1, 0, 0.7071067811865476, 0, 0.7071067811865476)) })
    }
    $bar = Save-Document 'bar.uzsource' $scene
    $view = '"azimuth": 0, "target": [0, 0, 0], "width": 2.4, "size": [240, 240]'
    $posed = "{`"rest`": {$view}, `"up`": {$view, `"clip`": `"fall`", `"frame`": 0}, `"down`": {$view, `"clip`": `"fall`", `"frame`": 1}, `"told`": {$view, `"pose`": {`"root`": {`"rotation`": [0, 0.7071067811865476, 0, 0.7071067811865476]}}}}"
    Check ((Picture 'c' $bar $posed @('--painted', '--cut-out')) -eq 0) "the poses run: $said"
    $rows = (Report 'c').summary.cameras
    Check (($rows[0].box -join ' ') -eq '120 20 140 120' -and $rows[0].covered_pixels -eq 2000) "the bar at rest: $($rows[0].box)"
    Check (($rows[2].box -join ' ') -eq '120 120 220 140' -and $rows[2].covered_pixels -eq 2000) "the bar at frame 1: $($rows[2].box)"
    Check ((Hash 'c/rest.png') -eq (Hash 'c/up.png')) 'frame 0 is the rest'
    Check ((Hash 'c/down.png') -eq (Hash 'c/told.png')) 'a place told for a bone is the same as the key of a clip'
    $red = Pixel 'c/rest.png' 130 70
    Check ($red.A -eq 255 -and $red.R -gt 5 * $red.G) "painted has the colour of the material: $red"
    Check ((Pixel 'c/rest.png' 10 10).A -eq 0) 'cut out: nothing round the figure'
    Check ((Picture 'd' $bar "{`"rest`": {$view}}" @()) -eq 0) "clay: $said"
    $grey = Pixel 'd/rest.png' 130 70
    Check ([Math]::Abs($grey.R - $grey.G) -lt 20 -and (Pixel 'd/rest.png' 10 10).R -eq 46) "clay has no colour, and a ground: $grey"

    Check ((Picture 'e' $boxes '{"away": {"eye": [0, -2, 0], "target": [0, -4, 0], "lens": 50}}' @()) -eq 2) 'a camera that sees nothing is a defect'
    foreach ($bad in @(@('{"a": {"azimuth": 0, "target": [0, 0, 0]}}', 'width|lens'), @("{`"a`": {$view, `"clip`": `"jump`"}}", 'jump'), @("{`"a`": {$view, `"clip`": `"fall`", `"frame`": 9}}", 'frame'),
            @("{`"a`": {$view, `"pose`": {`"tail`": {`"translation`": [0, 0, 0]}}}}", 'tail'), @("{`"a`": {$view, `"zoom`": 2}}", 'zoom'), @("{`"cameras`": {`"a`": {$view}}, `"hide`": [`"Hat`"]}", 'Hat'))) {
        Check ((Picture 'f' $bar $bad[0] @()) -eq 1 -and $said -match $bad[1]) "refused with a name ($($bad[1])): $said"
    }
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'f'))) 'a refused call writes nothing'
    "surface_work_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
