#requires -Version 5.1
param([switch]$Worker)
$ErrorActionPreference = 'Stop'
if (-not $Worker) {
    & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Worker
    exit $LASTEXITCODE
}
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
$config = Import-PowerShellDataFile -LiteralPath (Join-Path $root 'local.paths.psd1')
function Resolve-Dependency([string]$name) {
    $value = $config[$name]
    if (-not [IO.Path]::IsPathRooted($value)) { $value = Join-Path $root $value }
    return (Resolve-Path -LiteralPath $value).Path
}
$qt = Resolve-Dependency 'QtRoot'
$ffmpeg = Resolve-Dependency 'FFmpegRoot'
$env:PATH = "$(Join-Path $ffmpeg 'bin');$(Join-Path $qt 'bin');$env:PATH"
$env:MONTAZ_TEST_RTX = '1'
$env:MONTAZ_STRESS_CYCLES = '20'
$evidence = Join-Path $root ('build\evidence\T63-stress-' + [guid]::NewGuid().ToString())
New-Item -ItemType Directory -Force -Path $evidence | Out-Null
Write-Host "Dowody: $evidence"
foreach ($scale in @(100,125)) {
    $env:QT_SCALE_FACTOR = if ($scale -eq 100) { '1' } else { '1.25' }
    $prefix = Join-Path $evidence "scale-$scale"
    & cmd /c "`"build\release\tst_failure.exe`" stressCycles -o `"$prefix-test.txt,txt`" 1> `"$prefix-stdout.txt`" 2> `"$prefix-stderr.txt`""
    $result = $LASTEXITCODE
    Add-Content -LiteralPath "$prefix-test.txt" -Value "exit=$result"
    if ($result -ne 0) { exit $result }
}
exit 0
