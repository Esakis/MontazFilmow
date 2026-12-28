#requires -Version 5.1
param([switch]$Worker)
$ErrorActionPreference = 'Stop'
if (-not $Worker) {
    & (Get-Process -Id $PID).Path -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Worker
    exit $LASTEXITCODE
}
try {
    $projectRoot = Split-Path -Parent $PSScriptRoot
    $config = Import-PowerShellDataFile -LiteralPath (Join-Path $projectRoot 'local.paths.psd1')
    function Resolve-Dependency([string]$name) {
        $value = $config[$name]
        if ($value -isnot [string] -or [string]::IsNullOrWhiteSpace($value)) { throw "Brak $name w local.paths.psd1" }
        if (-not [IO.Path]::IsPathRooted($value)) { $value = Join-Path $projectRoot $value }
        $item = Get-Item -LiteralPath $value
        if (-not $item.PSIsContainer) { throw "$name nie jest katalogiem: $value" }
        return $item.FullName
    }
    $QtRoot = Resolve-Dependency 'QtRoot'
    $FFmpegRoot = Resolve-Dependency 'FFmpegRoot'
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Nie znaleziono Visual Studio z MSVC x64.' }
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    $env:PATH = "$(Join-Path $FFmpegRoot 'bin');$(Join-Path $QtRoot 'bin');$env:PATH"
    $cmakeDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $env:PATH = "$(Join-Path $cmakeDir 'CMake\bin');$(Join-Path $cmakeDir 'Ninja');$env:PATH"
    Set-Location -LiteralPath $projectRoot
    & cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$QtRoot" "-DFFMPEG_ROOT=$FFmpegRoot" -DBUILD_TESTING=ON
    if ($LASTEXITCODE -ne 0) { throw "Konfiguracja CMake nie powiodła się: $LASTEXITCODE" }
    & cmake --build build/release --parallel 6
    if ($LASTEXITCODE -ne 0) { throw "Kompilacja nie powiodła się: $LASTEXITCODE" }
    & (Join-Path $PSScriptRoot 'fixtures.ps1')
    if ($LASTEXITCODE -ne 0) { throw "Przygotowanie próbek nie powiodło się: $LASTEXITCODE" }
    & ctest --test-dir build/release --output-on-failure --no-tests=error
    if ($LASTEXITCODE -ne 0) { throw "Test CTest nie powiódł się: $LASTEXITCODE" }
} catch {
    Write-Error $_
    exit 1
}
exit 0


