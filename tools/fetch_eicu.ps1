# Скачать набор eICU-CRD Demo v2.0 (PhysioNet, открытый доступ).
#
# Набор: eICU Collaborative Research Database, демо-версия — 2 500 коек ОРИТ,
# 20 больниц, Open Data Commons, без анкеты и без соглашения. В дереве eva
# это второй открытый источник для конвейера SOFA-6 (первый — CinC 2012).
#
# Файлы: таблицы каталога в gzip, плюс SHA256SUMS.txt для проверки и
# LICENSE.txt с условиями. Суммы сверяются после загрузки: счётчик sha256sum
# есть в Windows штатно.
#
# Докачка: сервер поддерживает range-запросы, поэтому каждый файл тянется с
# продолжением (-C -); сеть до physionet.org медленная, и самые большие файлы
# (vitalPeriodic, vitalAperiodic) по 16,8 МБ требуют нескольких попыток.
#
# Запуск: powershell -ExecutionPolicy Bypass -File tools/fetch_eicu.ps1

$ErrorActionPreference = 'Stop'

$base = 'https://physionet.org/files/eicu-crd-demo/2.0'
$dir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$target = Join-Path $dir 'data/eicu_crd_demo'

New-Item -ItemType Directory -Force -Path $target | Out-Null

foreach ($name in @('SHA256SUMS.txt', 'LICENSE.txt')) {
    $out = Join-Path $target $name
    if ((Test-Path $out) -and ((Get-Item $out).Length -gt 0)) {
        continue
    }
    & curl.exe -sS -L --retry 8 --retry-delay 5 -C - --max-time 3600 -o $out "$base/$name"
}

# Список файлов берём из SHA256SUMS.txt: он уже лежит рядом и перечисляет
# ровно те таблицы, что входят в демо-набор.
$sums = Get-Content (Join-Path $target 'SHA256SUMS.txt')
$names = @()
foreach ($line in $sums) {
    if ($line -match '([A-Za-z0-9_.-]+\.csv\.gz)') {
        $names += $Matches[1]
    }
}
if ($names.Count -eq 0) {
    Write-Warning 'SHA256SUMS.txt не дал списка файлов'
    exit 1
}

foreach ($name in $names) {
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

# Сверка сумм: разделённое пробелом «сумма  имя».
$bad = 0
foreach ($line in $sums) {
    if ($line -match '^([0-9a-fA-F]{64})\s+\*?(.+)$') {
        $want = $Matches[1].ToLower()
        $file = $Matches[2].Trim()
        $path = Join-Path $target $file
        if (-not (Test-Path $path)) {
            Write-Warning "${file}: нет файла"
            $bad++
            continue
        }
        $got = (Get-FileHash -Path $path -Algorithm SHA256).Hash.ToLower()
        if ($got -ne $want) {
            Write-Warning "${file}: сумма не сходится"
            $bad++
        }
    }
}
if ($bad -eq 0) {
    Write-Host "все суммы сошлись ($($names.Count) файлов)"
} else {
    Write-Warning "расходятся сумм: $bad"
}

Get-ChildItem $target -File | ForEach-Object { '{0,-28} {1,10}' -f $_.Name, $_.Length }
