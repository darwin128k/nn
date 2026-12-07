# fetch_probe.ps1 - walk the HealthRing zip by local headers over HTTP range requests.
# ASCII only.
#
# usage: powershell -ExecutionPolicy Bypass -File fetch_probe.ps1
#
# The archive on Zenodo has no end-of-central-directory record, so the normal
# listing does not work. Local headers (PK\3\4) are still in place and carry the
# name, method and sizes, so the member list can be recovered by asking the
# server for one small window per header instead of the whole 2.58 GB.
#
# The fetched windows are stored in a sparse file at their real offsets, so the
# C walker can read them back.

param(
    [string]$Url = 'https://zenodo.org/api/records/18426864/files/RingDatasetV2.1_submission.zip/content',
    [string]$Sparse = 'H:\Projects\nn\data\ring\sparse.zip',
    [string]$Walk = 'H:\Projects\nn\out\zip_walk.exe',
    [long]$Total = 2582075992,
    [int]$Window = 16384
)

$ErrorActionPreference = 'Stop'
$tmp = 'H:\Projects\nn\out\probe_win.bin'

if (Test-Path $Sparse) { $fs = [System.IO.File]::Open($Sparse, 'Open', 'Write', 'ReadWrite') }
else { $fs = [System.IO.File]::Create($Sparse) }
$fs.SetLength($Total)
$fs.Close()

$offset = 0L
$index = 0
while ($offset + 30 -le $Total) {
    $end = [Math]::Min($offset + $Window - 1, $Total - 1)
    & curl.exe -sS --max-time 180 -r "$offset-$end" -o $tmp $Url
    if (-not (Test-Path $tmp)) { Write-Host "curl failed at $offset"; exit 1 }
    $len = (Get-Item $tmp).Length
    if ($len -le 0) { Write-Host "empty window at $offset"; exit 1 }

    $in = [System.IO.File]::OpenRead($tmp)
    $out = [System.IO.File]::Open($Sparse, 'Open', 'Write', 'ReadWrite')
    $out.Seek($offset, [System.IO.SeekOrigin]::Begin) | Out-Null
    $in.CopyTo($out)
    $out.Close()
    $in.Close()

    $out = cmd /c "$Walk $Sparse $offset 2>NUL"
    $line = @($out) | Select-Object -First 1
    if (-not $line) { Write-Host "no header at $offset"; break }
    $f = $line -split "`t"
    $next = [long]$f[4]
    $name = $f[5]
    Write-Host ("[{0}] off={1} method={2} csize={3} usize={4}" -f $index, $f[0], $f[1], $f[2], $f[3])
    Write-Host ("      name: $name")
    if ($next -le $offset) { Write-Host "no forward progress at $offset"; break }
    $offset = $next
    $index++
}

Write-Host "done, $index headers"
exit 0
