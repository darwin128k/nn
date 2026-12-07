<#
.SYNOPSIS
    Скачивает открытые данные VitalDB (PhysioNet 1.0.0) для выученного дня.

.DESCRIPTION
    Нужны две таблицы: клиническая (картина пациента) и лабораторные
    результаты с привязкой ко времени. Обе — public domain на PhysioNet,
    лицензия CC BY 4.0.

    Каталог: https://physionet.org/content/vitaldb/1.0.0/
    Цитата: Lee HC, Park Y, Yoon SB, Yang SM, Park D, Jung CW. VitalDB, a
    high-fidelity multi-parameter vital signs database in surgical patients.
    Sci Data. 2022 Jun 8;9(1):279. doi: 10.1038/s41597-022-01411-5
#>
param(
    [string]$OutDir = (Join-Path $PSScriptRoot '..\data\vitaldb')
)

$ErrorActionPreference = 'Stop'

$base = 'https://physionet.org/files/vitaldb/1.0.0/'
$files = @(
    'clinical_data.csv',
    'clinical_parameters.csv',
    'lab_data.csv',
    'lab_parameters.csv'
)

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

foreach ($name in $files) {
    $target = Join-Path $OutDir $name
    if (Test-Path $target) {
        Write-Host "уже есть: $name"
        continue
    }
    Write-Host "качаю: $name"
    Invoke-WebRequest -Uri ($base + $name) -OutFile $target -UseBasicParsing
}

Get-ChildItem $OutDir | Select-Object Name, Length
