# probe_cmp.ps1 - compare server bytes with local part files.
# usage: powershell -ExecutionPolicy Bypass -File probe_cmp.ps1 <offset> <chunkIndex> [<localOffset>]
# ASCII only.

param(
    [Parameter(Mandatory = $true)][long]$Offset,
    [Parameter(Mandatory = $true)][int]$Chunk,
    [long]$LocalOffset = 0,
    [int]$Count = 64,
    [string]$Url = 'https://zenodo.org/api/records/18426864/files/RingDatasetV2.1_submission.zip/content'
)

$ErrorActionPreference = 'Stop'
$tmp = 'H:\Projects\nn\out\prb_cmp.bin'
$end = $Offset + $Count - 1

& curl.exe -sS --max-time 180 -r "$Offset-$end" -o $tmp $Url
if (-not (Test-Path $tmp)) { Write-Host "curl failed"; exit 1 }
$sb = [System.IO.File]::ReadAllBytes($tmp)
if ($sb.Length -lt $Count) { Write-Host "short read: $($sb.Length)"; exit 1 }

$hexS = ($sb | ForEach-Object { '{0:x2}' -f $_ }) -join ''

# перебираем соседние куски: ищем, какому локальному куску соответствует серверный байт
foreach ($c in ($Chunk - 1)..($Chunk + 1)) {
    if ($c -lt 0) { continue }
    $part = 'H:\Projects\nn\data\ring\parts\part_{0:d3}.bin' -f $c
    if (-not (Test-Path $part)) { Write-Host "part $c missing"; continue }
    $fs = [System.IO.File]::OpenRead($part)
    try {
        $fs.Seek($LocalOffset, [System.IO.SeekOrigin]::Begin) | Out-Null
        $lb = New-Object byte[] $Count
        $read = $fs.Read($lb, 0, $Count)
    } finally { $fs.Close() }
    if ($read -lt $Count) { Write-Host "part $c short"; continue }
    $same = $true
    for ($i = 0; $i -lt $Count; $i++) { if ($lb[$i] -ne $sb[$i]) { $same = $false; break } }
    $hexL = ($lb | ForEach-Object { '{0:x2}' -f $_ }) -join ''
    Write-Host ("chunk {0} localOff {1}: same={2}" -f $c, $LocalOffset, $same)
    Write-Host ("   local : $hexL")
    Write-Host ("   server: $hexS")
}
