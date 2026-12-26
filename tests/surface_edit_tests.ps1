param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# geometry.clay on the two boxes of the probe fixture: 1 x 1 x 0.2 m, the second one 0.5 m above the first.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Near($A, $B, $Room = 1e-9) { return [Math]::Abs($A - $B) -le $Room }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Text([string]$Name, [string]$Content) { $path = Join-Path $work $Name; [IO.File]::WriteAllText($path, $Content); return $path }
function Hash([string]$Name) { return (Get-FileHash -LiteralPath (Join-Path $work $Name)).Hash }
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    $boxes = Join-Path $work 'boxes.uzsource'
    $before = Hash 'boxes.uzsource'
    function Clay([string]$Out, [string]$Views, [string[]]$Words) { return Op (@('geometry.clay', '--source', "input=$boxes", '--source', "views=$Views", '--output-dir', (Join-Path $work $Out)) + $Words) }

    $views = Text 'views.json' '{"views": {"side": [0, 0, [0.5, 0.5, 0.45], 2], "above": [0, 90, [0.5, 0.5, 0.45], 2], "close": [30, 20, [0.5, 0.5, 0.8], 0.1]}}'
    Check ((Clay 'a' $views @('--size', '200', '--columns', '2', '--samples', '1')) -eq 0) "clay runs: $said"
    $rows = (Report 'a').summary.views
    Check (($rows.name -join ' ') -eq 'side above close') 'the views keep the order of the file'
    # 100 pixels a metre: from the side two bars of 100 x 20, from above one square of 100 x 100, close by nothing but the box.
    Check ($rows[0].covered_pixels -eq 4000 -and $rows[1].covered_pixels -eq 10000 -and $rows[2].covered_pixels -eq 40000) "the form covers what it should: $($rows.covered_pixels)"
    Check (Near $rows[0].mm_per_pixel 10) 'the scale of the picture'
    $png = [IO.File]::ReadAllBytes((Join-Path $work 'a/clay.png'))
    Check ($png[0] -eq 0x89 -and ($png[18] * 256 + $png[19]) -eq 400 -and ($png[22] * 256 + $png[23]) -eq 400) 'three views in two columns make a sheet of 2 by 2'

    Check ((Clay 'b' $views @('--size', '200', '--columns', '2', '--samples', '1')) -eq 0) 'clay runs again'
    Check ((Hash 'a/clay.png') -eq (Hash 'b/clay.png')) 'the same picture every time'
    Check ((Clay 'c' $views @('--size', '200', '--grid', '0.5', '--edges', '--backs', '--columns', '2', '--samples', '1')) -eq 0) "ruler, edges and backs: $said"
    Check ((Hash 'c/clay.png') -ne (Hash 'a/clay.png')) 'and they are seen'
    Check ((Clay 'd' (Text 'none.json' '{}') @('--size', '64')) -eq 0 -and ((Report 'd').summary.views.name -join ' ') -eq 'front left back right') 'without a view the four sides are drawn'

    Check ((Clay 'e' (Text 'away.json' '{"away": [0, 0, [50, 0, 0], 1]}') @('--size', '64')) -eq 2 -and -not (Report 'e').diagnostics_pass) 'a camera that sees nothing is a defect'
    Check ((Clay 'f' (Text 'bad.json' '{"flat": [0, 0, [0, 0, 0], 0]}') @()) -eq 1 -and $said -match 'flat') 'a view without a width is refused by its name'
    Check ((Clay 'f' $views @('--grid', '0.001')) -eq 1 -and $said -match 'four pixels') 'a ruler too fine to read is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'f'))) 'a refused call writes nothing'
    Check ((Clay 'a' $views @()) -eq 1 -and $said -match 'already exists') 'an existing directory is refused'
    Check ((Hash 'boxes.uzsource') -eq $before) 'the document is only read'
    "surface_edit_tests: $count checks passed"
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
