param([string]$Destination = (Join-Path $PSScriptRoot '../deps/whisper'), [string]$SourceArchive)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$work = Join-Path $root ('build/whisper-prepare/' + [guid]::NewGuid())
New-Item -ItemType Directory -Force $work, $Destination | Out-Null
$archive = Join-Path $work 'source.tar.gz'
$model = Join-Path $work 'model.bin'
$license = Join-Path $work 'openai-license.txt'
function Download-Checked($url, $path, $sha256) {
    & curl.exe -fsSL --retry 3 -o $path $url
    if ($LASTEXITCODE -ne 0) { throw "Download failed: $url" }
    if ((Get-FileHash -Algorithm SHA256 $path).Hash -ne $sha256) { throw "SHA256 mismatch: $path" }
}
if ($SourceArchive) {
    if ((Get-FileHash -LiteralPath $SourceArchive -Algorithm SHA256).Hash -ne '7b17da903114ed45d82f48c030e3be6a5a8a279f884b2f733706dbb4e832fb6b') { throw 'Source archive SHA256 mismatch' }
    Copy-Item -LiteralPath $SourceArchive -Destination $archive
} else {
    Download-Checked 'https://codeload.github.com/ggml-org/whisper.cpp/tar.gz/a8d002cfd879315632a579e73f0148d06959de36' $archive '7b17da903114ed45d82f48c030e3be6a5a8a279f884b2f733706dbb4e832fb6b'
}
$existingModel = Join-Path $Destination 'ggml-small-q5_1.bin'
if ((Test-Path -LiteralPath $existingModel) -and (Get-FileHash -Algorithm SHA256 $existingModel).Hash -eq 'ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb') {
    $model = $existingModel
} else {
    Download-Checked 'https://huggingface.co/ggerganov/whisper.cpp/resolve/0b364b566045a405be7225ee1e415a073e04da77/ggml-small-q5_1.bin' $model 'ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb'
}
if ((Get-FileHash -Algorithm SHA1 $model).Hash -ne '6fe57ddcfdd1c6b07cdcc73aaf620810ce5fc771') { throw 'Model SHA1 mismatch' }
$existingLicense = Join-Path $Destination 'LICENSE-openai-whisper.txt'
if ((Test-Path -LiteralPath $existingLicense) -and (Get-FileHash -LiteralPath $existingLicense -Algorithm SHA256).Hash -eq 'b5d65a59060e68c4ff940e1eddfa6f94b2d68fdf58ed7f4dd57721c997e35e9d') { Copy-Item -LiteralPath $existingLicense -Destination $license }
else { Download-Checked 'https://raw.githubusercontent.com/openai/whisper/86098128c0b4f24f0e2aa2994de830614b474227/LICENSE' $license 'b5d65a59060e68c4ff940e1eddfa6f94b2d68fdf58ed7f4dd57721c997e35e9d' }
& tar.exe -xf $archive -C $work
if ($LASTEXITCODE -ne 0) { throw 'Extraction failed' }
$source = Join-Path $work 'whisper.cpp-a8d002cfd879315632a579e73f0148d06959de36'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC not found' }
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja'
$build = Join-Path $work 'build'
$batch = Join-Path $work 'build.cmd'
$lines = @(
    ('@call "{0}\VC\Auxiliary\Build\vcvars64.bat" >nul' -f $vs)
    ('@set "PATH={0};%PATH%"' -f $ninja)
    ('@set "CL=/experimental:deterministic /pathmap:"{0}"=C:\whisper-source %CL%"' -f $root)
    ('@"{0}" -S "{1}" -B "{2}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_AVX=OFF -DGGML_AVX2=OFF -DGGML_FMA=OFF -DGGML_F16C=OFF -DGGML_AVX_VNNI=OFF -DGGML_AVX512=OFF -DGGML_AVX512_VBMI=OFF -DGGML_AVX512_VNNI=OFF -DGGML_AVX512_BF16=OFF -DGGML_OPENMP=OFF -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_EXAMPLES=ON -DWHISPER_BUILD_SERVER=OFF' -f $cmake,$source,$build)
    '@if errorlevel 1 exit /b %errorlevel%'
    ('@"{0}" --build "{1}" --target whisper-cli -j 4' -f $cmake,$build)
    '@exit /b %errorlevel%'
)
[IO.File]::WriteAllLines($batch, $lines, [Text.Encoding]::ASCII)
$ErrorActionPreference = 'Continue'
& cmd.exe /d /c $batch
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
$avxBuild = Join-Path $work 'build-avx2'
$avxBatch = Join-Path $work 'build-avx2.cmd'
$avxLines = $lines | ForEach-Object {
    $_.Replace($build, $avxBuild).Replace('-DGGML_AVX=OFF', '-DGGML_AVX=ON').Replace('-DGGML_AVX2=OFF', '-DGGML_AVX2=ON').Replace('-DGGML_FMA=OFF', '-DGGML_FMA=ON').Replace('-DGGML_F16C=OFF', '-DGGML_F16C=ON')
}
[IO.File]::WriteAllLines($avxBatch, [string[]]$avxLines, [Text.Encoding]::ASCII)
$ErrorActionPreference = 'Continue'
& cmd.exe /d /c $avxBatch
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE -ne 0) { throw 'AVX2 build failed' }
$files = @{
    'whisper-cli.exe' = (Join-Path $build 'bin/whisper-cli.exe')
    'whisper-cli-avx2.exe' = (Join-Path $avxBuild 'bin/whisper-cli.exe')
    'ggml-small-q5_1.bin' = $model
    'LICENSE-whisper.cpp.txt' = (Join-Path $source 'LICENSE')
    'LICENSE-openai-whisper.txt' = $license
}
foreach ($component in @('miniaudio.h', 'stb_vorbis.c')) {
    $content = [IO.File]::ReadAllText((Join-Path $source "examples/$component"))
    $index = $content.LastIndexOf('This software is available')
    if ($index -lt 0) { throw "License missing: $component" }
    $licensePath = Join-Path $work "LICENSE-$component.txt"
    [IO.File]::WriteAllText($licensePath, $content.Substring($index), [Text.Encoding]::UTF8)
    $files["LICENSE-$component.txt"] = $licensePath
}
foreach ($name in $files.Keys) {
    $target = Join-Path $Destination $name
    if (Test-Path -LiteralPath $target) {
        if ($name -in @('whisper-cli.exe', 'whisper-cli-avx2.exe')) {
            $receipt = Join-Path $Destination ($name + '.sha256')
            if (-not (Test-Path -LiteralPath $receipt) -or (Get-Content -LiteralPath $receipt -Raw).Trim() -ne (Get-FileHash $target).Hash) { throw "Existing executable lacks matching receipt: $target" }
        } elseif ((Get-FileHash $target).Hash -ne (Get-FileHash $files[$name]).Hash) { throw "Existing file differs: $target" }
    } else {
        Copy-Item -LiteralPath $files[$name] -Destination $target
        if ($name -in @('whisper-cli.exe', 'whisper-cli-avx2.exe')) { [IO.File]::WriteAllText((Join-Path $Destination ($name + '.sha256')), (Get-FileHash $target).Hash + "`n", [Text.Encoding]::ASCII) }
    }
    Get-FileHash -LiteralPath $target -Algorithm SHA256
}
Write-Output "Work directory: $work"
