param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# geometry.crossings and geometry.visible on planted faults: in frame 2 of the clip `fault` a load of 0.2 m sinks 5 cm into a block and a bent sheet goes through itself; a peg is in the block at rest already.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$count = 0
function Check($Condition, [string]$Message) { if (-not $Condition) { throw "Assertion failed: $Message" }; $script:count++ }
function Op([string[]]$Words) { $script:said = & $Exe op @Words 2>&1 | Out-String; return $LASTEXITCODE }
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }
function Hash([string]$Out) { return (Get-FileHash -LiteralPath (Join-Path $work $Out)).Hash }
try {
    $null = New-Item -ItemType Directory -Path $work -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scene'
    $scene = Join-Path $work 'planted.uzsource'; $before = (Get-FileHash -LiteralPath $scene).Hash

    Check ((Op @('geometry.crossings', $scene, '--threads', '1', '--output-dir', (Join-Path $work 'a'))) -eq 2) "a clash fails the check: $said"
    $r = Report 'a'; $still, $fault = $r.summary.clips
    Check (-not $r.diagnostics_pass -and $r.summary.clips_with_a_clash -eq 1 -and $r.summary.frames -eq 6) 'one clip clashes'
    Check ($still.pairs.Count -eq 0 -and -not $still.clash) 'what only walks touches nothing, and the peg that is in the block at rest does not count'
    Check ($r.summary.at_rest.Count -eq 1 -and $r.summary.at_rest[0].b -eq 'peg') 'the peg is told as touching at rest'
    Check ($fault.pairs.Count -eq 2) "both planted faults are found: $($fault | ConvertTo-Json -Depth 5 -Compress)"
    $load, $sheet = $fault.pairs
    Check ($load.b -eq 'load' -and $load.frames.Count -eq 1 -and $load.frames[0] -eq 2) 'the frame has the number of the document'
    Check ([Math]::Abs($load.depth_m - 0.05) -lt 1e-6 -and $load.depth_at -eq 2) "the load is 5 cm deep: $($load.depth_m)"
    # The centres of the eight triangles of its sides: 0.2 m apart both ways, a third of the height up.
    Check ([Math]::Abs($load.cut_m - [Math]::Sqrt(0.08 + 0.04 / 9)) -lt 1e-6) "the length of the cut: $($load.cut_m)"
    Check ($sheet.a -eq 'sheet' -and $sheet.b -eq 'sheet' -and $null -eq $sheet.depth_m -and $sheet.triangles -ge 1) 'a part goes through itself'

    Check ((Op @('geometry.crossings', $scene, '--threads', '4', '--output-dir', (Join-Path $work 'b'))) -eq 2) $said
    Check ((Hash 'a/crossings.uzsource') -eq (Hash 'b/crossings.uzsource')) 'the number of threads changes nothing'
    Check ((Op @('geometry.crossings', $scene, '--deep', '1', '--cut', '9', '--output-dir', (Join-Path $work 'c'))) -eq 0) "the limits are options: $said"
    Check ((Report 'c').summary.clips[1].pairs.Count -eq 2) 'what is under the limits is told all the same'

    # Two points on the block look up: straight, and slanted along one side. The first lies under the load, half a metre away; the second sees past it.
    Check ((Op @('geometry.visible', $scene, '--threads', '2', '--output-dir', (Join-Path $work 'v'))) -eq 0) "visible runs: $said"
    $v = (Report 'v').summary.viewers[0]
    Check ($v.results -eq 2 -and $v.hidden -eq 0 -and $v.share.max -eq 1 -and $v.share.min -eq 0.5) "half of the rays under the load get out: $($v | ConvertTo-Json -Depth 5 -Compress)"
    Check ($v.blockers[0].part -eq 'load' -and $v.blockers[0].rays -ge 5 -and $v.blockers[1].rays -eq 0) 'and it is named'
    Check ((Op @('geometry.visible', $scene, '--reach', '0.3', '--output-dir', (Join-Path $work 'w'))) -eq 0) $said
    Check ((Report 'w').summary.viewers[0].share.min -eq 1) 'what is beyond the reach does not stand in the way'
    Check ((Op @('geometry.visible', $scene, '--enough', '1', '--output-dir', (Join-Path $work 'e'))) -eq 0) $said
    Check ((Report 'e').summary.rays -eq 4) 'what has been seen enough is not asked again'

    Check ((Op @('geometry.crossings', $scene, '--output-dir', (Join-Path $work 'a'))) -ne 0 -and $said -match 'already exists') 'an existing folder is refused'
    Check ((Get-FileHash -LiteralPath $scene).Hash -eq $before) 'the document is only read'
    Write-Output "contacts_tests: $count checks passed"
} finally { if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force } }
