param([string]$Destination = (Join-Path $PSScriptRoot '../deps/segmentation'))
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$work = Join-Path $root ('build/segmentation-prepare/' + [guid]::NewGuid())
New-Item -ItemType Directory -Force $work, $Destination | Out-Null
function Download-Checked([string]$url, [string]$path, [string]$expected) {
    & curl.exe -fsSL --retry 3 -o $path $url
    if ($LASTEXITCODE -ne 0) { throw "Download failed: $url" }
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $expected) { throw "SHA256 mismatch: $path" }
}
$archive = Join-Path $work 'onnxruntime.zip'
$model = Join-Path $work 'model.onnx'
$modelLicense = Join-Path $work 'model-license.txt'
Download-Checked 'https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-win-x64-1.20.1.zip' $archive '78d447051e48bd2e1e778bba378bec4ece11191c9e538cf7b2c4a4565e8f5581'
Download-Checked 'https://huggingface.co/opencv/human_segmentation_pphumanseg/resolve/e876e63603f6c65c1a22576bfd5fc7c07ecf9eb9/human_segmentation_pphumanseg_2023mar.onnx' $model '552d8a984054e59b5d773d24b9b12022b22046ceb2bbc4c9aaeaceb36a9ddf24'
Download-Checked 'https://huggingface.co/opencv/human_segmentation_pphumanseg/resolve/e876e63603f6c65c1a22576bfd5fc7c07ecf9eb9/LICENSE' $modelLicense 'd9cf3b547fa4232fb9285f2db52e909f10f00781aaf64a6d0bb90c55149f1363'
Expand-Archive -LiteralPath $archive -DestinationPath $work
$runtime = Join-Path $work 'onnxruntime-win-x64-1.20.1'
$dll = Join-Path $runtime 'lib/onnxruntime.dll'
if ((Get-FileHash $dll -Algorithm SHA256).Hash -ne '4cb41e89b8bf30578e1dd95e9c40292d61974a4bfcd666409302c4f0c5aa8ce0') { throw 'DLL SHA256 mismatch' }
$signature = Get-AuthenticodeSignature -LiteralPath $dll
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notlike '*O=Microsoft Corporation*') { throw 'Microsoft signature verification failed' }
$files = @{
    'onnxruntime.dll' = $dll
    'onnxruntime.lib' = (Join-Path $runtime 'lib/onnxruntime.lib')
    'human_segmentation_pphumanseg_2023mar.onnx' = $model
    'LICENSE-onnxruntime.txt' = (Join-Path $runtime 'LICENSE')
    'LICENSE-pphumanseg.txt' = $modelLicense
    'ThirdPartyNotices-onnxruntime.txt' = (Join-Path $runtime 'ThirdPartyNotices.txt')
    'LICENSE-ThirdPartyNotices-onnxruntime.txt' = (Join-Path $runtime 'ThirdPartyNotices.txt')
}
Get-ChildItem (Join-Path $runtime 'include') -File | ForEach-Object { $files[('include/' + $_.Name)] = $_.FullName }
foreach ($name in $files.Keys) {
    $target = Join-Path $Destination $name
    New-Item -ItemType Directory -Force (Split-Path -Parent $target) | Out-Null
    if (Test-Path -LiteralPath $target) {
        if ((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $files[$name]).Hash) { throw "Existing file differs: $target" }
    } else { Copy-Item -LiteralPath $files[$name] -Destination $target }
    Get-FileHash -LiteralPath $target -Algorithm SHA256
}
Write-Output "Verified Microsoft signature: $($signature.SignerCertificate.Subject)"
Write-Output "Work directory: $work"
$fixture = Join-Path $root 'build/fixtures/r18-astronaut.png'
$fixtureHash = '88431cd9653ccd539741b555fb0a46b61558b301d4110412b5bc28b5e3ea6cb5'
if (Test-Path -LiteralPath $fixture) {
    if ((Get-FileHash -LiteralPath $fixture -Algorithm SHA256).Hash -ne $fixtureHash) { throw "Existing fixture differs: $fixture" }
} else {
    New-Item -ItemType Directory -Force (Split-Path -Parent $fixture) | Out-Null
    $stagedImage = Join-Path $work 'astronaut.png'
    Download-Checked 'https://raw.githubusercontent.com/scikit-image/scikit-image/v0.24.0/skimage/data/astronaut.png' $stagedImage $fixtureHash
    Copy-Item -LiteralPath $stagedImage -Destination $fixture
}
Get-FileHash -LiteralPath $fixture -Algorithm SHA256
