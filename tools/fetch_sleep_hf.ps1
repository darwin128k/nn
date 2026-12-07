<#
.SYNOPSIS
    Downloads the Sleep-EDF Database Expanded (Sleep Cassette) PSG recordings
    from the Hugging Face mirror of the PhysioNet data.

.DESCRIPTION
    The original source is PhysioNet (CC BY 4.0):
    sleep-edfx/1.0.0/sleep-cassette/SC####xx-PSG.edf
    153 whole-night polysomnograms of healthy people aged 25-101, about 7 GB.

    The mirror maia-grupo25/sleep-edfx-data holds byte-identical copies: the
    file sizes match the ones PhysioNet reports in Content-Length for every
    recording checked. The direct PhysioNet bucket (physionet-open) throttles
    this host down to about 20 kB/s after a few gigabytes, while the mirror
    serves the same bytes at megabytes per second.

    The list of recordings with their exact sizes comes from the mirror tree
    API and is cached in sleep_hf_tree.json next to the data.

    A local file is kept only when its size equals the size the mirror reports;
    a truncated file is downloaded again, because curl writes into the target
    file directly and an interrupted download leaves a partial file that only
    its size reveals.

    NOTE: keep this script ASCII-only. Windows PowerShell 5.1 reads a .ps1 file
    without a BOM as ANSI, and non-ASCII text then breaks the quoting.

    Source: Kemp B, et al. Sleep-EDF Database Expanded (version 1.0.0).
    PhysioNet. doi: 10.13026/v6x1-2f3t
#>
param(
    [string]$OutDir = (Join-Path $PSScriptRoot '..\data\sleep\cassette'),
    [string]$TreeFile = (Join-Path $PSScriptRoot '..\data\sleep\sleep_hf_tree.json'),
    [string]$Base = 'https://huggingface.co/datasets/maia-grupo25/sleep-edfx-data/resolve/main/sleep-cassette/',
    [int]$Chunk = 24,
    [int]$Parallel = 8,
    [int]$MaxTime = 600,
    [int]$Retries = 3
)

$ErrorActionPreference = 'Stop'
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

if (-not (Test-Path $TreeFile)) {
    throw 'sleep_hf_tree.json is missing: fetch the mirror tree first'
}

$tree = Get-Content $TreeFile -Raw | ConvertFrom-Json
$wanted = New-Object System.Collections.Generic.List[object]
foreach ($entry in $tree) {
    if ($entry.path -notlike '*-PSG.edf') { continue }
    $wanted.Add([pscustomobject]@{
        Name = Split-Path $entry.path -Leaf
        Size = [int64]$entry.size
    })
}
Write-Host ('recordings selected: ' + $wanted.Count)

$todo = New-Object System.Collections.Generic.List[object]
$kept = 0
foreach ($rec in $wanted) {
    $target = Join-Path $OutDir $rec.Name
    if (Test-Path $target) {
        if ((Get-Item $target).Length -eq $rec.Size) {
            $kept++
            continue
        }
    }
    $todo.Add($rec)
}
Write-Host ('complete files: ' + $kept + ', to download: ' + $todo.Count)

$failed = 0
for ($start = 0; $start -lt $todo.Count; $start += $Chunk) {
    $end = [Math]::Min($start + $Chunk, $todo.Count)
    # -L follows the redirect to the CDN, -f turns an HTTP error into a failure
    # instead of a file with the error text in it.
    $args = @('--parallel', "--parallel-max", $Parallel, '--retry', $Retries, '--retry-delay', '1',
        '--remove-on-error', '--max-time', $MaxTime, '-L', '-f', '-s', '-S')
    for ($i = $start; $i -lt $end; $i++) {
        $args += @('-o', (Join-Path $OutDir $todo[$i].Name), ($Base + $todo[$i].Name))
    }
    & $curl @args 2>$null
    if ($LASTEXITCODE -ne 0) { $failed++ }
    Write-Host ('processed ' + $end + ' of ' + $todo.Count + ', failed chunks: ' + $failed)
}

$files = Get-ChildItem $OutDir -Filter '*-PSG.edf' -File
$bytes = ($files | Measure-Object -Property Length -Sum).Sum
Write-Host ('done: files=' + $files.Count + ', size=' + [Math]::Round($bytes / 1GB, 2) + ' GB')
