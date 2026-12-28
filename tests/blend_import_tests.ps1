param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# import.blend through the program: a document goes to a .blend and comes back the same; the report names the bytes; an
# existing directory and a file that is no .blend are refused and write nothing. What Blender itself says of a file is the
# matter of blend_read_tests.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Fixture = (Resolve-Path -LiteralPath $Fixture).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$count = 0

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $script:count++
}
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Run([string]$Operation, [string]$In, [string]$Out, [string[]]$Flags = @()) {
    $script:said = & $Exe op $Operation (Join-Path $work $In) --output-dir (Join-Path $work $Out) @Flags 2>&1 | Out-String
    return $LASTEXITCODE
}
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }

try {
    $null = New-Item -ItemType Directory -Path (Join-Path $work 'pictures') -Force
    & $Fixture --scene $work
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    Check ((Run 'export.blend' 'probe.uzsource' 'blend') -eq 0) "the probe is a .blend: $said"
    Check ((Run 'export.blend' 'probe.uzsource' 'plain' @('--uncompressed')) -eq 0) "the probe is a plain .blend: $said"

    Check ((Run 'import.blend' 'blend/Probe.blend' 'a') -eq 0) "the .blend is read: $said"
    $a = Report 'a'
    Check ($a.diagnostics_pass -and $a.mismatches.Count -eq 0) 'nothing is wrong'
    Check ((@($a.files) -join ',') -eq 'Probe.uzsource' -and @(Get-ChildItem -LiteralPath (Join-Path $work 'a')).Count -eq 2) 'one document and the report, nothing else'
    Check ($a.source_files[0].sha256 -eq (Hash (Join-Path $work 'blend/Probe.blend'))) 'the report names the bytes of the .blend'
    Check ($a.document.sha256 -eq (Hash (Join-Path $work 'a/Probe.uzsource'))) 'the report names the bytes of the document'
    Check ($a.summary.meshes -eq 2 -and $a.summary.bones -eq 4 -and $a.summary.clips -eq 2) 'meshes, bones and clips are those of the probe'
    Check ((Run 'import.blend' 'plain/Probe.blend' 'b') -eq 0) "the plain .blend is read: $said"
    Check ((Hash (Join-Path $work 'b/Probe.uzsource')) -eq (Hash (Join-Path $work 'a/Probe.uzsource'))) 'packed or plain, the document is the same'
    Check ((Run 'import.blend' 'blend/Probe.blend' 'c' @('--no-clips', '--shown')) -eq 0) "without clips: $said"
    Check ((Report 'c').summary.clips -eq 0) 'the clips are left out'

    Check ((Run 'import.blend' 'blend/Probe.blend' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'
    Set-Content -LiteralPath (Join-Path $work 'text.blend') -Value 'no blend at all, only the name of one'
    Check ((Run 'import.blend' 'text.blend' 'd') -ne 0) 'another file is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'd'))) 'a refused file writes nothing'
    Write-Output "Blend import checks passed: $count"
} finally {
    $full = [IO.Path]::GetFullPath($work)
    if ($full.StartsWith($workRoot + [IO.Path]::DirectorySeparatorChar) -and (Test-Path -LiteralPath $full)) { Remove-Item -LiteralPath $full -Recurse -Force }
}
