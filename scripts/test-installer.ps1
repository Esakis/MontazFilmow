#requires -Version 5.1
param([Parameter(Mandatory=$true)][string]$Installer,[Parameter(Mandatory=$true)][string]$OwnedCacheManifest,[ValidateSet('1','1.25')][string]$ScaleFactor='1')
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$expectedId='{936E8D75-39EC-4482-BC90-8F932820B38F}_is1'
$registryRoots=@('HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall','HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall','HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall')
foreach($base in $registryRoots) {if(Test-Path -LiteralPath (Join-Path $base $expectedId)) {throw 'Kolizja AppId; niczego nie instalowano.'}}
$installerItem=Get-Item -LiteralPath $Installer -Force
$installerBase=[IO.Path]::GetFullPath((Join-Path $root 'build\installer'))+[IO.Path]::DirectorySeparatorChar
if($installerItem.PSIsContainer -or ($installerItem.Attributes -band [IO.FileAttributes]::ReparsePoint) -or -not $installerItem.FullName.StartsWith($installerBase,[StringComparison]::OrdinalIgnoreCase)) {throw 'Instalator nie nalezy do build/installer.'}
$build=Get-Content -LiteralPath (Join-Path $installerItem.DirectoryName 'BUILD.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if($build.installer -ne $installerItem.FullName -or (Get-FileHash -LiteralPath $installerItem.FullName -Algorithm SHA256).Hash -ne $build.installerSha256) {throw 'Niezgodny hash instalatora.'}
$base=Join-Path $root 'build\test-output\installer-test'
[IO.Directory]::CreateDirectory($base) | Out-Null
if((Get-Item -LiteralPath $base -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {throw 'Dowiazanie katalogu testow.'}
$id=[guid]::NewGuid().ToString()
$test=Join-Path $base $id
if(Test-Path -LiteralPath $test) {throw 'Katalog proby juz istnieje.'}
[IO.Directory]::CreateDirectory($test) | Out-Null
$dest=Join-Path $test 'Installed App'
$group='Montaz Filmow test '+$id
$groupDir=Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::Programs)) $group
if((Test-Path -LiteralPath $dest) -or (Test-Path -LiteralPath $groupDir)) {throw 'Kolizja katalogu lub grupy.'}
$reg=Join-Path $registryRoots[0] $expectedId
$packageTest=Join-Path $root 'scripts\test-package.ps1'
$cacheManifest=(Get-Item -LiteralPath $OwnedCacheManifest).FullName
Write-Host "Dowody: $test"
function Run-Installer([string]$phase) {
 $log=Join-Path $test "$phase-inno.log"
 $args=@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',('/DIR="'+$dest+'"'),('/GROUP="'+$group+'"'),('/LOG="'+$log+'"'))
 $p=Start-Process -FilePath $installerItem.FullName -ArgumentList $args -Wait -PassThru -WindowStyle Hidden
 [IO.File]::WriteAllText((Join-Path $test "$phase-exit.txt"),[string]$p.ExitCode)
 if($p.ExitCode -ne 0){throw "Instalacja $phase kod $($p.ExitCode)"}
 if(-not (Test-Path -LiteralPath $reg)) {throw 'Brak wpisu deinstalacji HKCU.'}
 $entry=Get-ItemProperty -LiteralPath $reg
 if(-not [string]::Equals(([string]$entry.InstallLocation).TrimEnd('\'),$dest,[StringComparison]::OrdinalIgnoreCase)) {throw 'Niepoprawna sciezka wpisu deinstalacji.'}
 $uninstaller=Join-Path $dest 'unins000.exe'
 if(-not (Test-Path -LiteralPath $uninstaller -PathType Leaf) -or -not ([string]$entry.UninstallString).Contains($uninstaller)) {throw 'Wpis nie wskazuje wlasnego deinstalatora.'}
 if(-not (Test-Path -LiteralPath (Join-Path $dest 'MontazFilmow.exe') -PathType Leaf) -or -not (Test-Path -LiteralPath $groupDir -PathType Container)) {throw 'Brak programu lub grupy Start.'}
 $links=@(Get-ChildItem -LiteralPath $groupDir -Filter '*.lnk' -File -Force)
 if($links.Count -ne 1) {throw 'Niepoprawna liczba skrotow w grupie testowej.'}
 $shell=New-Object -ComObject WScript.Shell
 $shortcut=$shell.CreateShortcut($links[0].FullName)
 $linkTarget=[IO.Path]::GetFullPath([string]$shortcut.TargetPath)
 if(-not [string]::Equals($linkTarget,(Join-Path $dest 'MontazFilmow.exe'),[StringComparison]::OrdinalIgnoreCase)) {throw 'Skrot wskazuje inny program.'}
 [IO.File]::WriteAllText((Join-Path $test "$phase-shortcut.txt"),"shortcut=$($links[0].FullName)`ntarget=$linkTarget`n")
}
function Refresh-CacheManifest([string]$label) {
 $previous=Get-Content -LiteralPath $cacheManifest -Raw -Encoding UTF8 | ConvertFrom-Json
 foreach($f in $previous.files) { $path=Join-Path $previous.directory $f.path; if(-not (Test-Path -LiteralPath $path) -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $f.sha256) {throw 'Zmienil sie wczesniejszy plik cache.'} }
 $items=@(Get-ChildItem -LiteralPath $previous.directory -Recurse -Force)
 if(@($items|Where-Object {$_.PSIsContainer -or ($_.Attributes -band [IO.FileAttributes]::ReparsePoint)}).Count -ne 0) {throw 'Nieoczekiwany katalog lub dowiazanie cache.'}
 $files=@($items|ForEach-Object {[pscustomobject]@{path=$_.FullName.Substring($previous.directory.Length+1);sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}})
 $script:cacheManifest=Join-Path $test "$label-cache.json"
 [pscustomobject]@{directory=$previous.directory;createdByTest=$id;files=$files} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $script:cacheManifest -Encoding UTF8
}
function Run-App([string]$phase,[string]$existing,[bool]$edit,[bool]$srt) {
 $output=Join-Path $test "$phase-stdout.txt"; $errors=Join-Path $test "$phase-stderr.txt"
 $args=@('-NoProfile','-ExecutionPolicy','Bypass','-File',('"'+$packageTest+'"'),'-PackageDirectory',('"'+$dest+'"'),'-OwnedCacheManifest',('"'+$cacheManifest+'"'),'-ScaleFactor',$ScaleFactor)
 if($existing) {$args+=@('-ExistingProject',('"'+$existing+'"'))}; if($edit){$args+='-EditSave'}; if($srt){$args+='-SeparateSrt'}
 $p=Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe') -ArgumentList $args -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $output -RedirectStandardError $errors
 [IO.File]::WriteAllText((Join-Path $test "$phase-exit.txt"),[string]$p.ExitCode)
 if($p.ExitCode -ne 0) {throw "Odbior aplikacji $phase kod $($p.ExitCode)."}
 $text=Get-Content -LiteralPath $output -Raw -Encoding Default
 $match=[regex]::Match($text,'(?m)^Projekt testowy: (.+)\r?$')
 if(-not $match.Success){throw 'Brak sciezki wlasnego projektu w logu.'}
 Refresh-CacheManifest $phase
 return $match.Groups[1].Value.Trim()
}
function Run-Uninstall([string]$phase) {
 if(-not (Test-Path -LiteralPath $reg)) {throw 'Brak wpisu wlasnej instalacji.'}
 $entry=Get-ItemProperty -LiteralPath $reg
 $uninstaller=Join-Path $dest 'unins000.exe'
 if(-not [string]::Equals(([string]$entry.InstallLocation).TrimEnd('\'),$dest,[StringComparison]::OrdinalIgnoreCase) -or -not ([string]$entry.UninstallString).Contains($uninstaller)) {throw 'Odmowa uruchomienia obcego deinstalatora.'}
 $args=@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',('/LOG="'+(Join-Path $test "$phase-inno.log")+'"'))
 $p=Start-Process -FilePath $uninstaller -ArgumentList $args -Wait -PassThru -WindowStyle Hidden
 [IO.File]::WriteAllText((Join-Path $test "$phase-exit.txt"),[string]$p.ExitCode)
 if($p.ExitCode -ne 0 -or (Test-Path -LiteralPath $reg) -or (Test-Path -LiteralPath (Join-Path $dest 'MontazFilmow.exe')) -or (Test-Path -LiteralPath $groupDir)) {throw "Niepelne odinstalowanie $phase."}
}
try {
 Run-Installer 'install1'
 $project=Run-App 'app-burn-edit' '' $true $false
 $projectHash=(Get-FileHash -LiteralPath $project -Algorithm SHA256).Hash
 $media=@{}; foreach($name in @('A.mp4','B.mp4','music.wav')) {$file=Join-Path (Split-Path -Parent $project) $name; $media[$file]=(Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash}
 $repeat=Run-App 'app-burn' $project $false $false
 if($repeat -ne $project) {throw 'Eksport Wtop nie otworzyl tego samego projektu.'}
 $repeat=Run-App 'app-srt' $project $false $true
 if($repeat -ne $project) {throw 'Eksport SRT nie otworzyl tego samego projektu.'}
 Run-Uninstall 'uninstall1'
 foreach($file in $media.Keys) {if((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $media[$file]) {throw 'Media zmienily sie przy deinstalacji.'}}
 if((Get-FileHash -LiteralPath $project -Algorithm SHA256).Hash -ne $projectHash) {throw 'Projekt zmienil sie przy deinstalacji.'}
 Run-Installer 'install2'
 $repeat=Run-App 'app-reopen' $project $false $false
 if($repeat -ne $project -or (Get-FileHash -LiteralPath $project -Algorithm SHA256).Hash -ne $projectHash) {throw 'Nie zachowano projektu po reinstalacji.'}
 Run-Uninstall 'uninstall2'
 foreach($file in $media.Keys) {if((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $media[$file]) {throw 'Media zmienily sie po drugiej deinstalacji.'}}
 if((Get-FileHash -LiteralPath $project -Algorithm SHA256).Hash -ne $projectHash) {throw 'Projekt zmienil sie po drugiej deinstalacji.'}
 [IO.File]::WriteAllText((Join-Path $test 'PASS.txt'),"AppId=$expectedId`nProject=$project`nProjectSHA256=$projectHash`n")
 Write-Host "PASS instalacja, edycja, Wtop, SRT, deinstalacja, reinstalacja, ponowne otwarcie i koncowa deinstalacja: $test"
} finally {
 if(Test-Path -LiteralPath $reg) {
     try { Run-Uninstall 'uninstall-after-error' }
     catch { Write-Warning "Nie usunieto instalacji: $($_.Exception.Message)" }
 }
}
