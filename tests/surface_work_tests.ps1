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

    # The light of a camera: the bare colour, the same light from every side, and one lamp low from the left.
    $views = (@('studio', 'rake', 'flat', 'unlit') | ForEach-Object { "`"$_`": {$view, `"light`": `"$_`"}" }) -join ', '
    Check ((Picture 'g' $bar "{$views}" @('--painted', '--cut-out')) -eq 0) "the lights run: $said"
    Check ((Hash 'g/studio.png') -eq (Hash 'c/rest.png')) 'studio is the light without a word'
    foreach ($even in 'flat', 'unlit') { $at = Pixel "g/$even.png" 130 70; Check ($at.R -eq 255 -and $at.G -eq 0) "$even has the bare colour where nothing stands before it: $at" }
    $views = (@('rake', 'flat', 'unlit') | ForEach-Object { "`"$_`": {`"azimuth`": 0, `"elevation`": 90, `"target`": [0.5, 0.5, 0.5], `"width`": 2.4, `"size`": [240, 240], `"light`": `"$_`"}" }) -join ', '
    Check ((Picture 'h' $boxes "{$views}" @('--cut-out')) -eq 0) "the lights over two boxes run: $said"
    $lit = @{}; foreach ($name in 'rake', 'flat', 'unlit') { $lit[$name] = (Pixel "h/$name.png" 120 120).R }
    Check ($lit.unlit -ge $lit.flat -and $lit.flat -gt $lit.rake) "a level face is darkest under a low lamp: $($lit.unlit) $($lit.flat) $($lit.rake)"

    Check ((Picture 'e' $boxes '{"away": {"eye": [0, -2, 0], "target": [0, -4, 0], "lens": 50}}' @()) -eq 2) 'a camera that sees nothing is a defect'
    foreach ($bad in @(@('{"a": {"azimuth": 0, "target": [0, 0, 0]}}', 'width|lens'), @("{`"a`": {$view, `"clip`": `"jump`"}}", 'jump'), @("{`"a`": {$view, `"clip`": `"fall`", `"frame`": 9}}", 'frame'),
            @("{`"a`": {$view, `"pose`": {`"tail`": {`"translation`": [0, 0, 0]}}}}", 'tail'), @("{`"a`": {$view, `"zoom`": 2}}", 'zoom'), @("{`"a`": {$view, `"light`": `"moon`"}}", 'light'), @("{`"a`": {$view, `"light`": `"flat`", `"key`": [0, 0, 1]}}", 'key'), @("{`"cameras`": {`"a`": {$view}}, `"hide`": [`"Hat`"]}", 'Hat'))) {
        Check ((Picture 'f' $bar $bad[0] @()) -eq 1 -and $said -match $bad[1]) "refused with a name ($($bad[1])): $said"
    }
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'f'))) 'a refused call writes nothing'

    # geometry.lay_on: a net of four points over a floor of 2 x 2 m, two of them 100 mm over it and two 20 mm under it.
    function Positions([string]$Out) {
        [byte[]]$bytes = [IO.File]::ReadAllBytes((Join-Path $work $Out 'laid.uzsource'))
        $length = [int][BitConverter]::ToUInt64($bytes, 8)
        $where = ([Text.Encoding]::UTF8.GetString($bytes, 16, $length) | ConvertFrom-Json -AsHashtable -Depth 32).meshes[0].positions
        return @(0..($where.count - 1) | ForEach-Object { [BitConverter]::ToDouble($bytes, 16 + $length + $where.offset + 8 * $_) })
    }
    function Sheet([string]$Name, [double[]]$Points, [double[]]$Corners) {
        return Save-Document "$Name.uzsource" ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = $Name; materials = @(); bones = @(); clips = @()
                meshes = @(@{ name = $Name; positions = (Block 'f64' $Points); face_sizes = (Block 'u32' (@(4) * ($Corners.Count / 4))); corners = (Block 'u32' $Corners); materials = @(); colors = @(); uv = @() }) })
    }
    function Lay([string]$Out, [string]$Mesh, [string]$Target, [string]$How) {
        return Op @('geometry.lay_on', '--source', "input=$Mesh", '--source', "target=$Target", '--source', "how=$(Text "$Out.json" $How)", '--output-dir', (Join-Path $work $Out))
    }
    function Heights([string]$Out) { $p = Positions $Out; return (@($p[2], $p[5], $p[8], $p[11]) | ForEach-Object { "$([Math]::Round($_, 9))" }) -join ' ' }
    $floor = Sheet 'Floor' @(-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0) @(0, 1, 2, 3)
    $tilt = [Math]::Tan(20 * [Math]::PI / 180)
    $slope = Sheet 'Slope' @(-2, -2, (-2 * $tilt), 2, -2, (-2 * $tilt), 2, 2, (2 * $tilt), -2, 2, (2 * $tilt)) @(0, 1, 2, 3)
    $wall = Sheet 'Wall' @(-3, 0, -3, 3, 0, -3, 3, 0, 3, -3, 0, 3) @(0, 1, 2, 3)
    $net = Sheet 'Net' @(-0.5, -0.5, 0.1, 0.5, -0.5, 0.1, 0.5, 0.5, -0.02, -0.5, 0.5, -0.02) @(0, 1, 2, 3)
    foreach ($case in @(@('on', '{}', '0 0 0 0'), @('gap', '{"distance": 0.05}', '0.05 0.05 -0.05 -0.05'), @('out', '{"side": "outside", "distance": 0.05}', '0.1 0.1 0.05 0.05'),
            @('above', '{"side": "above", "distance": 0.05}', '0.05 0.05 0.05 0.05'), @('axis', '{"way": "axis", "axis": [0, 0, -3]}', '0 0 0 0'),
            @('ahead', '{"way": "axis", "axis": [0, 0, -1], "back": false}', '0 0 -0.02 -0.02'), @('reach', '{"limit": 0.05}', '0.1 0.1 0 0'),
            @('part', '{"region": {"schema": "uzasset.region/1", "places": [{"box": [[-1, -1, -1], [0, 1, 1]]}]}}', '0 0.1 -0.02 0'))) {
        Check ((Lay $case[0] $net $floor $case[1]) -eq 0) "$($case[0]): $said"
        Check ((Heights $case[0]) -eq $case[2]) "$($case[0]): $(Heights $case[0])"
    }
    # Over a roof of two slopes, 1 mm from its ridge: along the slope with flat, nearly straight up with smooth.
    $roof = Sheet 'Roof' @(-1, -1, 0, 0, -1, 1, 0, 1, 1, -1, 1, 0, 1, -1, 0, 1, 1, 0) @(0, 1, 2, 3, 1, 4, 5, 2)
    $over = Sheet 'Over' @(-0.001, -0.5, 1.2, -0.001, 0.5, 1.2, -0.0012, 0.5, 1.2, -0.0012, -0.5, 1.2) @(0, 1, 2, 3)
    foreach ($case in @(@('flat', 0.0707107), @('smooth', 0.0001))) {
        $null = Lay "roof-$($case[0])" $over $roof "{`"way`": `"axis`", `"axis`": [0, 0, -1], `"side`": `"above`", `"distance`": 0.1, `"normal`": `"$($case[0])`"}"
        $x = [Math]::Abs(-0.001 - (Positions "roof-$($case[0])")[0])
        Check ([Math]::Abs($x - $case[1]) -lt 0.0001) "over the ridge, $($case[0]): $x"
    }
    $said = (Report 'reach').summary
    Check ($said.out_of_reach -eq 2 -and $said.moved -eq 2 -and $said.off -eq 0) "the limit holds two points: $($said | ConvertTo-Json)"
    # Between two walls 6 mm apart, facing each other, no point is 5 mm from both.
    $walls = Sheet 'Walls' @(-0.003, -1, -1, -0.003, 1, -1, -0.003, 1, 1, -0.003, -1, 1, 0.003, -1, -1, 0.003, -1, 1, 0.003, 1, 1, 0.003, 1, -1) @(0, 1, 2, 3, 4, 5, 6, 7)
    $between = Sheet 'Between' @(0.001, -0.1, 0, 0.001, 0.1, 0, 0.001, 0.1, 0.1, 0.001, -0.1, 0.1) @(0, 1, 2, 3)
    Check ((Lay 'narrow' $between $walls '{"side": "outside", "distance": 0.005}') -eq 2 -and (Report 'narrow').summary.off -eq 4) "no room is a defect: $said"
    Check ((Lay 'none' $net $floor '{"region": {"schema": "uzasset.region/1", "places": [{"box": [[5, 5, 5], [6, 6, 6]]}]}}') -eq 2) 'an empty region is a defect'
    foreach ($bad in @(@('{"way": "axis"}', 'axis'), @('{"axis": [0, 0, 1]}', 'axis'), @('{"distance": -1}', 'distance'), @('{"smooth": 1.5}', 'smooth'), @('{"offset": 1}', 'offset'), @('{"normal": "flat"}', 'normal'), @('{"side": "above", "normal": "round"}', 'normal'), @('{"target": "Hat"}', 'Hat'), @('{"way": "axis", "axis": [0, 0, 0]}', 'axis|direction'))) {
        Check ((Lay 'refused' $net $floor $bad[0]) -eq 1 -and $said -match $bad[1]) "refused with a name ($($bad[1])): $said"
    }
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'refused'))) 'a refused lay writes nothing'

    # geometry.cut and geometry.cut_with: a box of 1 m and a star with corners that turn inwards, cut in two closed halves.
    function Prism([string]$Name, [double[]]$Ring, [double]$Low, [double]$High) {
        $n = $Ring.Count / 2
        $points = foreach ($z in $Low, $High) { for ($i = 0; $i -lt $n; $i++) { $Ring[2 * $i]; $Ring[2 * $i + 1]; $z } }
        $corners = @(($n - 1)..0) + @($n..(2 * $n - 1)) + @(for ($i = 0; $i -lt $n; $i++) { $j = ($i + 1) % $n; $i; $j; $n + $j; $n + $i })
        return Save-Document "$Name.uzsource" ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = $Name; materials = @(); bones = @(); clips = @()
                meshes = @(@{ name = $Name; positions = (Block 'f64' $points); face_sizes = (Block 'u32' (@($n, $n) + @(4) * $n)); corners = (Block 'u32' $corners); materials = @(); colors = @(); uv = @() }) })
    }
    function Cut([string]$Out, [string]$Mesh, [string]$How, [string]$Tool) {
        $words = @("geometry.cut$(if ($Tool) { '_with' })", '--source', "input=$Mesh") + $(if ($Tool) { @('--source', "tool=$Tool") }) + @('--source', "how=$(Text "$Out.json" $How)", '--output-dir', (Join-Path $work $Out))
        return Op $words
    }
    $box = Prism 'Box' @(-0.5, -0.5, 0.5, -0.5, 0.5, 0.5, -0.5, 0.5) -0.5 0.5
    $star = Prism 'Star' @(0.6, 0, 0.1, 0.1, 0, 0.6, -0.1, 0.1, -0.6, 0, -0.1, -0.1, 0, -0.6, 0.1, -0.1) -0.4 0.4
    $rod = Prism 'Rod' @(-0.25, -0.25, 0.25, -0.25, 0.25, 0.25, -0.25, 0.25) -1 1
    foreach ($case in @(@('middle', $box, '{"point": [0, 0, 0.25], "normal": [0, 0, 2]}', $null, 0.25, 0.75), @('corners', $box, '{"point": [0, 0, 0], "normal": [1, 1, 0]}', $null, 0.5, 0.5),
            @('star', $star, '{"point": [0, 0, 0], "normal": [0, 1, 0]}', $null, 0.096, 0.096), @('rod', $box, '{}', $rod, 0.75, 0.25))) {
        Check ((Cut $case[0] $case[1] $case[2] $case[3]) -eq 0) "$($case[0]): $said"
        $said = (Report $case[0]).summary
        foreach ($half in @(@('front', $case[4]), @('behind', $case[5]))) {
            $h = $said.halves[$half[0]]
            Check ([Math]::Abs($h.volume_m3 - $half[1]) -lt 1e-6 -and $h.open_edges -eq 0 -and $h.edges_of_more_than_two_faces -eq 0) "$($case[0]) $($half[0]): $($h | ConvertTo-Json)"
        }
        Check ($said.volume_off -lt 1e-12 -and $said.folded_area_m2 -lt 1e-12) "$($case[0]): the halves are the whole"
    }
    Check ((Report 'middle').summary.tries -eq 1 -and (Report 'corners').summary.tries -gt 1) 'a plane through the corners is a tie and moves by less than 0.001 mm'
    Check ((Cut 'past' $box '{"point": [0, 0, 3], "normal": [0, 0, 1]}') -eq 2) 'a cut that goes past is a defect'
    Check ((Cut 'open' $floor '{"point": [0, 0, 0], "normal": [1, 0, 0]}') -eq 1 -and $said -match 'not closed') "an open mesh is refused: $said"
    Check ((Cut 'opentool' $box '{}' $floor) -eq 1 -and $said -match 'tool is not closed') "an open tool is refused: $said"
    Check ((Cut 'nonormal' $box '{"point": [0, 0, 0], "normal": [0, 0, 0]}') -eq 1 -and $said -match 'normal') "no normal is refused: $said"

    # geometry.tangents: a sheet of two squares that share their middle edge, the right one with its UV mirrored.
    function Sheet([string]$Name, [double[]]$Uv, [double[]]$Tangents) {
        $mesh = @{ name = 'Sheet'; positions = (Block 'f64' @(0, 0, 0, 1, 0, 0, 2, 0, 0, 0, 1, 0, 1, 1, 0, 2, 1, 0)); face_sizes = (Block 'u32' @(4, 4)); corners = (Block 'u32' @(0, 1, 4, 3, 1, 2, 5, 4))
            materials = @(); colors = @(); uv = @(if ($Uv) { @{ name = 'UVMap'; values = (Block 'f64' $Uv) } }) }
        if ($Tangents) { $mesh.corner_tangents = Block 'f64' $Tangents }
        return Save-Document "$Name.uzsource" ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = $Name; materials = @(); bones = @(); clips = @(); meshes = @($mesh) })
    }
    function Tangents([string]$Out, [string]$Sheet) { return Op @('geometry.tangents', '--source', "input=$Sheet", '--output-dir', (Join-Path $work $Out)) }
    $uv = @(0, 0, 1, 0, 1, 1, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1)
    $right = @(1, 0, 0, 1) * 4 + @(-1, 0, 0, -1) * 4
    Check ((Tangents 'made' (Sheet 'Made' $uv)) -eq 0) "tangents made here, one half mirrored in the UV: $said"
    Check ((Tangents 'own' (Sheet 'Own' $uv $right)) -eq 0 -and (Report 'own').summary.meshes[0].tangents -eq 'of the file') "tangents of the file: $said"
    foreach ($case in @(@('zero', 4, 0, 'missing'), @('side', 7, 0, 'missing'), @('hand', 3, -1, 'mirrored'))) {
        $wrong = @($right); $wrong[$case[1]] = $case[2]
        Check ((Tangents $case[0] (Sheet "S-$($case[0])" $uv $wrong)) -eq 2) "planted $($case[0]) is a defect: $said"
        $bad = @(Get-Content -LiteralPath (Join-Path $work "$($case[0])/bad.json") -Raw | ConvertFrom-Json)
        Check ($bad.Count -eq 1 -and $bad[0].what -eq $case[3] -and $bad[0].face -eq 0 -and $bad[0].corner -eq [Math]::Floor($case[1] / 4)) "$($case[0]) is named: $($bad | ConvertTo-Json)"
    }
    Check ((Tangents 'nouv' (Sheet 'NoUv' $null)) -eq 1 -and $said -match 'no UV') "a mesh without a UV is refused: $said"
    # geometry.subdivide: the corner of a cube goes to half its place on the limit; a cube of 1 m keeps its symmetry. geometry.shell: a sheet of 2 x 1 m.
    function Grow([string]$Op, [string]$Out, [string]$Source, [string]$How) {
        Set-Content -LiteralPath (Join-Path $work "$Out.json") -Value $How -NoNewline
        return Op @($Op, '--source', "input=$Source", '--source', "how=$(Join-Path $work "$Out.json")", '--output-dir', (Join-Path $work $Out))
    }
    $cube = Save-Document 'Cube.uzsource' ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = 'Cube'; materials = @(); bones = @(); clips = @(); meshes = @(@{
        name = 'Cube'; positions = (Block 'f64' @(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1, 0, 1, 1)); face_sizes = (Block 'u32' @(4, 4, 4, 4, 4, 4))
        corners = (Block 'u32' @(0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7)); materials = @(); colors = @(); uv = @() }) })
    Check ((Grow 'geometry.subdivide' 'net' $cube '{"limit": false}') -eq 0) "a cube, one level: $said"
    $after = (Report 'net').summary.after
    Check ($after.vertices -eq 26 -and $after.faces -eq 24 -and [Math]::Abs($after.size_m[0] - 1) -lt 1e-12) "26 points, 24 faces, the middles of the faces stay: $($after | ConvertTo-Json)"
    Check ((Grow 'geometry.subdivide' 'limit' $cube '{"levels": 1}') -eq 0) "a cube on the limit: $said"
    $after = (Report 'limit').summary.after
    Check ([Math]::Abs($after.size_m[2] - 2 * (8 + 6 + 10 / 9) / 36) -lt 1e-12) "the middle of a face on the limit: $($after.size_m)"
    Check ((Grow 'geometry.subdivide' 'three' $cube '{"levels": 3}') -eq 0 -and (Report 'three').summary.after.vertices -eq 386) "three levels: $said"
    $flat = Sheet 'Flat' $uv
    Check ((Grow 'geometry.subdivide' 'kept' $flat '{"levels": 2, "border": "keep"}') -eq 0) "a sheet with its border kept: $said"
    $after = (Report 'kept').summary.after
    Check ($after.faces -eq 32 -and [Math]::Abs($after.area_m2 - 2) -lt 1e-12) "the area stays: $($after | ConvertTo-Json)"
    Check ((Grow 'geometry.subdivide' 'round' $flat '{"levels": 2}') -eq 0 -and (Report 'round').summary.after.area_m2 -lt 1.9) "a smooth border rounds the corners: $said"
    Check ((Grow 'geometry.subdivide' 'wrong' $flat '{"levels": 9}') -eq 1 -and $said -match 'levels') "nine levels are refused: $said"
    $torn = Save-Document 'Torn.uzsource' ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = 'Torn'; materials = @(); bones = @(); clips = @(); meshes = @(@{
        name = 'Torn'; positions = (Block 'f64' @(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 2, 0, 0, 2, 1, 0, 1, 1, 0)); face_sizes = (Block 'u32' @(4, 4))
        corners = (Block 'u32' @(0, 1, 2, 3, 4, 5, 6, 7)); materials = @(); colors = @(); uv = @() }) })
    Check ((Grow 'geometry.subdivide' 'torn' $torn '{}') -eq 1 -and $said -match 'join the points') "points that are there twice are refused: $said"
    # Weights: one bone for each side of a square, so the middle has half of both, and a second level quarters.
    $rest = Block 'f64' (@(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) * 2)
    $held = Save-Document 'Held.uzsource' ([ordered]@{ schema = 'uzasset.source/2'; units = 'metres'; frame = 'z_up'; name = 'Held'; materials = @(); clips = @()
        bones = @(@{ name = 'a'; parent = -1 }, @{ name = 'b'; parent = 0 }); rest = $rest; meshes = @(@{
            name = 'Held'; positions = (Block 'f64' @(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0)); face_sizes = (Block 'u32' @(4)); corners = (Block 'u32' @(0, 1, 2, 3)); materials = @(); colors = @(); uv = @()
            skin = @{ offsets = (Block 'u32' @(0, 1, 2, 3, 4)); bones = (Block 'u32' @(0, 1, 1, 0)); weights = (Block 'f64' @(1, 1, 1, 1)) } }) })
    Check ((Grow 'geometry.subdivide' 'held' $held '{"levels": 2}') -eq 0) "a sheet on two bones: $said"
    $w = (Report 'held').summary.weights
    Check ($w.most_bones -eq 2 -and $w.least_sum -eq 1 -and $w.most_sum -eq 1) "weights are shared and stay 1 in all: $($w | ConvertTo-Json)"
    Check ((Grow 'geometry.shell' 'heldshell' $held '{"thickness": 0.1}') -eq 0 -and (Report 'heldshell').summary.weights.least_sum -eq 1) "both sides of a shell have the weights: $said"
    foreach ($side in 1, 0, -1) {
        Check ((Grow 'geometry.shell' "shell$side" $flat "{`"thickness`": 0.1, `"side`": $side}") -eq 0) "a shell to the side ${side}: $said"
        $s = (Report "shell$side").summary
        Check ($s.rim_faces -eq 6 -and $s.after.faces -eq 10 -and -not $s.open_edges -and [Math]::Abs($s.after.volume_m3 - 0.2) -lt 1e-12) "closed, 2 x 1 x 0.1 m: $($s | ConvertTo-Json -Depth 4)"
    }
    Check ((Grow 'geometry.shell' 'nothick' $flat '{}') -eq 1 -and $said -match 'thickness') "no thickness is refused: $said"
    # geometry.footing: three feet and one point of the body on a floor, a slope of 20 degrees, a wall, and where there is no ground.
    function Foot([string]$Out, [string]$Ground, [string]$More) {
        $how = '{"near": [0.1, 0, 0.3], "feet": [[-0.3, -0.3, 0], [0.3, -0.3, 0], [0, 0.4, 0]], "body": [[0, 0, 0.5]], "chance": [0.5, 0.5, 0.5, 0.5, 0.9, 0.4, 0.5, 0.2]' + $More + '}'
        return Op @('geometry.footing', '--source', "input=$Ground", '--source', "how=$(Text "$Out.json" $how)", '--output-dir', (Join-Path $work $Out))
    }
    function Place([string]$Out) { return (Get-Content -LiteralPath (Join-Path $work $Out 'place.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 8) }
    Check ((Foot 'stood' $floor '') -eq 0) "a figure stands on a floor: $said"
    $p = Place 'stood'; $s = (Report 'stood').summary
    Check ($p.stands -and [Math]::Abs($p.place[0][0] - 1) -lt 1e-6 -and [Math]::Abs($p.place[0][3] - 0.1) -lt 1e-6 -and [Math]::Abs($p.place[2][3] + 0.004) -lt 1e-6) "at its point, 4 mm in the floor: $($p | ConvertTo-Json -Depth 4)"
    Check ($s.tries -eq 2 -and $s.tries_that_stood -eq 2 -and $s.body_points_inside -eq 0 -and @($s.feet_mm | Where-Object { [Math]::Abs($_ + 4) -gt 0.001 }).Count -eq 0) "every foot 4 mm deep: $($s | ConvertTo-Json)"
    Check ((Foot 'leant' $slope '') -eq 0 -and [Math]::Abs((Report 'leant').summary.lean_degrees - 20) -lt 0.001) "it leans with the slope: $said"
    Check ((Foot 'steep' $slope ', "steepest": 15') -eq 2 -and -not (Place 'steep').stands) "too steep is no place: $said"
    Check ((Foot 'climbed' $wall ', "up": [0, -1, 0], "facing": [0, 0, 1]') -eq 0) "a wall is climbed: $said"
    $p = Place 'climbed'
    Check ([Math]::Abs($p.place[1][2] + 1) -lt 1e-6 -and [Math]::Abs($p.place[2][1] + 1) -lt 1e-6 -and [Math]::Abs($p.place[1][3] - 0.004) -lt 1e-6) "back from the wall, head up: $($p | ConvertTo-Json -Depth 4)"
    Check ((Foot 'nothing' $floor ', "reach": 0, "sink": 0, "steps": 1, "steepest": 180, "up": [0, 0, 1], "facing": [1, 0, 0], "swing": 0') -eq 0) "options: $said"
    $far = '{"near": [5, 5, 0], "feet": [[0, 0, 0], [0.1, 0, 0], [0, 0.1, 0]], "chance": [0.5, 0.5, 0.5, 0.5]}'
    Check ((Op @('geometry.footing', '--source', "input=$floor", '--source', "how=$(Text 'far.json' $far)", '--output-dir', (Join-Path $work 'far'))) -eq 2) "no ground, no place: $said"
    foreach ($bad in @(@('two', '{"near": [0, 0, 0], "feet": [[0, 0, 0], [1, 0, 0]], "chance": [0, 0, 0, 0]}', 'three feet'), @('dice', '{"near": [0, 0, 0], "feet": [], "chance": [2]}', 'chance'),
            @('where', '{"chance": [0, 0, 0, 0]}', 'near'), @('word', '{"near": [0, 0, 0], "feet": [[0, 0, 0], [1, 0, 0], [0, 1, 0]], "chance": [0, 0, 0, 0], "lean": 1}', 'lean'))) {
        Check ((Op @('geometry.footing', '--source', "input=$floor", '--source', "how=$(Text "$($bad[0]).json" $bad[1])", '--output-dir', (Join-Path $work $bad[0]))) -eq 1 -and $said -match $bad[2]) "$($bad[0]) is refused: $said"
    }
    "surface_work_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
