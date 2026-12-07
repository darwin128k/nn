# Скачивание публичных данных NHANES (CDC/NCHS).
# Файлы XPORT v5 (`.xpt`) + кодовые книги (`.htm`) с переменными и единицами.
# Источник: https://wwwn.cdc.gov/Nchs/Nhanes/ — public use, public domain.
#
# Использование: powershell -ExecutionPolicy Bypass -File tools\fetch_nhanes.ps1

$ErrorActionPreference = 'Stop'

$base = 'https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public'
$out  = Join-Path $PSScriptRoot '..\data\nhanes'
New-Item -ItemType Directory -Force -Path $out | Out-Null

# цикл => год в URL
$cycles = @(
    @{ suffix = 'I'; year = '2015'; label = '2015-2016' },
    @{ suffix = 'J'; year = '2017'; label = '2017-2018' },
    @{ suffix = 'L'; year = '2021'; label = '2021-2023' }
)

# файлы данных: DEMO/BMX/CBC/GLU/TCHOL/BIOPRO есть везде, давление у L — BPXO.
# Эндокринные файлы: TFR (профиль щитовидной железы), GHB (гликированный
# гемоглобин), VID (витамин D), INS (инсулин) - есть в циклах I, J, L.
$common = @('DEMO', 'BMX', 'CBC', 'GLU', 'TCHOL', 'BIOPRO', 'TFR', 'GHB', 'VID', 'INS')
$perCycle = @{
    'I' = @('BPX')
    'J' = @('BPX')
    'L' = @('BPXO')
}

# Disease modules: what a person was told he has.
#   MCQ - medical conditions (asthma, arthritis, heart failure, heart attack,
#         stroke, liver, COPD, thyroid, gout, cancer; proxy reported for kids)
#   DIQ - diabetes (ever told, type, insulin)
#   BPQ - blood pressure and cholesterol (hypertension, high cholesterol)
$disease = @('MCQ', 'DIQ', 'BPQ')

foreach ($c in $cycles) {
    $sfx = $c.suffix
    $names = $common + $perCycle[$sfx] + $disease

    foreach ($n in $names) {
        $file = "${n}_${sfx}.xpt"
        $dest = Join-Path $out $file
        if (Test-Path $dest) { Write-Host "skip  $file"; continue }
        $url = "$base/$($c.year)/DataFiles/$file"
        try {
            Invoke-WebRequest -Uri $url -OutFile $dest -TimeoutSec 120 -UseBasicParsing
            Write-Host ("ok    {0,-14} {1,8} KB" -f $file, [math]::Round((Get-Item $dest).Length / 1KB))
        } catch {
            Write-Host ("FAIL  {0,-14} {1}" -f $file, $_.Exception.Message)
        }
    }

    # кодовая книга (переменные, единицы) — только для файлов с нужными полями
    foreach ($n in $names) {
        $book = "${n}_${sfx}.htm"
        $dest = Join-Path $out $book
        if (Test-Path $dest) { continue }
        $url = "$base/$($c.year)/DataFiles/$book"
        try {
            Invoke-WebRequest -Uri $url -OutFile $dest -TimeoutSec 120 -UseBasicParsing
        } catch {
            Write-Host ("FAIL book {0}" -f $book)
        }
    }
}

Write-Host "---"
Get-ChildItem $out -Filter *.xpt | Sort-Object Name |
    ForEach-Object { "{0,-16} {1,8} KB" -f $_.Name, [math]::Round($_.Length / 1KB) }
