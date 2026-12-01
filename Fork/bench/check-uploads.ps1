# Checks that page content becomes exactly the same WebGL textures with a setting as without it.
#
#   .\Fork\bench\check-uploads.ps1
#   .\Fork\bench\check-uploads.ps1 -Monitor DISPLAY1
#   .\Fork\bench\check-uploads.ps1 -Environment 'SOME_SWITCH=1'
#
# collect.py must be running. scenes\uploadcheck.html uploads canvases and images of several kinds as textures, in
# every combination of format, flipping and premultiplying, reads each texture back and reports a hash of its pixels.
# This script runs the page with the given environment variables and without them, in turn, and compares the hashes.
# The default compares the old way of converting pixels for an upload, which draws all of them, with copying those
# that a copy gives the same bytes for.
#
# It fails if any texture differs, and also if a run's hashes differ from another run's of the same kind: then the
# page itself does not give the same pixels twice, and the comparison says nothing.

param(
    [string[]] $Environment = @('LADYBIRD_WEBGL_UPLOAD_CONVERSION=draw'),
    [int] $Rounds = 2,
    # 'primary', or the end of a monitor's device name, such as DISPLAY1.
    [string] $Monitor = 'primary',
    [int] $Port = 8377
)

$ErrorActionPreference = 'Stop'

$results = Join-Path $PSScriptRoot 'results'
$labels = [ordered]@{ with = 'check-uploads-with'; without = 'check-uploads-without' }

function Remove-Results {
    foreach ($label in $labels.Values) {
        Remove-Item (Join-Path $results "$label.jsonl"), (Join-Path $results "conditions\$label.jsonl") -ErrorAction SilentlyContinue
    }
}

Remove-Results
for ($round = 1; $round -le $Rounds; ++$round) {
    & (Join-Path $PSScriptRoot 'run-suite.ps1') -Label $labels.with -Monitor $Monitor -Runs 1 -Seconds 2 -Warmup 1 -Scenes uploadcheck -Port $Port -Environment $Environment *> $null
    & (Join-Path $PSScriptRoot 'run-suite.ps1') -Label $labels.without -Monitor $Monitor -Runs 1 -Seconds 2 -Warmup 1 -Scenes uploadcheck -Port $Port *> $null
}

# One table of hashes per run.
$runs = @{}
foreach ($kind in $labels.Keys) {
    $file = Join-Path $results "$($labels[$kind]).jsonl"
    $runs[$kind] = @()
    if (Test-Path $file) {
        foreach ($line in (Get-Content $file | Where-Object { $_.Trim() })) {
            $details = ($line | ConvertFrom-Json).details
            $table = @{}
            foreach ($property in $details.hashes.PSObject.Properties) { $table[$property.Name] = $property.Value }
            $skipped = @($details.skipped.PSObject.Properties | ForEach-Object { "$($_.Name): $($_.Value)" })
            $runs[$kind] += , @{ hashes = $table; skipped = $skipped }
        }
    }
}
Remove-Results

if ($runs.with.Count -lt $Rounds -or $runs.without.Count -lt $Rounds) {
    Write-Host "== NOTHING CHECKED: $($runs.with.Count) of $Rounds runs with $($Environment -join ', ') reported, and $($runs.without.Count) of $Rounds without."
    exit 2
}

$reference = $runs.without[0]
$names = @($reference.hashes.Keys | Sort-Object)
$unsteady = @()
$different = @()
foreach ($name in $names) {
    $withValues = @($runs.with | ForEach-Object { $_.hashes[$name] } | Sort-Object -Unique)
    $withoutValues = @($runs.without | ForEach-Object { $_.hashes[$name] } | Sort-Object -Unique)
    if ($withValues.Count -ne 1 -or $withoutValues.Count -ne 1) { $unsteady += $name }
    elseif ($withValues[0] -ne $withoutValues[0]) { $different += $name }
}
$missing = @($runs.with + $runs.without | Where-Object { $_.hashes.Count -ne $names.Count }).Count

foreach ($line in $reference.skipped) { Write-Host "   not uploaded: $line" }
foreach ($name in $unsteady) { Write-Host "   not the same from run to run: $name" }
foreach ($name in $different) { Write-Host "   DIFFERENT: $name" }

$textures = "$($names.Count) textures ($(@($reference.hashes.Values | Sort-Object -Unique).Count) different ones)"
if ($names.Count -eq 0) {
    Write-Host '== NOTHING CHECKED: the page reported no textures.'
    exit 2
}
if ($unsteady.Count -gt 0 -or $missing -gt 0) {
    Write-Host "== NOTHING CHECKED: $($unsteady.Count) of the $textures differ between runs of the same kind, and $missing runs reported another number of textures."
    exit 2
}
if ($different.Count -gt 0) {
    Write-Host "== FAILED: $($different.Count) of the $textures differ with $($Environment -join ', ')."
    exit 1
}
Write-Host "== ${textures}: the same in $Rounds runs with $($Environment -join ', ') and $Rounds without."
exit 0
