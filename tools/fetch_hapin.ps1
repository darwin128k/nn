# Скачивание набора HAPIN (детские измерения дыхания и насыщения).
# Источник: HAPIN Trial Deidentified 1.0 Full Datasets, UNC Dataverse,
# doi:10.15139/S3/E5YIFW. Набор открытый: все файлы unrestricted, заявка на
# доступ не нужна — в отличие от Mwaniki (Harvard Dataverse, restricted).
#
# Нужен файл формы ребёнка (Cform) и словари переменных к нему.
#
# Использование: powershell -ExecutionPolicy Bypass -File tools\fetch_hapin.ps1
#
# Файл сохранён в UTF-8 с BOM: PowerShell 5.1 без BOM читает .ps1 как ANSI,
# и русский текст в строке с кавычками ломает разбор скрипта.

$ErrorActionPreference = 'Stop'

$base = 'https://dataverse.unc.edu/api/access/datafile'
$out  = Join-Path $PSScriptRoot '..\data\hapin'
New-Item -ItemType Directory -Force -Path $out | Out-Null

# id файлов в наборе (Dataverse API отдаёт их по persistentId набора)
$files = @{
    7557097 = 'HAPIN_Cform_ITT_20230728_unfmt.tab'   # форма ребёнка: RR и SpO2
    7557117 = 'Cform data dictionary quick view.xlsx'
    7557114 = 'H1form data dictionary quick view.xlsx'
    7557091 = 'H2form data dictionary quick view.xlsx'
    7557106 = 'H3form data dictionary quick view.xlsx'
    7557088 = 'Aform data dictionary quick view.xlsx'
    7557089 = 'A26 data dictionary quick view.xlsx'
    7557099 = 'A31 data dictionary quick view.xlsx'
    7557084 = '00_README FOR HAPIN DATAVERSE.HAPIN 1.0 Complete.docx'
}

foreach ($id in ($files.Keys | Sort-Object)) {
    $name = $files[$id]
    $dest = Join-Path $out $name
    if (Test-Path $dest) {
        Write-Host ("skip  {0,-48} {1,8} КБ" -f $name, [math]::Round((Get-Item $dest).Length / 1KB))
        continue
    }
    try {
        Invoke-WebRequest -Uri "$base/$id" -OutFile $dest -TimeoutSec 600 -UseBasicParsing
        Write-Host ("ok    {0,-48} {1,8} КБ" -f $name, [math]::Round((Get-Item $dest).Length / 1KB))
    } catch {
        Write-Host ("FAIL  {0,-48} {1}" -f $name, $_.Exception.Message)
    }
}

$total = Get-ChildItem $out | Measure-Object -Property Length -Sum
Write-Host ("скачано {0} файлов, {1} МБ" -f $total.Count, [math]::Round($total.Sum / 1MB))
