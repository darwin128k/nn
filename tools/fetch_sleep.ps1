<#
.SYNOPSIS
    Downloads the Sleep-EDF Database Expanded (Sleep Cassette) PSG recordings.

.DESCRIPTION
    The data is open (CC BY 4.0) and lives in the physionet-open bucket:
    sleep-edfx/1.0.0/sleep-cassette/SC####xx-PSG.edf
    153 whole-night polysomnograms of healthy people aged 25-101.

    Files are fetched straight from S3 (no signing). Use -Stride to take every
    N-th recording: the full set is about 7 GB, a stride of 6 gives 26 records
    spread over the whole age range (about 1.2 GB).

    Every local file is verified against the Content-Length the server reports
    (HEAD request). A truncated file is re-downloaded: curl writes into the
    target file directly, so an interrupted download leaves a partial file that
    only its size reveals.

    NOTE: keep this script ASCII-only. Windows PowerShell 5.1 reads a .ps1 file
    without a BOM as ANSI, and non-ASCII text then breaks the quoting.

    Catalog: https://physionet.org/content/sleep-edfx/1.0.0/
    Cite: Kemp B, et al. Sleep-EDF Database Expanded (version 1.0.0).
    PhysioNet. doi: 10.13026/v6x1-2f3t
#>
param(
    [string]$OutDir = (Join-Path $PSScriptRoot '..\data\sleep\cassette'),
    [string]$Prefix = 'sleep-edfx/1.0.0/sleep-cassette/',
    [int]$Chunk = 24,
    [int]$Parallel = 12,
    [int]$Stride = 6,
    [int]$StartIndex = 0,
    [int]$EndIndex = 0,
    [int]$Refresh = 0,
    [int]$MaxTime = 300,
    [int]$Retries = 2
)

$ErrorActionPreference = 'Stop'
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'
$base = 'https://physionet-open.s3.amazonaws.com/'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Write-Host 'listing keys...'
$cacheFile = Join-Path $OutDir '..\sleep_keys.txt'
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

# Only the PSG recordings, and only every Stride-th of them.
$wanted = New-Object System.Collections.Generic.List[string]
for ($i = 0; $i -lt $keys.Count; $i++) {
    $leaf = Split-Path $keys[$i] -Leaf
    if ($leaf -notlike '*-PSG.edf') { continue }
    if (($i % $Stride) -ne 0) { continue }
    $wanted.Add($keys[$i])
}
Write-Host ('recordings selected: ' + $wanted.Count)

# Size of a remote file, in bytes; 0 when the server does not say.
function Get-RemoteSize([string]$url) {
    $headers = & $curl -sSI -L --max-time 60 $url 2>$null
    foreach ($h in $headers) {
        if ($h -match 'content-length:\s*(\d+)') { return [int64]$Matches[1] }
    }
    return [int64]0
}

# Which recordings still have to be fetched: missing, empty or truncated.
$todo = New-Object System.Collections.Generic.List[string]
$kept = 0
for ($i = 0; $i -lt $wanted.Count; $i++) {
    $name = Split-Path $wanted[$i] -Leaf
    $target = Join-Path $OutDir $name
    if (Test-Path $target) {
        $local = (Get-Item $target).Length
        if ($local -gt 0) {
            $remote = Get-RemoteSize ($base + $wanted[$i])
            if ($remote -gt 0 -and $local -eq $remote) {
                $kept++
                continue
            }
        }
    }
    $todo.Add($wanted[$i])
}
Write-Host ('complete files: ' + $kept + ', to download: ' + $todo.Count)

$failed = 0
$done = 0
$first = if ($StartIndex -gt 0) { $StartIndex } else { 0 }
$last = if ($EndIndex -gt 0) { [Math]::Min($EndIndex, $todo.Count) } else { $todo.Count }
for ($start = $first; $start -lt $last; $start += $Chunk) {
    $end = [Math]::Min($start + $Chunk, $last)
    $args = @('--parallel', "--parallel-max", $Parallel, '--retry', $Retries, '--retry-delay', '1',
        '--remove-on-error', '-s', '-S')
    for ($i = $start; $i -lt $end; $i++) {
        $name = Split-Path $todo[$i] -Leaf
        $args += @('-o', (Join-Path $OutDir $name), ($base + $todo[$i]))
    }
    $args += @('--max-time', $MaxTime)
    & $curl @args 2>$null
    if ($LASTEXITCODE -ne 0) { $failed++ }
    $done = $end
    Write-Host ('processed ' + $done + ' of ' + $last + ', failed chunks: ' + $failed)
}

$files = Get-ChildItem $OutDir -Filter '*-PSG.edf' -File
$bytes = ($files | Measure-Object -Property Length -Sum).Sum
Write-Host ('done: files=' + $files.Count + ', size=' + [Math]::Round($bytes / 1MB, 1) + ' MB')
