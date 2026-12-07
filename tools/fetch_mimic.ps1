<#
.SYNOPSIS
    Downloads MIMIC-IV from PhysioNet (demo by default, full set with -Full).

.DESCRIPTION
    Two modes:

      -Demo (default) : the open demo of MIMIC-IV v2.2 (100 patients). No
        credentials, no access request, the same schema as the full set
        (hosp/ + icu/ CSV files). Used to develop and verify the converters
        of the nn project.

      -Full            : MIMIC-IV v3.1 (hosp + icu). This is a credentialed
        dataset: the account must be credentialed, the CITI training
        "Data or Specimens Only Research" must be approved and the data use
        agreement of the project must be signed. Two ways to authenticate:

        1. a personal access token of PhysioNet with the scope "Download data"
           (Settings > Tokens). It is taken from the environment variable
           PHYSIONET_TOKEN, or from the first line of tools/physionet.token
           (a local file, not in git; the token is sent as
           "Authorization: Bearer <token>" and is never printed).
        2. the credentials from tools/physionet.cred (line 1 - user, line 2 -
           password), sent as HTTP basic auth. The password never leaves the
           file.

        Without either of them the file tree of a credentialed project answers
        403, and the login page refuses the credentials.

    Files are fetched with curl (parallel, resume, retry). The listing of a
    directory is taken from the HTML page of PhysioNet.

    NOTE: keep this script ASCII-only. Windows PowerShell 5.1 reads a .ps1
    file without a BOM as ANSI, and non-ASCII text then breaks the quoting.

    Catalog: https://physionet.org/content/mimiciv/3.1/
    Demo:    https://physionet.org/content/mimic-iv-demo/2.2/
    Cite:    Johnson A, Bulgarelli L, Pollard T, Horng S, Celi LA, Mark R.
              MIMIC-IV (version 3.1). PhysioNet. doi: 10.13026/07hj-2a80
#>
param(
    [string]$OutDir = (Join-Path $PSScriptRoot '..\data\mimic_iv'),
    [switch]$Full,
    [string]$Version = '3.1',
    [int]$Parallel = 8
)

$ErrorActionPreference = 'Stop'
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'
$credFile = Join-Path $PSScriptRoot 'physionet.cred'
$tokenFile = Join-Path $PSScriptRoot 'physionet.token'

if ($Full) {
    $base = "https://physionet.org/files/mimiciv/$Version/"
    $dirs = @('hosp', 'icu')
    $needAuth = $true
}
else {
    $base = 'https://physionet.org/files/mimic-iv-demo/2.2/'
    $dirs = @('hosp', 'icu')
    $needAuth = $false
}

$authArgs = @()
if ($needAuth) {
    $token = $env:PHYSIONET_TOKEN
    if (-not $token -and (Test-Path $tokenFile)) {
        $token = ([System.IO.File]::ReadAllLines($tokenFile, [Text.Encoding]::UTF8) |
            Select-Object -First 1)
        $token = $token.Trim()
    }
    if ($token) {
        $authArgs = @('-H', ('Authorization: Bearer ' + $token))
        Write-Host 'auth: token (PHYSIONET_TOKEN or tools/physionet.token)'
    }
    else {
        if (-not (Test-Path $credFile)) { throw "no credentials: $credFile" }
        $lines = [System.IO.File]::ReadAllLines($credFile, [Text.Encoding]::UTF8)
        $user = $lines[0].Trim()
        $pass = $lines[1].Trim()
        $authArgs = @('-u', ($user + ':' + $pass))
        Write-Host 'auth: basic (tools/physionet.cred)'
    }
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Get-Listing($url) {
    $html = & $curl -sS -L --max-time 120 @authArgs $url
    if ($LASTEXITCODE -ne 0) { throw "listing failed: $url" }
    $names = @()
    foreach ($m in [regex]::Matches($html, 'href="([^"]+\.csv\.gz)"')) {
        $names += $m.Groups[1].Value
    }
    return $names | Sort-Object -Unique
}

$total = 0
foreach ($d in $dirs) {
    $url = $base + $d + '/'
    Write-Host "listing: $url"
    $names = Get-Listing $url
    if ($names.Count -eq 0) {
        Write-Host ("  no files in {0}" -f $d)
        if ($needAuth) {
            Write-Host ('  ACCESS DENIED: the file tree of a credentialed project answers 403.')
            Write-Host ('  The account must be credentialed, the CITI training "Data or Specimens')
            Write-Host ('  Only Research" must be approved, and the data use agreement of the')
            Write-Host ('  project must be signed. A personal access token (Settings > Tokens,')
            Write-Host ('  scope "Download data") can be given in PHYSIONET_TOKEN.')
        }
        continue
    }
    $targetDir = Join-Path $OutDir $d
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null

    $args = @('--parallel', "--parallel-max", $Parallel, '--retry', '3', '--retry-delay', '2',
        '-s', '-S')
    $args += $authArgs
    $pending = 0
    foreach ($n in $names) {
        $leaf = Split-Path $n -Leaf
        $target = Join-Path $targetDir $leaf
        if ((Test-Path $target) -and ((Get-Item $target).Length -gt 0)) {
            Write-Host "  have: $leaf"
            continue
        }
        $args += @('-o', $target, ($url + $leaf))
        $pending++
    }
    if ($pending -gt 0) {
        Write-Host "  downloading $pending files"
        & $curl @args 2>$null
        if ($LASTEXITCODE -ne 0) { throw "download failed in $d" }
    }

    $files = Get-ChildItem $targetDir -Filter '*.csv.gz' -File
    $bytes = ($files | Measure-Object -Property Length -Sum).Sum
    $total += $bytes
    Write-Host ("  $d : files=" + $files.Count + ", size=" + [Math]::Round($bytes / 1MB, 1) + " MB")
}

Write-Host ("done: " + [Math]::Round($total / 1MB, 1) + " MB in " + $OutDir)
