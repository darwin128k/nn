# fetch_ring2.ps1 - download the rest of HealthRing from Zenodo, block by block.
# ASCII only (PowerShell 5.1 reads .ps1 without BOM as ANSI).
#
# usage: powershell -ExecutionPolicy Bypass -File fetch_ring2.ps1
#
# Zenodo serves the file with range support (HTTP 206). The file is 2.58 GB and
# the host resets long connections, so:
#   - the work is split into small blocks of 4 MB: a lost connection costs one
#     block, not a 32 MB chunk;
#   - a block that is already on disk with the right size is not fetched again;
#   - the missing tail of a partly downloaded chunk is continued from the byte
#     where it stopped, not from the start of the chunk;
#   - only two connections are opened at a time: more than that, Zenodo stops
#     sending data and the connections hang (a single connection gives up to
#     450 KB/s here).

param(
    [string]$Url = 'https://zenodo.org/api/records/18426864/files/RingDatasetV2.1_submission.zip/content',
    [string]$PartDir = 'H:\Projects\nn\data\ring\parts',
    [string]$TailDir = 'H:\Projects\nn\data\ring\tails',
    [string]$Out = 'H:\Projects\nn\data\ring\RingDatasetV2.1_submission.zip',
    [int]$ChunkMB = 32,
    [int]$BlockMB = 4,
    [int]$Parallel = 2,
    [long]$Total = 2582075992
)

$ErrorActionPreference = 'Stop'
$Chunk = [long]$ChunkMB * 1MB
$Block = [long]$BlockMB * 1MB

if (-not (Test-Path $PartDir)) { New-Item -ItemType Directory -Path $PartDir | Out-Null }
if (-not (Test-Path $TailDir)) { New-Item -ItemType Directory -Path $TailDir | Out-Null }

$chunkCount = [int][Math]::Ceiling($Total / [double]$Chunk)
Write-Host "chunks: $chunkCount of $ChunkMB MB, blocks of $BlockMB MB, parallel $Parallel"

function Get-Expected([int]$index) {
    $start = [long]$index * $Chunk
    $left = $Total - $start
    if ($left -gt $Chunk) { return $Chunk }
    return $left
}

# Список недостающих блоков: у каждого — диапазон байт и имя файла.
$blocks = @()
for ($i = 0; $i -lt $chunkCount; $i++) {
    $expected = Get-Expected $i
    $part = Join-Path $PartDir ('part_{0:d3}.bin' -f $i)
    $have = 0L
    if (Test-Path $part) { $have = (Get-Item $part).Length }
    if ($have -gt $expected) {
        Write-Host "part $i is longer than expected ($have > $expected), skipping"
        continue
    }
    if ($have -eq $expected) { continue }

    $start = [long]$i * $Chunk + $have
    $end = [long]$i * $Chunk + $expected - 1
    $b = $start
    while ($b -le $end) {
        $be = [Math]::Min($b + $Block - 1, $end)
        $name = 'tail_{0:d3}_{1:d4}.bin' -f $i, [int][Math]::Floor(($b - ([long]$i * $Chunk + $have)) / $Block)
        $blocks += [pscustomobject]@{ Start = $b; End = $be; File = (Join-Path $TailDir $name); Length = ($be - $b + 1) }
        $b = $be + 1
    }
}

if ($blocks.Count -eq 0) {
    Write-Host "all chunks are complete"
} else {
    Write-Host "missing blocks: $($blocks.Count), $([Math]::Round(($blocks | Measure-Object Length -Sum).Sum / 1MB, 1)) MB"
    $done = 0
    while ($true) {
        $pending = @()
        foreach ($bl in $blocks) {
            if ((Test-Path $bl.File) -and ((Get-Item $bl.File).Length -eq $bl.Length)) { continue }
            $pending += $bl
        }
        if ($pending.Count -eq 0) { break }
        Write-Host ("round: {0} blocks pending, {1} done" -f $pending.Count, $done)

        $running = @()
        foreach ($bl in $pending) {
            while ($running.Count -ge $Parallel) {
                $finished = @($running | Where-Object { $_.HasExited })
                if ($finished.Count -eq 0) { Start-Sleep -Seconds 3; continue }
                foreach ($fin in $finished) { $running = @($running | Where-Object { $_ -ne $fin }) }
            }
            $args = @('-sS', '--speed-limit', '20000', '--speed-time', '30',
                      '-r', ("{0}-{1}" -f $bl.Start, $bl.End), '-o', $bl.File,
                      '--max-time', '600', $Url)
            $running = @($running) + @(Start-Process -FilePath 'curl.exe' -ArgumentList $args -NoNewWindow -PassThru)
        }
        foreach ($proc in $running) { $proc.WaitForExit() }
        $done = ($blocks | Where-Object {
            (Test-Path $_.File) -and ((Get-Item $_.File).Length -eq $_.Length)
        }).Count
        Write-Host "round done, $done of $($blocks.Count) blocks complete"
    }
}

# Сборка: куски и их хвосты по порядку.
$stream = [System.IO.File]::Create($Out)
try {
    for ($i = 0; $i -lt $chunkCount; $i++) {
        $expected = Get-Expected $i
        $part = Join-Path $PartDir ('part_{0:d3}.bin' -f $i)
        if (Test-Path $part) {
            $in = [System.IO.File]::OpenRead($part)
            try { $in.CopyTo($stream) } finally { $in.Close() }
        }
        $have = 0L
        if (Test-Path $part) { $have = (Get-Item $part).Length }
        $b = [long]$i * $Chunk + $have
        while ($b -lt ([long]$i * $Chunk + $expected)) {
            $name = 'tail_{0:d3}_{1:d4}.bin' -f $i, [int][Math]::Floor(($b - ([long]$i * $Chunk + $have)) / $Block)
            $tail = Join-Path $TailDir $name
            if (-not (Test-Path $tail)) { throw "missing tail $name" }
            $in = [System.IO.File]::OpenRead($tail)
            try { $in.CopyTo($stream) } finally { $in.Close() }
            $b += (Get-Item $tail).Length
        }
    }
} finally { $stream.Close() }

$actual = (Get-Item $Out).Length
if ($actual -ne $Total) {
    Write-Host "FAILED: assembled $actual bytes, expected $Total"
    exit 1
}
Write-Host "OK: $Out = $actual bytes"
$md5 = (Get-FileHash -Algorithm MD5 $Out).Hash.ToLower()
Write-Host "md5: $md5 (expected 6d96016e45a311b1cfc9108d3df23195)"
exit 0
