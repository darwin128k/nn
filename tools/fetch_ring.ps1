# fetch_ring.ps1 - download HealthRing zip from Zenodo by parallel range chunks.
# ASCII only (PowerShell 5.1 reads .ps1 without BOM as ANSI).
#
# usage: powershell -ExecutionPolicy Bypass -File fetch_ring.ps1
#
# Zenodo serves the file with range support (HTTP 206), so the download is
# split into chunks and fetched in parallel: one connection gives ~43 KB/s,
# 4 give ~250 KB/s. The script is resumable: a chunk whose part file already
# has the expected size is not fetched again.

param(
    [string]$Url = 'https://zenodo.org/api/records/18426864/files/RingDatasetV2.1_submission.zip/content',
    [string]$Out = 'H:\Projects\nn\data\ring\RingDatasetV2.1_submission.zip',
    [string]$PartDir = 'H:\Projects\nn\data\ring\parts',
    [int]$ChunkMB = 32,
    [int]$Parallel = 3
)

$ErrorActionPreference = 'Stop'
$Total = 2582075992L
$Chunk = [long]$ChunkMB * 1MB

if (-not (Test-Path $PartDir)) { New-Item -ItemType Directory -Path $PartDir | Out-Null }

$chunks = @()
$offset = 0L
$index = 0
while ($offset -lt $Total) {
    $length = [Math]::Min($Chunk, $Total - $offset)
    $chunks += [pscustomobject]@{ Index = $index; Start = $offset; End = $offset + $length - 1; Length = $length }
    $offset += $length
    $index++
}

Write-Host "chunks: $($chunks.Count) of $ChunkMB MB, parallel $Parallel"

$done = 0
while ($true) {
    $pending = @()
    foreach ($c in $chunks) {
        $part = Join-Path $PartDir ('part_{0:d3}.bin' -f $c.Index)
        if ((Test-Path $part) -and ((Get-Item $part).Length -eq $c.Length)) { continue }
        $pending += [pscustomobject]@{ Chunk = $c; Part = $part }
    }
    if ($pending.Count -eq 0) { break }

    Write-Host ("round: {0} chunks pending, {1} done" -f $pending.Count, $done)
    $running = @()
    foreach ($p in $pending) {
        while ($running.Count -ge $Parallel) {
            $finished = @($running | Where-Object { $_.HasExited })
            if ($finished.Count -eq 0) { Start-Sleep -Seconds 5; continue }
            foreach ($f in $finished) { $running = @($running | Where-Object { $_ -ne $f }) }
        }
        $c = $p.Chunk
        $args = @('-sS', '--retry', '8', '--retry-delay', '5', '--retry-all-errors',
                  '--speed-limit', '15000', '--speed-time', '30',
                  '-r', ("{0}-{1}" -f $c.Start, $c.End), '-o', $p.Part, '--max-time', '3600', $Url)
        $proc = Start-Process -FilePath 'curl.exe' -ArgumentList $args -NoNewWindow -PassThru
        $running += $proc
    }
    foreach ($proc in $running) { $proc.WaitForExit() }
    $done = ($chunks | Where-Object {
        $part = Join-Path $PartDir ('part_{0:d3}.bin' -f $_.Index)
        (Test-Path $part) -and ((Get-Item $part).Length -eq $_.Length)
    }).Count
    Write-Host "round done, $done of $($chunks.Count) chunks complete"
}

$stream = [System.IO.File]::Create($Out)
try {
    foreach ($c in $chunks) {
        $part = Join-Path $PartDir ('part_{0:d3}.bin' -f $c.Index)
        $in = [System.IO.File]::OpenRead($part)
        try { $in.CopyTo($stream) } finally { $in.Close() }
    }
} finally { $stream.Close() }

$actual = (Get-Item $Out).Length
if ($actual -ne $Total) {
    Write-Host "FAILED: assembled $actual bytes, expected $Total"
    exit 1
}
Write-Host "OK: $Out = $actual bytes"
exit 0
