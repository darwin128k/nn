<#
.SYNOPSIS
    Downloads the PhysioNet/CinC Challenge 2019 (Sepsis) set A.

.DESCRIPTION
    The data is open (CC BY 4.0, anyone can access) and lives in the
    physionet-open bucket, one file per patient:
    challenge-2019/1.0.0/training/training_setA/pXXXXXX.psv
    (20,336 ICU patients, hourly rows).

    Files are fetched straight from S3 (no signing). Windows curl cannot take
    20 thousand "-o file url" pairs in one command (command line limit), and a
    config file with --next does not behave as expected, so the download runs
    in chunks of 200 files with parallelism inside each chunk.

    NOTE: keep this script ASCII-only. Windows PowerShell 5.1 reads a .ps1 file
    without a BOM as ANSI, and non-ASCII text then breaks the quoting.

    Catalog: https://physionet.org/content/challenge-2019/1.0.0/
    Cite: Reyna M, et al. Early Prediction of Sepsis from Clinical Data:
    The PhysioNet/Computing in Cardiology Challenge 2019 (version 1.0.0).
    PhysioNet. doi: 10.13026/v64v-d857
#>
param(
    [string]$OutDir = (Join-Path $PSScriptRoot '..\data\sepsis\training_setA'),
    [string]$Prefix = 'challenge-2019/1.0.0/training/training_setA/',
    [int]$Chunk = 300,
    [int]$Parallel = 32,
    [int]$StartIndex = 0,
    [int]$EndIndex = 0,
    [int]$Refresh = 0
)

$ErrorActionPreference = 'Stop'
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'
$base = 'https://physionet-open.s3.amazonaws.com/'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Write-Host 'listing keys...'
$cacheFile = Join-Path $OutDir '..\sepsis_keys.txt'
$keys = New-Object System.Collections.Generic.List[string]
if ((Test-Path $cacheFile) -and ($Refresh -eq 0)) {
    foreach ($line in [System.IO.File]::ReadAllLines($cacheFile)) {
        if ($line.Length -gt 0) { $keys.Add($line) }
    }
    Write-Host ('keys from cache: ' + $keys.Count)
}
else {
    $token = ''
    do {
        $url = $base + '?list-type=2&prefix=' + $Prefix + '&max-keys=1000'
        if ($token) { $url = $url + '&continuation-token=' + [uri]::EscapeDataString($token) }
        $xml = [xml](& $curl -sS -L --max-time 120 $url)
        foreach ($k in $xml.ListBucketResult.Contents) { $keys.Add($k.Key) }
        $token = $xml.ListBucketResult.NextContinuationToken
    } while ($xml.ListBucketResult.IsTruncated -eq 'true' -and $token)
    [System.IO.File]::WriteAllLines($cacheFile, $keys)
    Write-Host ('keys: ' + $keys.Count)
}

$failed = 0
$done = 0
$skipped = 0
$first = if ($StartIndex -gt 0) { $StartIndex } else { 0 }
$last = if ($EndIndex -gt 0) { [Math]::Min($EndIndex, $keys.Count) } else { $keys.Count }
for ($start = $first; $start -lt $last; $start += $Chunk) {
    $end = [Math]::Min($start + $Chunk, $last)
    $args = @('--parallel', "--parallel-max", $Parallel, '--retry', '3', '--retry-delay', '1',
        '-s', '-S')
    $pending = 0
    for ($i = $start; $i -lt $end; $i++) {
        $name = Split-Path $keys[$i] -Leaf
        $target = Join-Path $OutDir $name
        if ((Test-Path $target) -and ((Get-Item $target).Length -gt 0)) {
            $skipped++
            continue
        }
        $pending++
        $args += @('-o', $target, ($base + $keys[$i]))
    }
    if ($pending -gt 0) {
        & $curl @args 2>$null
        if ($LASTEXITCODE -ne 0) { $failed++ }
    }
    $done = $end
    if (($done % 3000) -eq 0 -or $done -eq $last) {
        Write-Host ('processed ' + $done + ' of ' + $last + ', skipped ' + $skipped +
            ', failed chunks: ' + $failed)
    }
}

$files = Get-ChildItem $OutDir -Filter '*.psv' -File
$bytes = ($files | Measure-Object -Property Length -Sum).Sum
Write-Host ('done: files=' + $files.Count + ', size=' + [Math]::Round($bytes / 1MB, 1) + ' MB')
