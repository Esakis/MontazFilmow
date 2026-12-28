#requires -Version 5.1
param(
    [ValidateSet('Package','Installer')] [string]$Mode = 'Package',
    [string]$PackageDirectory,
    [string]$ManifestSha256,
    [string]$IsccPath
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$releaseVersion = '1.0.0-rc.1'
$installerName = "MontazFilmow-Setup-$releaseVersion.exe"
$ffNames = @('avcodec-63.dll','avformat-63.dll','avutil-61.dll','avfilter-12.dll','swscale-10.dll','swresample-7.dll')
$crtNames = @('msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','msvcp140_atomic_wait.dll','msvcp140_codecvt_ids.dll','vcruntime140.dll','vcruntime140_1.dll','vcruntime140_threads.dll','concrt140.dll','vccorlib140.dll')
$qtModules = @('qtbase','qtdeclarative','qtmultimedia','qtsvg')
$docs = @('INSTRUKCJA.md','SCENARIUSZ.md')
# Fixed hashes are from prepare and the contents of its hash-verified archives.
# Null entries use the SHA256 receipts written by prepare-whisper.ps1.
$assets = @{
    whisper = [ordered]@{
        'whisper-cli.exe' = $null
        'whisper-cli-avx2.exe' = $null
        'ggml-small-q5_1.bin' = 'ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb'
        'LICENSE-whisper.cpp.txt' = 'e562a2ddfaf8280537795ac5ecd34e3012b6582a147ef69ba6a6a5c08c84757d'
        'LICENSE-openai-whisper.txt' = 'b5d65a59060e68c4ff940e1eddfa6f94b2d68fdf58ed7f4dd57721c997e35e9d'
        'LICENSE-miniaudio.h.txt' = '96095efb98c1c8c8b0fd0e58ff6b3fb302137d1ba9cc09c7bea5d59e352b5177'
        'LICENSE-stb_vorbis.c.txt' = '37aad1caf3e81f1e70fe372c769adf46bd78a472a889be66c74a5f28704b4f43'
    }
    segmentation = [ordered]@{
        'onnxruntime.dll' = '4cb41e89b8bf30578e1dd95e9c40292d61974a4bfcd666409302c4f0c5aa8ce0'
        'human_segmentation_pphumanseg_2023mar.onnx' = '552d8a984054e59b5d773d24b9b12022b22046ceb2bbc4c9aaeaceb36a9ddf24'
        'LICENSE-onnxruntime.txt' = 'c250d6278f0b47a6439fb7592b08b58a55eb9f535aa49a1db63211c3f982b674'
        'LICENSE-pphumanseg.txt' = 'd9cf3b547fa4232fb9285f2db52e909f10f00781aaf64a6d0bb90c55149f1363'
        'ThirdPartyNotices-onnxruntime.txt' = 'fac5bb85f568b38fd8f3a6aea32737985841f23a1a43e9ce952f79474f883aa9'
        'LICENSE-ThirdPartyNotices-onnxruntime.txt' = 'fac5bb85f568b38fd8f3a6aea32737985841f23a1a43e9ce952f79474f883aa9'
    }
}
function Get-PlainItem([string]$path,[bool]$directory = $false) {
    $item = Get-Item -LiteralPath $path -Force
    if ($item.PSProvider.Name -ne 'FileSystem' -or $item.PSIsContainer -ne $directory -or
        ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Niepoprawny typ pliku lub dowiazanie: $path"
    }
    return $item
}
function Assert-Version([string]$path,[switch]$AllowInnoVersionPadding) {
    $v = (Get-PlainItem $path).VersionInfo
    $fileVersion = [string]$v.FileVersion
    $productVersion = [string]$v.ProductVersion
    if ($AllowInnoVersionPadding) {
        $fileVersion = $fileVersion.TrimEnd([char]0x20)
        $productVersion = $productVersion.TrimEnd([char]0x20)
    }
    if (-not [string]::Equals($fileVersion,$releaseVersion,[StringComparison]::Ordinal) -or
        -not [string]::Equals($productVersion,$releaseVersion,[StringComparison]::Ordinal) -or
        (@($v.FileMajorPart,$v.FileMinorPart,$v.FileBuildPart,$v.FilePrivatePart) -join '.') -ne '1.0.0.0' -or
        (@($v.ProductMajorPart,$v.ProductMinorPart,$v.ProductBuildPart,$v.ProductPrivatePart) -join '.') -ne '1.0.0.0') {
        throw "Niezgodne metadane PE $path (wymagane $releaseVersion)."
    }
}
function Assert-Hash([string]$path,[string]$digest) {
    $file = Get-PlainItem $path
    if ((Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ine $digest) {
        throw "Niezgodny SHA256: $path"
    }
}
function Get-AssetHash([string]$component,[string]$name) {
    $digest = $assets[$component][$name]
    if (-not $digest) {
        $null = Get-PlainItem (Join-Path $root 'deps') $true
        $null = Get-PlainItem (Join-Path $root "deps\$component") $true
        $receipt = Get-PlainItem (Join-Path $root "deps\$component\$name.sha256")
        $digest = ([string](Get-Content -LiteralPath $receipt.FullName -Raw)).Trim()
        if ($digest -notmatch '\A[0-9a-fA-F]{64}\z') { throw "Niepoprawna suma prepare dla $name." }
    }
    return $digest
}
function Get-PackageFiles([string]$directory) {
    $pending = New-Object 'System.Collections.Generic.Stack[string]'
    $pending.Push($directory)
    while ($pending.Count -gt 0) {
        foreach ($child in (Get-ChildItem -LiteralPath ($pending.Pop()) -Force)) {
            if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Dowiazanie w pakiecie.' }
            if ($child.PSIsContainer) { $pending.Push($child.FullName) }
            else { $child }
        }
    }
}
function Assert-PrivatePaths([IO.FileInfo]$file) {
    $paths = @(foreach ($privatePath in @($root,$env:USERPROFILE)) {
        if (-not [string]::IsNullOrWhiteSpace($privatePath)) {
            $privatePath
            $privatePath.Replace('\','/')
        }
    })
    $longest = ($paths | Measure-Object -Property Length -Maximum).Maximum
    $overlap = 4 * $longest + 4
    $buffer = New-Object 'byte[]' (1MB + $overlap)
    $stream = [IO.File]::OpenRead($file.FullName)
    try {
        $kept = 0
        while (($read = $stream.Read($buffer,$kept,1MB)) -gt 0) {
            $size = $kept + $read
            $views = @([Text.Encoding]::UTF8.GetString($buffer,0,$size),
                       [Text.Encoding]::Unicode.GetString($buffer,0,$size),
                       [Text.Encoding]::Unicode.GetString($buffer,1,$size-1))
            foreach ($candidate in $paths) {
                foreach ($view in $views) {
                    if ($view.IndexOf($candidate,[StringComparison]::OrdinalIgnoreCase) -ge 0) {
                        throw "Prywatna sciezka w $($file.Name). Dla Whisper CLI popraw proces prepare i wygeneruj nowe sumy."
                    }
                }
            }
            $kept = [Math]::Min($size,$overlap)
            [Array]::Copy($buffer,$size-$kept,$buffer,0,$kept)
        }
    } finally { $stream.Dispose() }
}
function Assert-Payload([string]$directory,[IO.FileInfo[]]$files) {
    Assert-Version (Join-Path $directory 'MontazFilmow.exe')
    $required = @('qt.conf','Qt6Core.dll','Qt6Gui.dll','Qt6Qml.dll','Qt6Quick.dll','Qt6Multimedia.dll',
                  'platforms\qwindows.dll','multimedia\windowsmediaplugin.dll','qml\QtQuick\qmldir',
                  'licenses\FFmpeg-LICENSE','licenses\FFmpeg-README.txt')
    $required += $ffNames + $crtNames
    $required += @($qtModules | ForEach-Object { "licenses\Qt-SBOM\$_-6.8.3.spdx" })
    $required += @($docs | ForEach-Object { "docs\$_" })
    foreach ($relative in $required) {
        $item = Get-PlainItem (Join-Path $directory $relative)
        if ($item.Length -eq 0) { throw "Pusty plik pakietu: $relative" }
    }
    foreach ($component in $assets.Keys) {
        $folder = Get-PlainItem (Join-Path $directory $component) $true
        foreach ($item in (Get-ChildItem -LiteralPath $folder.FullName -Force)) {
            if ($item.PSIsContainer -or $item.Name -notin $assets[$component].Keys) {
                throw "Obcy element pakietu: $component/$($item.Name)"
            }
        }
        foreach ($name in $assets[$component].Keys) {
            Assert-Hash (Join-Path $folder.FullName $name) (Get-AssetHash $component $name)
        }
    }
    foreach ($file in $files) {
        $relative = $file.FullName.Substring($directory.Length+1)
        if ($file.Extension -in '.pdb','.lib','.exp','.ilk','.obj','.a','.h','.hpp','.c','.cpp','.ps1','.psd1','.cmake','.montaz','.recovery' -or
            $file.Name -match '(?i)(local\.paths|cmakecache|ffmpegmediaplugin)' -or
            $relative -match '(^|\\)(qmltooling|include|lib|tests?|fixtures)\\') {
            throw "Niedozwolony plik pakietu: $relative"
        }
        Assert-PrivatePaths $file
    }
}
function Validate-InstallerInput([string]$directory,[string]$manifestSha256) {
    if ([string]::IsNullOrWhiteSpace($directory) -or $manifestSha256 -notmatch '\A[0-9a-fA-F]{64}\z') {
        throw 'Tryb Installer wymaga jawnych PackageDirectory i ManifestSha256 (64 znaki hex).'
    }
    $packageRoot = Join-Path $root 'build\package'
    $null = Get-PlainItem (Join-Path $root 'build') $true
    $null = Get-PlainItem $packageRoot $true
    $expected = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($directory))
    $uuid = [guid]::Empty
    if (-not [string]::Equals([IO.Path]::GetDirectoryName($expected),$packageRoot,[StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($expected) -notmatch '\ARelease (.{36})\z' -or
        -not [guid]::TryParseExact($Matches[1],'D',[ref]$uuid)) { throw 'Pakiet musi byc katalogiem Release UUID w build/package.' }
    $null = Get-PlainItem $expected $true
    $manifestPath = Join-Path $expected 'SHA256SUMS.txt'
    Assert-Hash $manifestPath $manifestSha256
    $expectedFiles = @{}
    foreach ($line in [IO.File]::ReadAllLines($manifestPath,[Text.Encoding]::UTF8)) {
        if ($line -notmatch '^([a-fA-F0-9]{64})  (.+)$') { throw 'Niepoprawny wiersz manifestu.' }
        $digest = $Matches[1]; $relative = $Matches[2]
        if ($relative -match '(^/|\\|:|(^|/)\.\.?(/|$))') { throw 'Niebezpieczna sciezka w manifeście.' }
        $key = $relative.Replace('/','\').ToLowerInvariant()
        if ($expectedFiles.ContainsKey($key)) { throw 'Powtorzona sciezka manifestu.' }
        $expectedFiles[$key] = $digest
    }
    $files = @(Get-PackageFiles $expected)
    $count = 0
    foreach ($file in $files) {
        $relative = $file.FullName.Substring($expected.Length+1)
        if ($relative -ieq 'SHA256SUMS.txt') { continue }
        if (-not $expectedFiles.ContainsKey($relative)) { throw "Obcy plik w pakiecie: $relative" }
        Assert-Hash $file.FullName $expectedFiles[$relative]
        $expectedFiles.Remove($relative)
        $count++
    }
    if ($expectedFiles.Count -ne 0) { throw 'Brak plikow w pakiecie.' }
    $null = Get-PlainItem (Join-Path $expected 'WERSJE.json')
    Assert-Payload $expected $files
    Write-Host "Pakiet zweryfikowany: $count plikow i manifest SHA256."
    return $expected
}
if ($Mode -eq 'Installer') {
    $inputDirectory = Validate-InstallerInput $PackageDirectory $ManifestSha256
    if ([string]::IsNullOrWhiteSpace($IsccPath)) { $IsccPath = Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe' }
    $iscc = (Get-PlainItem $IsccPath).FullName
    $signature = Get-AuthenticodeSignature -LiteralPath $iscc
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'CN=Pyrsys B\.V\.') {throw 'ISCC nie ma poprawnego podpisu Pyrsys B.V.'}
    $iss = Join-Path $root 'packaging\MontazFilmow.iss'
    $null = Get-PlainItem $iss
    $parent = Join-Path $root 'build\installer'
    if (-not (Test-Path -LiteralPath $parent)) { [IO.Directory]::CreateDirectory($parent) | Out-Null }
    $item = Get-Item -LiteralPath $parent -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw 'Niebezpieczny katalog build/installer.'}
    $output = Join-Path $parent ([guid]::NewGuid().ToString())
    if (Test-Path -LiteralPath $output) {throw 'Katalog wyniku juz istnieje.'}
    [IO.Directory]::CreateDirectory($output) | Out-Null
    Write-Host "Katalog instalatora: $output"
    & $iscc "/DPackageDir=$inputDirectory" "/O$output" $iss
    if ($LASTEXITCODE -ne 0) {throw "ISCC zakonczyl sie kodem $LASTEXITCODE."}
    $installers = @(Get-ChildItem -LiteralPath $output -Filter '*.exe' -File)
    if ($installers.Count -ne 1 -or $installers[0].Name -cne $installerName) {
        throw "Oczekiwano jednego instalatora o nazwie $installerName."
    }
    Assert-Version $installers[0].FullName -AllowInnoVersionPadding
    $metadata = [ordered]@{
        package=$inputDirectory
        manifestSha256=$ManifestSha256.ToUpperInvariant()
        iscc=$iscc; isccSha256=(Get-FileHash -LiteralPath $iscc -Algorithm SHA256).Hash
        isccSigner=$signature.SignerCertificate.Subject
        issSha256=(Get-FileHash -LiteralPath $iss -Algorithm SHA256).Hash
        installer=$installers[0].FullName; installerSha256=(Get-FileHash -LiteralPath $installers[0].FullName -Algorithm SHA256).Hash
        createdUtc=[DateTime]::UtcNow.ToString('o')
    }
    $metadata | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $output 'BUILD.json') -Encoding UTF8
    Write-Host "Instalator przygotowany: $($installers[0].FullName)"
    return
}
$config = Import-PowerShellDataFile -LiteralPath (Join-Path $root 'local.paths.psd1')
function Dependency([string]$key) {
    $path = $config[$key]
    if ($path -isnot [string] -or [string]::IsNullOrWhiteSpace($path)) { throw "Brak konfiguracji $key" }
    if (-not [IO.Path]::IsPathRooted($path)) { $path = Join-Path $root $path }
    return (Get-Item -LiteralPath $path).FullName
}
$qt = Dependency 'QtRoot'; $ff = Dependency 'FFmpegRoot'
$exe = Join-Path $root 'build\release\MontazFilmow.exe'
$null = Get-PlainItem (Join-Path $root 'build') $true
$null = Get-PlainItem (Join-Path $root 'build\release') $true
Assert-Version $exe
$deploy = Join-Path $qt 'bin\windeployqt.exe'
foreach ($f in @($exe,$deploy,(Join-Path $qt 'plugins\multimedia\windowsmediaplugin.dll'))) { if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { throw "Brak wymaganego pliku: $f" } }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Brak Visual Studio z MSVC x64.' }
$redistBase = Join-Path $vs 'VC\Redist\MSVC'
$runtime = Get-ChildItem -LiteralPath $redistBase -Directory | Sort-Object Name -Descending | ForEach-Object { Get-ChildItem -LiteralPath (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue } | Select-Object -First 1
if (-not $runtime) { throw 'Brak redystrybucyjnych bibliotek MSVC x64.' }
# Only newly created, unique directory is modified, including on failure.
$parent = Join-Path $root 'build\package'
$null = Get-PlainItem (Join-Path $root 'build') $true
[IO.Directory]::CreateDirectory($parent) | Out-Null
$null = Get-PlainItem $parent $true
$out = Join-Path $parent ('Release ' + [guid]::NewGuid().ToString())
if (Test-Path -LiteralPath $out) { throw 'Katalog wyniku juz istnieje.' }
[IO.Directory]::CreateDirectory($out) | Out-Null
Write-Host "Pakiet: $out"
Copy-Item -LiteralPath $exe -Destination (Join-Path $out 'MontazFilmow.exe')
$oldPath = $env:PATH
try {
    $env:PATH = "$(Join-Path $qt 'bin');$(Join-Path $ff 'bin');$env:SystemRoot\System32;$env:SystemRoot"
    & $deploy --release --no-ffmpeg --no-compiler-runtime --no-opengl-sw --no-patchqt --skip-plugin-types qmltooling --exclude-plugins ffmpegmediaplugin --include-plugins windowsmediaplugin --qmldir (Join-Path $root 'qml') (Join-Path $out 'MontazFilmow.exe')
    if ($LASTEXITCODE -ne 0) { throw "windeployqt: kod $LASTEXITCODE" }
} finally { $env:PATH = $oldPath }
[IO.File]::WriteAllText((Join-Path $out 'qt.conf'), "[Paths]`r`nPrefix=.`r`nPlugins=.`r`nQmlImports=qml`r`nLibraries=.`r`n", (New-Object Text.UTF8Encoding($false)))
if (-not (Test-Path (Join-Path $out 'multimedia\windowsmediaplugin.dll'))) { throw 'Nie wdrożono backendu Windows multimedia.' }
foreach ($name in $ffNames) {
    $source = Join-Path (Join-Path $ff 'bin') $name
    $target = Join-Path $out $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Brak FFmpeg: $name" }
    if (Test-Path -LiteralPath $target) { throw "Konflikt DLL: $name" }
    Copy-Item -LiteralPath $source -Destination $target
}
foreach ($name in $crtNames) {
    $source = Join-Path $runtime.FullName $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Brak MSVC x64: $name" }
    $target = Join-Path $out $name
    if (Test-Path -LiteralPath $target) { throw "Konflikt DLL: $name" }
    Copy-Item -LiteralPath $source -Destination $target
}
$licenses = Join-Path $out 'licenses'
[IO.Directory]::CreateDirectory($licenses) | Out-Null
foreach ($name in @('LICENSE','README.txt')) {
    $source = Join-Path $ff $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Brak dokumentu FFmpeg: $name" }
    Copy-Item -LiteralPath $source -Destination (Join-Path $licenses ("FFmpeg-" + $name))
}
$sbom = Join-Path $licenses 'Qt-SBOM'
[IO.Directory]::CreateDirectory($sbom) | Out-Null
foreach ($module in $qtModules) {
    $source = Join-Path $qt ("sbom\$module-6.8.3.spdx")
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Brak metadanych Qt: $source" }
    Copy-Item -LiteralPath $source -Destination $sbom
}
$null = Get-PlainItem (Join-Path $root 'deps') $true
foreach ($component in $assets.Keys) {
    $sourceDirectory = Get-PlainItem (Join-Path $root "deps\$component") $true
    $destination = Join-Path $out $component
    [IO.Directory]::CreateDirectory($destination) | Out-Null
    foreach ($name in $assets[$component].Keys) {
        $source = Join-Path $sourceDirectory.FullName $name
        $digest = Get-AssetHash $component $name
        Assert-Hash $source $digest
        if ($name -like 'whisper-cli*.exe') { Assert-PrivatePaths (Get-PlainItem $source) }
        $target = Join-Path $destination $name
        Copy-Item -LiteralPath $source -Destination $target
        Assert-Hash $target $digest
    }
}
$sourceDocs = Get-PlainItem (Join-Path $root 'docs') $true
$destinationDocs = Join-Path $out 'docs'
[IO.Directory]::CreateDirectory($destinationDocs) | Out-Null
foreach ($name in $docs) {
    $source = Get-PlainItem (Join-Path $sourceDocs.FullName $name)
    Copy-Item -LiteralPath $source.FullName -Destination (Join-Path $destinationDocs $name)
}
$files = @(Get-PackageFiles $out)
Assert-Payload $out $files
$binary = $files | Where-Object { $_.Extension -in '.dll','.exe' }
$versions = foreach ($file in $binary) {
    $v = $file.VersionInfo
    [pscustomobject]@{ Plik=$file.FullName.Substring($out.Length+1); Wersja=$v.FileVersion; Produkt=$v.ProductVersion }
}
$versions | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'WERSJE.json') -Encoding UTF8
$hashes = foreach ($file in (Get-PackageFiles $out | Sort-Object FullName)) {
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $($file.FullName.Substring($out.Length+1).Replace('\','/'))"
}
[IO.File]::WriteAllLines((Join-Path $out 'SHA256SUMS.txt'),[string[]]$hashes,(New-Object Text.UTF8Encoding($false)))
$manifestSha256 = (Get-FileHash -LiteralPath (Join-Path $out 'SHA256SUMS.txt') -Algorithm SHA256).Hash
Write-Host "Pakiet $releaseVersion przygotowany. ManifestSha256: $manifestSha256"
