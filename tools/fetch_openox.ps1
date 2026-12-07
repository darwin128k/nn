# fetch_openox.ps1 - download the OpenOximetry Repository (PhysioNet).
#
# usage:
#   powershell -File fetch_openox.ps1 -User <login> -Token <token> -OutDir <dir>
#   powershell -File fetch_openox.ps1 -OutDir <dir> -TablesOnly
#
# credentials can also be read from physionet.cred next to this script:
#   line 1: login
#   line 2: token
#
# The project is restricted: sign the DUA at
#   https://physionet.org/sign-dua/openox-repo/1.1.1/
# and create an access token at
#   https://physionet.org/settings/tokens/   (scope: Data -> data:download)
#
# Auth is a bearer token, not basic auth:
#   Authorization: Bearer pnpat_...
# Basic auth with the account password returns 403 even with a signed DUA.
#
# ASCII only on purpose: PowerShell 5.1 reads a .ps1 without BOM as ANSI.

param(
    [string] $User = "",
    [string] $Token = "",
    [string] $OutDir = "H:\Projects\nn\data\openox",
    [switch] $TablesOnly,
    [int] $MaxFiles = 0
)

$ErrorActionPreference = 'Stop'
$Base = "https://physionet.org/files/openox-repo/1.1.1"

function Read-Credentials {
    $credFile = Join-Path $PSScriptRoot "physionet.cred"
    if (Test-Path $credFile) {
        $lines = Get-Content $credFile
        if ($lines.Count -ge 2) {
            return @{ user = $lines[0].Trim(); token = $lines[1].Trim() }
        }
    }
    return $null
}

if (-not $User -or -not $Token) {
    $cred = Read-Credentials
    if ($cred) {
        $User = $cred.user
        $Token = $cred.token
    }
}
if (-not $User -or -not $Token) {
    Write-Output "no credentials: pass -User and -Token, or create physionet.cred"
    exit 1
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Invoke-Curl {
    param([string] $Url, [string] $Dest)
    & curl.exe -sS -L --retry 5 --retry-all-errors -H "Authorization: Bearer ${Token}" -o $Dest $Url
    if ($LASTEXITCODE -ne 0) {
        Write-Output "failed: $Url"
        return $false
    }
    return $true
}

function Get-Listing {
    param([string] $Url)
    $tmp = [IO.Path]::GetTempFileName()
    & curl.exe -sS -L --retry 3 --retry-all-errors -H "Authorization: Bearer ${Token}" -o $tmp $Url
    if ($LASTEXITCODE -ne 0) {
        Remove-Item $tmp -Force -ErrorAction SilentlyContinue
        return @()
    }
    $html = Get-Content $tmp -Raw
    Remove-Item $tmp -Force -ErrorAction SilentlyContinue
    $matches = [regex]::Matches($html, 'href="([^"]+)"')
    $out = @()
    foreach ($m in $matches) {
        $href = $m.Groups[1].Value
        if ($href -match '^(\?|[a-zA-Z]+:|/$)') { continue }
        $out += $href
    }
    return $out
}

$files = @()

# Tables live in the project root.
foreach ($href in (Get-Listing -Url $Base)) {
    $name = $href.TrimEnd('/')
    if ($name -match '\.csv$' -or $name -match '\.txt$' -or $name -match '\.pdf$' -or $name -eq 'RECORDS') {
        $files += @{ url = "$Base/$name"; rel = $name }
    }
}

if (-not $TablesOnly) {
    # Waveforms live in 16 intermediate directories: 0-9 and a-f.
    $dirs = @("0","1","2","3","4","5","6","7","8","9","a","b","c","d","e","f")
    foreach ($d in $dirs) {
        foreach ($href in (Get-Listing -Url "$Base/$d")) {
            $name = $href.TrimEnd('/')
            if ($name -match '\.(dat|csv|hea)$') {
                $files += @{ url = "$Base/$d/$name"; rel = "$d/$name" }
            }
        }
    }
}

Write-Output ("files to fetch: " + $files.Count)
if ($MaxFiles -gt 0 -and $files.Count -gt $MaxFiles) {
    $files = $files | Select-Object -First $MaxFiles
    Write-Output ("limited to: " + $files.Count)
}

$total = 0L
$done = 0
$start = Get-Date
foreach ($f in $files) {
    $dest = Join-Path $OutDir ($f.rel -replace '/', '\')
    $dir = Split-Path $dest -Parent
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    if ((Test-Path $dest) -and ((Get-Item $dest).Length -gt 0)) {
        $total += (Get-Item $dest).Length
        $done++
        continue
    }
    if (Invoke-Curl -Url $f.url -Dest $dest) {
        $total += (Get-Item $dest).Length
        $done++
        if (($done % 20) -eq 0) {
            $elapsed = ((Get-Date) - $start).TotalSeconds
            $mb = [math]::Round($total / 1MB, 1)
            $rate = if ($elapsed -gt 0) { [math]::Round($mb / $elapsed, 2) } else { 0 }
            Write-Output ("$done/$($files.Count)  ${mb} MB  ${rate} MB/s")
        }
    }
}
$elapsed = [math]::Round(((Get-Date) - $start).TotalSeconds, 1)
Write-Output ("done: $done files, " + [math]::Round($total / 1MB, 1) + " MB in ${elapsed}s")
