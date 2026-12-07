# Download World Bank country-year indicators (World Bank Open Data API).
# Source: https://api.worldbank.org/v2 - open API, no key, no registration.
#
# Usage: powershell -ExecutionPolicy Bypass -File tools\fetch_world_bank.ps1
#
# ASCII only on purpose: PowerShell 5.1 reads a .ps1 without BOM as ANSI and
# breaks on non-ASCII comments.
#
# Files written to data\world:
#   countries.json        - the country list (ISO3 code, name, region)
#   indicator_<code>.json - one panel per indicator, all countries, 1990-2025
#   spot_<cc>_<code>.json - spot check: one country, one indicator, same years
#
# The API throttles: it answers 404 on repeated requests, so there is a pause
# between requests and a retry on failure.

$ErrorActionPreference = 'Stop'

$out = Join-Path $PSScriptRoot '..\data\world'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$first = 1990
$last  = 2025

# Indicator codes of the World Bank Open Data.
$indicators = @(
    'NY.GDP.PCAP.CD',    # GDP per capita (current US$)
    'SH.XPD.CHEX.PC.CD', # Health expenditure per capita (current US$)
    'SH.MED.BEDS.ZS',    # Hospital beds per 1000 people
    'SH.MED.PHYS.ZS',    # Physicians per 1000 people
    'FP.CPI.TOTL.ZG',    # Inflation, consumer prices (annual %)
    'SL.UEM.TOTL.ZS',    # Unemployment, total (% of labor force)
    'GC.TAX.TOTL.GD.ZS', # Tax revenue (% of GDP)
    'SH.XPD.GHED.PC.CD', # Domestic general government health expenditure per capita (current US$)
    'SH.XPD.OOPC.CH.ZS', # Out-of-pocket health expenditure (% of current health expenditure)
    'SP.POP.TOTL'       # Population, total
)

# Spot check countries: one request per country and indicator, shaped
# differently from the panel, so a parser mistake shows up as a mismatch.
$spotCountries = @('RUS', 'USA', 'BRA')
$spotIndicators = @('NY.GDP.PCAP.CD', 'SH.XPD.CHEX.PC.CD')

$pauseMs = 1200
$retries = 4

function Get-Api([string]$url, [string]$dest) {
    for ($try = 1; $try -le $retries; $try++) {
        try {
            Invoke-WebRequest -Uri $url -OutFile $dest -TimeoutSec 600 -UseBasicParsing
            $kb = [math]::Round((Get-Item $dest).Length / 1KB)
            Write-Host ("ok    {0,-52} {1,8} КБ" -f (Split-Path $dest -Leaf), $kb)
            Start-Sleep -Milliseconds $pauseMs
            return $true
        } catch {
            Write-Host ("retry {0} of {1}  {2}" -f $try, $retries, $_.Exception.Message)
            Start-Sleep -Milliseconds ($pauseMs * $try)
        }
    }
    Write-Host ("FAIL  {0}" -f $url)
    return $false
}

$failed = 0

$countries = Join-Path $out 'countries.json'
if (Test-Path $countries) {
    Write-Host ("skip  countries.json {0} КБ" -f [math]::Round((Get-Item $countries).Length / 1KB))
} elseif (-not (Get-Api "https://api.worldbank.org/v2/country?format=json&per_page=400" $countries)) {
    $failed++
}

foreach ($code in $indicators) {
    $name = "indicator_$code.json"
    $dest = Join-Path $out $name
    if (Test-Path $dest) {
        Write-Host ("skip  {0,-52} {1,8} КБ" -f $name, [math]::Round((Get-Item $dest).Length / 1KB))
        continue
    }
    $url = "https://api.worldbank.org/v2/country/ALL/indicator/$code" +
           "?format=json&per_page=20000&date=$first`:$last"
    if (-not (Get-Api $url $dest)) {
        $failed++
    }
}

foreach ($cc in $spotCountries) {
    foreach ($code in $spotIndicators) {
        $name = "spot_${cc}_$code.json"
        $dest = Join-Path $out $name
        if (Test-Path $dest) {
            Write-Host ("skip  {0,-52} {1,8} КБ" -f $name, [math]::Round((Get-Item $dest).Length / 1KB))
            continue
        }
        $url = "https://api.worldbank.org/v2/country/$cc/indicator/$code" +
               "?format=json&per_page=100&date=$first`:$last"
        if (-not (Get-Api $url $dest)) {
            $failed++
        }
    }
}

$total = Get-ChildItem $out | Measure-Object -Property Length -Sum
Write-Host ("files {0}, {1} МБ, failed {2}" -f $total.Count, [math]::Round($total.Sum / 1MB), $failed)
if ($failed -gt 0) {
    exit 1
}
