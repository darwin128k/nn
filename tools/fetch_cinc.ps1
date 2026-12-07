# Скачать набор CinC Challenge 2012 (PhysioNet, открытый доступ) и распаковать.
#
# Набор: «Predicting Mortality of ICU Patients» — 12 000 коек ОРИТ, первые 48
# часов, Open Data Commons, без анкеты и без соглашения. Состав:
#
#   Outcomes-a.txt / Outcomes-b.txt / Outcomes-c.txt — исходы по каждому набору
#       (RecordID, SAPS-I, SOFA, длина пребывания, выжил, умер в больнице);
#   set-a.tar.gz / set-b.tar.gz / set-c.tar.gz — сами записи, по 4 000 коек.
#
# Докачка: сервер поддерживает range-запросы, поэтому каждый файл тянется с
# продолжением (-C -) и повторами: сеть до physionet.org медленная (около
# 20 КБ/с), и без докачки файл в 6,6 МБ просто не успевает.
#
# Запуск: powershell -ExecutionPolicy Bypass -File tools/fetch_cinc.ps1

$ErrorActionPreference = 'Stop'

$base = 'https://physionet.org/files/challenge-2012/1.0.0'
$dir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$target = Join-Path $dir 'data/cinc2012'

New-Item -ItemType Directory -Force -Path $target | Out-Null

$files = @('Outcomes-a.txt', 'Outcomes-b.txt', 'Outcomes-c.txt',
           'set-a.tar.gz', 'set-b.tar.gz', 'set-c.tar.gz')

foreach ($name in $files) {
    $out = Join-Path $target $name
    if ((Test-Path $out) -and ((Get-Item $out).Length -gt 0)) {
        Write-Host "${name}: уже скачан ($((Get-Item $out).Length) б)"
        continue
    }
    Write-Host "${name}: качаю..."
    & curl.exe -sS -L --retry 8 --retry-delay 5 -C - --max-time 3600 -o $out "$base/$name"
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "${name}: curl вернул $LASTEXITCODE, докачка продолжится при следующем запуске"
    }
}

# Распаковка наборов с записями: tar есть в Windows штатно.
foreach ($name in @('set-a', 'set-b', 'set-c')) {
    $archive = Join-Path $target "$name.tar.gz"
    $folder = Join-Path $target $name
    if (-not (Test-Path $archive)) {
        continue
    }
    if ((Test-Path $folder) -and (Get-ChildItem $folder -Filter '*.txt' -ErrorAction SilentlyContinue).Count -gt 0) {
        Write-Host "${name}: уже распакован"
        continue
    }
    Write-Host "${name}: распаковываю..."
    & tar -xzf $archive -C $target
}

Get-ChildItem $target -File | ForEach-Object { '{0,-24} {1,10}' -f $_.Name, $_.Length }
