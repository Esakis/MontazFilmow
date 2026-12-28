#requires -Version 5.1

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$issues = [System.Collections.Generic.List[string]]::new()

function Report-Issue($Name, $Message) {
    $entry = "$Name — $Message"
    $issues.Add($entry)
    Write-Host "[BŁĄD] $entry"
}

function Invoke-Probe($Executable, [string[]]$Arguments) {
    # Windows PowerShell może zapisać stderr programu jako rekordy błędów.
    $ErrorActionPreference = 'Continue'
    $global:LASTEXITCODE = $null
    $output = & $Executable @Arguments 2>&1
    $code = $global:LASTEXITCODE
    if ($null -eq $code -or $code -ne 0) {
        throw "Polecenie $Executable $($Arguments -join ' ') nie powiodło się (kod: $code)."
    }
    return ($output -join "`n")
}

function Find-Executable($Name, [string[]]$Candidates) {
    foreach ($candidate in $Candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return $candidate
        }
    }
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    return $command.Source
}

function Require-File($Root, $RelativePath) {
    $file = Join-Path $Root $RelativePath
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Brak pliku $file."
    }
    return $file
}

function Assert-X64($File, [switch]$RequireMsvc2022) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($File))
    try {
        if ($reader.ReadUInt16() -ne 0x5A4D) {
            throw "Nieprawidłowy nagłówek programu Windows w $File."
        }
        $reader.BaseStream.Position = 0x3C
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Plik $File nie jest plikiem PE x64."
        }
        if ($RequireMsvc2022) {
            # Po polu Machine pozostało 18 bajtów nagłówka COFF.
            $reader.BaseStream.Position += 18
            $magic = $reader.ReadUInt16()
            $linkerMajor = $reader.ReadByte()
            $linkerMinor = $reader.ReadByte()
            if ($magic -ne 0x20B -or $linkerMajor -ne 14 -or $linkerMinor -lt 30 -or $linkerMinor -ge 50) {
                throw "Plik $File ma wersję linkera $linkerMajor.$linkerMinor. Wymagano linkera MSVC 2022."
            }
        }
    } finally {
        $reader.Dispose()
    }
}

function Get-DependencyRoots($Key, [string[]]$Candidates) {
    if ($config.ContainsKey($Key)) {
        $path = $config[$Key]
        if ($path -isnot [string] -or [string]::IsNullOrWhiteSpace($path)) {
            throw "Klucz $Key musi wskazywać katalog."
        }
        if ($path -notmatch '^(?:[A-Za-z]:[\\/]|\\\\|//)') {
            if ([IO.Path]::IsPathRooted($path)) {
                throw "Ścieżka $Key musi być pełna lub względna wobec projektu."
            }
            $path = Join-Path $projectRoot $path
        }
        if (-not (Test-Path -LiteralPath $path -PathType Container)) {
            throw "Katalog $Key nie istnieje ($path)."
        }
        return (Get-Item -LiteralPath $path).FullName
    }

    $existing = @($Candidates | Where-Object {
        $_ -and (Test-Path -LiteralPath $_ -PathType Container)
    })
    if ($existing.Count -eq 0) {
        throw "Brak instalacji. Wskaż jej katalog przez $Key w local.paths.psd1."
    }
    return ($existing | Select-Object -Unique)
}

$config = @{}
$configPath = Join-Path $projectRoot 'local.paths.psd1'
if (Test-Path -LiteralPath $configPath) {
    try {
        $config = Import-PowerShellDataFile -LiteralPath $configPath -ErrorAction Stop
    } catch {
        $config = @{}
        Report-Issue 'Konfiguracja' "Nie można odczytać $configPath jako pliku danych PowerShell."
    }
}

$vsPaths = @()
try {
    $installer = @()
    if (${env:ProgramFiles(x86)}) {
        $installer += Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    }
    $vswhere = Find-Executable 'vswhere.exe' $installer
    if (-not $vswhere) { throw 'Brak vswhere.exe.' }
    Write-Host "vswhere $([Diagnostics.FileVersionInfo]::GetVersionInfo($vswhere).FileVersion) — $vswhere"

    $savedEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        $json = Invoke-Probe $vswhere @('-products', '*', '-version', '[17.0,18.0)', '-format', 'json', '-utf8')
    } finally {
        [Console]::OutputEncoding = $savedEncoding
    }
    $installed = ConvertFrom-Json -InputObject $json
    $instances = @($installed | Where-Object { $_.installationPath })
    if ($instances.Count -eq 0) { throw 'Brak instalacji Visual Studio 2022.' }
    foreach ($instance in $instances) {
        Write-Host "Visual Studio 2022 $($instance.installationVersion) — $($instance.installationPath)"
        $vsPaths += $instance.installationPath
    }
} catch {
    Report-Issue 'vswhere / Visual Studio 2022' $_.Exception.Message
}

$compiler = $null
foreach ($vsPath in $vsPaths) {
    $tools = Join-Path $vsPath 'VC\Tools\MSVC'
    if (-not (Test-Path -LiteralPath $tools -PathType Container)) { continue }
    foreach ($toolset in (Get-ChildItem -LiteralPath $tools -Directory |
            Where-Object { $_.Name -match '^14\.[34]\d\.\d+$' } |
            Sort-Object -Property { [version]$_.Name } -Descending)) {
        $candidate = Join-Path $toolset.FullName 'bin\Hostx64\x64\cl.exe'
        if ((Test-Path -LiteralPath $candidate -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $toolset.FullName 'bin\Hostx64\x64\link.exe') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $toolset.FullName 'include\vector') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $toolset.FullName 'lib\x64\msvcrt.lib') -PathType Leaf)) {
            $compiler = $candidate
            Write-Host "MSVC v143 x64 $($toolset.Name) — $compiler"
            break
        }
    }
    if ($compiler) { break }
}
if (-not $compiler) { Report-Issue 'MSVC' 'Brak kompletnego zestawu v143 Hostx64/x64.' }

$sdkRegistry = Get-ItemProperty -LiteralPath @(
    'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots'
    'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots'
) -ErrorAction SilentlyContinue
$sdkRoots = @($env:WindowsSdkDir) + @($sdkRegistry | ForEach-Object { $_.KitsRoot10 })
if (${env:ProgramFiles(x86)}) {
    $sdkRoots += Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
}
$sdk = $null
foreach ($sdkRoot in ($sdkRoots | Where-Object { $_ } | Select-Object -Unique)) {
    if (-not (Test-Path -LiteralPath $sdkRoot -PathType Container -ErrorAction SilentlyContinue)) { continue }
    $include = Join-Path $sdkRoot 'Include'
    if (-not (Test-Path -LiteralPath $include -PathType Container)) { continue }
    foreach ($versionDir in (Get-ChildItem -LiteralPath $include -Directory |
            Where-Object { $_.Name -match '^10\.\d+\.\d+\.\d+$' } |
            Sort-Object -Property { [version]$_.Name } -Descending)) {
        $version = $versionDir.Name
        $required = @("Include\$version\um\Windows.h", "Include\$version\ucrt\stdio.h",
            "Include\$version\shared\sdkddkver.h", "Lib\$version\um\x64\kernel32.lib",
            "Lib\$version\ucrt\x64\ucrt.lib", "bin\$version\x64\rc.exe")
        $missing = $required | Where-Object {
            -not (Test-Path -LiteralPath (Join-Path $sdkRoot $_) -PathType Leaf)
        }
        if (-not $missing) {
            $sdk = $version
            Write-Host "Windows SDK x64 $sdk — $sdkRoot"
            break
        }
    }
    if ($sdk) { break }
}
if (-not $sdk) { Report-Issue 'Windows SDK' 'Brak spójnej wersji nagłówków, bibliotek i narzędzi x64.' }

$vsCmakeRoots = @($vsPaths | ForEach-Object {
    Join-Path $_ 'Common7\IDE\CommonExtensions\Microsoft\CMake'
})
foreach ($name in @('CMake', 'Ninja')) {
    $bundledPath = 'CMake\bin\cmake.exe'
    if ($name -eq 'Ninja') { $bundledPath = 'Ninja\ninja.exe' }
    $exeName = "$($name.ToLowerInvariant()).exe"
    $candidates = @(Get-Command $exeName -CommandType Application -All -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Source })
    $candidates += @($vsCmakeRoots | ForEach-Object { Join-Path $_ $bundledPath })
    $found = $false
    foreach ($candidate in ($candidates | Where-Object { $_ } | Select-Object -Unique)) {
        if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) { continue }
        try {
            $output = Invoke-Probe $candidate @('--version')
            if ($output -notmatch '\b(\d+\.\d+(?:\.\d+)?)\b') { throw 'Brak numeru wersji.' }
            $version = [version]$Matches[1]
            if ($name -eq 'CMake' -and $version -lt [version]'3.24') {
                throw "Wersja $version jest starsza niż 3.24."
            }
            Write-Host "$name $version — $candidate"
            $found = $true
            break
        } catch {
            Write-Host "[NIEZGODNOŚĆ] $name — $candidate — $($_.Exception.Message)"
        }
    }
    if (-not $found) { Report-Issue $name "Brak zgodnego $exeName w PATH lub Visual Studio." }
}

function Confirm-Qt($Root) {
    $tool = Join-Path $Root 'bin\qmake.exe'
    $query = '-query'
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        $tool = Join-Path $Root 'bin\qtpaths.exe'
        if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
            throw "Brak qmake.exe lub qtpaths.exe w $Root\bin."
        }
        $query = '--query'
    }
    Assert-X64 $tool
    $version = (Invoke-Probe $tool @($query, 'QT_VERSION')).Trim()
    Write-Host "Qt $version — $tool"
    $spec = (Invoke-Probe $tool @($query, 'QMAKE_XSPEC')).Trim()
    if ($version -notmatch '^6\.8\.\d+$' -or $spec -ne 'win32-msvc') {
        throw "Wykryto Qt $version ($spec). Wymagano Qt 6.8.x dla MSVC."
    }
    $null = Require-File $Root 'lib\cmake\Qt6\Qt6Config.cmake'
    foreach ($module in @('Core', 'Gui', 'Qml', 'Quick', 'QuickControls2', 'Multimedia', 'Test')) {
        $null = Require-File $Root "lib\cmake\Qt6$module\Qt6${module}Config.cmake"
        $null = Require-File $Root "lib\Qt6$module.lib"
        $null = Require-File $Root "include\Qt$module\Qt$module"
        Assert-X64 (Require-File $Root "bin\Qt6$module.dll") -RequireMsvc2022:($module -eq 'Core')
    }
    Write-Host "  Qt MSVC 2022 x64 — $Root"
}

function Confirm-FFmpeg($Root) {
    $ffmpeg = Require-File $Root 'bin\ffmpeg.exe'
    Assert-X64 $ffmpeg
    $ffmpegInfo = Invoke-Probe $ffmpeg @('-version')
    $ffmpegVersion = [regex]::Match($ffmpegInfo, '(?m)^ffmpeg version (\S+)').Groups[1].Value
    Write-Host "FFmpeg $ffmpegVersion — $ffmpeg"
    $ffprobe = Require-File $Root 'bin\ffprobe.exe'
    Assert-X64 $ffprobe
    $ffprobeInfo = Invoke-Probe $ffprobe @('-version')
    $ffprobeVersion = [regex]::Match($ffprobeInfo, '(?m)^ffprobe version (\S+)').Groups[1].Value
    Write-Host "  ffprobe $ffprobeVersion — $ffprobe"
    if (-not $ffmpegVersion -or $ffmpegVersion -ne $ffprobeVersion) {
        throw "Niezgodne wersje CLI (ffmpeg $ffmpegVersion, ffprobe $ffprobeVersion)."
    }
    $build = Invoke-Probe $ffmpeg @('-buildconf')
    if ($build -notmatch '(?m)(?:^|\s)--enable-shared(?:\s|$)') {
        throw "FFmpeg $ffmpegVersion nie został zbudowany z --enable-shared."
    }
    $licenseFlags = @([regex]::Matches($build, '(?m)(?:^|\s)(--(?:enable|disable)-(?:gpl|version3|nonfree))(?=\s|$)') |
        ForEach-Object { $_.Groups[1].Value })
    if ($licenseFlags.Count -gt 0) {
        Write-Host "  Opcje licencji FFmpeg — $($licenseFlags -join ', ')"
    }
    $license = Invoke-Probe $ffmpeg @('-hide_banner', '-L')
    Write-Host $license.Trim()

    $encoders = Invoke-Probe $ffmpeg @('-hide_banner', '-encoders')
    $filters = Invoke-Probe $ffmpeg @('-hide_banner', '-filters')
    foreach ($encoder in @('libx264', 'aac')) {
        if ($encoders -notmatch "(?m)^\s*[VA][A-Z.]{5}\s+$encoder\s") {
            throw "Brak wymaganego kodera $encoder w $ffmpeg."
        }
        Write-Host "  Koder $encoder — dostępny"
    }
    foreach ($filter in @('atempo', 'drawtext')) {
        if ($filters -notmatch "(?m)^\s*[TSC.]{2,3}\s+$([regex]::Escape($filter))(?=\s|$)") {
            throw "Brak wymaganego filtra $filter w $ffmpeg."
        }
        Write-Host "  Filtr $filter — dostępny"
    }
    if ($encoders -match '(?m)^\s*V[A-Z.]{5}\s+h264_nvenc\s') {
        Write-Host '  Koder h264_nvenc — obecny na liście koderów'
    } else {
        Write-Host '  Koder opcjonalny h264_nvenc — brak'
    }
    foreach ($component in @('avcodec', 'avformat', 'avutil', 'avfilter', 'swscale', 'swresample')) {
        $library = "lib$component"
        $null = Require-File $Root "include\$library\$component.h"
        $null = Require-File $Root "lib\$component.lib"
        $macro = $library.ToUpperInvariant() + '_VERSION_MAJOR'
        $major = $null
        foreach ($header in @('version_major.h', 'version.h')) {
            $path = Join-Path $Root "include\$library\$header"
            if ((Test-Path -LiteralPath $path -PathType Leaf) -and
                ((Get-Content -LiteralPath $path -Raw) -match "(?m)^\s*#\s*define\s+$macro\s+(\d+)\b")) {
                $major = $Matches[1]
                break
            }
        }
        if (-not $major) { throw "Brak wersji major w nagłówkach $library." }
        foreach ($info in @($ffmpegInfo, $ffprobeInfo)) {
            if ($info -notmatch "(?m)^\s*$library\s+$major\s*\.\s*\d+\s*\.\s*\d+\s*/\s*$major\s*\.") {
                throw "Wersja $library zgłaszana przez CLI nie pasuje do nagłówków (major $major)."
            }
        }
        Assert-X64 (Require-File $Root "bin\$component-$major.dll")
        Write-Host "  $library major $major — $component-$major.dll"
    }
    Write-Host "  FFmpeg shared x64 — $Root"
}

$localQt = Join-Path $projectRoot 'deps\qt'
$qtCandidates = @($localQt, $env:QTDIR)
$qtLocations = @($localQt)
$ffmpegCandidates = @((Join-Path $projectRoot 'deps\ffmpeg'), $env:FFMPEG_ROOT)
foreach ($drive in (@($env:SystemDrive, [IO.Path]::GetPathRoot($projectRoot)) | Select-Object -Unique)) {
    if ($drive) {
        $qtLocations += Join-Path $drive 'Qt'
        $ffmpegCandidates += Join-Path $drive 'ffmpeg'
    }
}
foreach ($location in $qtLocations) {
    if (Test-Path -LiteralPath $location -PathType Container) {
        $qtCandidates += @(Get-ChildItem -LiteralPath $location -Directory -Filter '6.8.*' |
            ForEach-Object { Join-Path $_.FullName 'msvc2022_64' })
    }
}
foreach ($dependency in @('Qt', 'FFmpeg')) {
    if ($dependency -eq 'Qt') {
        $candidates = $qtCandidates
        $commands = @('qmake.exe', 'qtpaths.exe')
    } else {
        $candidates = $ffmpegCandidates
        $commands = @('ffmpeg.exe', 'ffprobe.exe')
    }
    $candidates += @(Get-Command $commands -CommandType Application -All -ErrorAction SilentlyContinue |
        ForEach-Object { Split-Path -Parent (Split-Path -Parent $_.Source) })

    try {
        $roots = @(Get-DependencyRoots "${dependency}Root" $candidates)
        $found = $false
        foreach ($root in $roots) {
            try {
                & "Confirm-$dependency" $root
                $found = $true
                break
            } catch {
                Write-Host "[NIEZGODNOŚĆ] $dependency — $root — $($_.Exception.Message)"
            }
        }
        if (-not $found) { throw 'Brak kompletnej, zgodnej instalacji.' }
    } catch {
        Report-Issue $dependency $_.Exception.Message
    }
}

if ($issues.Count -gt 0) {
    Write-Host "Wykryto problemy ($($issues.Count))."
    exit 1
}
Write-Host 'Diagnostyka narzędzi i bibliotek zakończona pomyślnie.'
exit 0
