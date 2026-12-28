#requires -Version 5.1
param([Parameter(Mandatory=$true)][string]$PackageDirectory,[string]$OwnedCacheManifest,[string]$ExistingProject,[switch]$EditSave,[switch]$SeparateSrt,[ValidateSet('1','1.25')][string]$ScaleFactor='1')
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$package=(Get-Item -LiteralPath $PackageDirectory).FullName
$exe=Join-Path $package 'MontazFilmow.exe'
if(-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw 'Brak MontazFilmow.exe w pakiecie.' }
if($package -notmatch ' ') { throw 'Katalog pakietu musi zawierac spacje.' }
$local=[Environment]::GetFolderPath([Environment+SpecialFolder]::LocalApplicationData)
$appData=Join-Path $local ([string]::Concat('Monta', [char]0x017c, ' Film', [char]0x00f3, 'w'))
# Recovery and cache are the only default application paths touched in this workflow.
# Refuse existing content; never clean up or alter pre-existing data.
$recovery=Join-Path $appData 'odzyskiwanie'
$cache=Join-Path $appData 'cache\timeline-v1'
if((Test-Path -LiteralPath $recovery) -and @(Get-ChildItem -LiteralPath $recovery -Force -ErrorAction Stop).Count -gt 0) {throw 'Dane odzyskiwania nie sa puste; test bezpiecznie przerwany.'}
if((Test-Path -LiteralPath $cache) -and @(Get-ChildItem -LiteralPath $cache -Force -ErrorAction Stop).Count -gt 0) {
    if(-not $OwnedCacheManifest) {throw 'Cache nie jest pusty i nie podano dowodu wlasnosci; test bezpiecznie przerwany.'}
    $manifest=Get-Content -LiteralPath $OwnedCacheManifest -Encoding UTF8 -Raw | ConvertFrom-Json
    if($manifest.directory -ne $cache) {throw 'Manifest dotyczy innego katalogu cache.'}
    $actual=@(Get-ChildItem -LiteralPath $cache -Recurse -File -Force)
    if($actual.Count -ne @($manifest.files).Count) {throw 'Zmienila sie liczba plikow cache.'}
    foreach($file in $actual) {
        if($file.Attributes -band [IO.FileAttributes]::ReparsePoint) {throw 'Dowiazanie w cache.'}
        $relative=$file.FullName.Substring($cache.Length+1)
        $matches=@($manifest.files | Where-Object { $_.path -ceq $relative })
        if($matches.Count -ne 1 -or (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ne $matches[0].sha256) {throw 'Nieznany lub zmieniony plik cache.'}
    }
}
if(Get-Process -Name 'MontazFilmow' -ErrorAction SilentlyContinue) { throw 'Dziala inny proces aplikacji; test bezpiecznie przerwany.' }
$run=Join-Path $root ('build\test-output\package-acceptance\'+[guid]::NewGuid().ToString())
[IO.Directory]::CreateDirectory($run) | Out-Null
Write-Host "Dowody: $run"
$log=Join-Path $run 'acceptance.txt'
function Log([string]$text) { Add-Content -LiteralPath $log -Value $text -Encoding UTF8; Write-Host $text }
$config=Import-PowerShellDataFile (Join-Path $root 'local.paths.psd1')
$ffroot=$config.FFmpegRoot; if(-not [IO.Path]::IsPathRooted($ffroot)) {$ffroot=Join-Path $root $ffroot}
$ff=Join-Path $ffroot 'bin\ffmpeg.exe'; $probe=Join-Path $ffroot 'bin\ffprobe.exe'
foreach($file in @($ff,$probe)) { if(-not (Test-Path -LiteralPath $file -PathType Leaf)) {throw 'Brak narzedzi weryfikacyjnych.'} }
$fixture=Join-Path $root 'build\fixtures'
foreach($name in @('A.mp4','B.mp4','music.wav')) { Copy-Item -LiteralPath (Join-Path $fixture $name) -Destination (Join-Path $run $name) }
$template=Get-ChildItem (Join-Path $root 'build\test-output\story') -Recurse -Filter story.montaz -File | Select-Object -First 1
if(-not $template) { throw 'Brak syntetycznego projektu testu story.' }
$project=Get-Content -LiteralPath $template.FullName -Encoding UTF8 -Raw | ConvertFrom-Json
$project.id=[guid]::NewGuid().ToString()
foreach($source in $project.sources) {
    $name=[IO.Path]::GetFileName(([string]$source.path).Replace('/','\'))
    if($name -notin @('A.mp4','B.mp4','music.wav')) { throw 'Projekt zawiera nieoczekiwane zrodlo.' }
    $source.path=$name
}
$projectPath=Join-Path $run 'Syntetyczny projekt.montaz'
if($ExistingProject) {
    $item=Get-Item -LiteralPath $ExistingProject -Force
    $allowed=[IO.Path]::GetFullPath((Join-Path $root 'build\test-output\package-acceptance'))+[IO.Path]::DirectorySeparatorChar
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or -not $item.FullName.StartsWith($allowed,[StringComparison]::OrdinalIgnoreCase) -or $item.Name -notin @('Syntetyczny projekt.montaz','Zmontowany projekt.montaz')) {throw 'Projekt nie nalezy do izolowanej proby.'}
    $projectPath=$item.FullName
    $project=Get-Content -LiteralPath $projectPath -Encoding UTF8 -Raw | ConvertFrom-Json
    foreach($source in $project.sources) {if($source.path -notin @('A.mp4','B.mp4','music.wav')) {throw 'Projekt wskazuje obce zrodlo.'}}
} else {
    [IO.File]::WriteAllText($projectPath,($project | ConvertTo-Json -Depth 100 -Compress),(New-Object Text.UTF8Encoding($false)))
}
$sourceHashes=@{}; foreach($name in @('A.mp4','B.mp4','music.wav')) {
    $file=Join-Path (Split-Path -Parent $projectPath) $name
    if((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath (Join-Path $fixture $name) -Algorithm SHA256).Hash) {throw 'Zrodlo nie odpowiada probce syntetycznej.'}
    $sourceHashes[$file]=(Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
}
$sourceHashes[$projectPath]=(Get-FileHash -LiteralPath $projectPath -Algorithm SHA256).Hash
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Drawing
Add-Type -Path (Join-Path $root 'tests\T66Native.cs') -ReferencedAssemblies System.Drawing
function Wait-Until([scriptblock]$test,[int]$seconds) {
    $end=[DateTime]::UtcNow.AddSeconds($seconds)
    while([DateTime]::UtcNow -lt $end) { $value=& $test; if($value) { return $value }; Start-Sleep -Milliseconds 100 }
    return $null
}
function Find-Button($element,[string]$name) {
    $condition=New-Object Windows.Automation.AndCondition((New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::NameProperty,$name)),(New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Button)))
    return $element.FindFirst([Windows.Automation.TreeScope]::Descendants,$condition)
}
function Invoke-Button($button) {
    if(-not $button -or -not $button.Current.IsEnabled -or $button.Current.ProcessId -ne $proc.Id) { throw 'Przycisk nie jest dostepny w procesie testowym.' }
    $pattern=$button.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern)
    ([Windows.Automation.InvokePattern]$pattern).Invoke()
}
function Complete-Dialog([string]$title,[string]$path) {
    Start-Sleep -Seconds 2
    $end=[DateTime]::UtcNow.AddSeconds(25)
    $attempted=$false
    while([DateTime]::UtcNow -lt $end) {
        $current=[T66Native]::DialogWithTitle([uint32]$proc.Id,$title)
        if($current -eq [IntPtr]::Zero) {if($attempted) {return $true}; Start-Sleep -Milliseconds 100; continue}
        $attempted=([T66Native]::SetDialogPath($current,[uint32]$proc.Id,$path) -or $attempted)
        Start-Sleep -Milliseconds 1200
    }
    return $false
}
$startup=New-Object Diagnostics.ProcessStartInfo
$startup.FileName=$exe; $startup.WorkingDirectory=$package; $startup.UseShellExecute=$false; $startup.RedirectStandardOutput=$true; $startup.RedirectStandardError=$true
$keys=@($startup.EnvironmentVariables.Keys); foreach($key in $keys) { if($key -match '^(QT_|QML_|QSG_|QTDIR|FFMPEG|PATH$)') { $startup.EnvironmentVariables.Remove($key) } }
$startup.EnvironmentVariables['PATH']="$env:SystemRoot\System32;$env:SystemRoot"
$startup.EnvironmentVariables['QT_SCALE_FACTOR']=$ScaleFactor
$scale=[double]::Parse($ScaleFactor,[Globalization.CultureInfo]::InvariantCulture)
$startup.EnvironmentVariables['LOCALAPPDATA']=Join-Path $run 'isolated-local'
$startup.EnvironmentVariables['APPDATA']=Join-Path $run 'isolated-roaming'
[IO.Directory]::CreateDirectory($startup.EnvironmentVariables['LOCALAPPDATA']) | Out-Null
[IO.Directory]::CreateDirectory($startup.EnvironmentVariables['APPDATA']) | Out-Null
$proc=New-Object Diagnostics.Process; $proc.StartInfo=$startup
try {
    if(-not $proc.Start()) { throw 'Nie uruchomiono EXE.' }
    $stdout=$proc.StandardOutput.ReadToEndAsync(); $stderr=$proc.StandardError.ReadToEndAsync()
    $window=Wait-Until { $proc.Refresh(); if($proc.HasExited) {throw "Proces zakonczyl sie: $($proc.ExitCode)"}; if($proc.MainWindowHandle -ne [IntPtr]::Zero) {$proc.MainWindowHandle} } 45
    if(-not $window) { throw 'Brak okna procesu.' }
    $uia=[Windows.Automation.AutomationElement]::FromHandle($window)
    $open=Wait-Until { Find-Button $uia ([string]::Concat('Otw',[char]0x00f3,'rz')) } 5
    # Recovery UI must never be dismissed by the test. Its presence stops the test.
    $recoveryCondition=New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::AutomationIdProperty,'recoveryDialog')
    $recovery=$uia.FindFirst([Windows.Automation.TreeScope]::Descendants,$recoveryCondition)
    if($recovery -and -not $recovery.Current.IsOffscreen) {throw 'Wykryto odzyskiwanie; przerwano bez zmiany.'}
    if($open) { Invoke-Button $open } else {
        Log 'Brak drzewa UIA Qt; uzywam wiadomosci myszy do wlasnego okna.'
        if(-not [T66Native]::Click($window,[uint32]$proc.Id,[int](150*$scale),[int](30*$scale))) {throw 'Nie mozna kliknac Otworz we wlasnym oknie.'}
    }
    $openTitle=[string]::Concat('Otw',[char]0x00f3,'rz projekt')
    $dialog=Wait-Until { $h=[T66Native]::DialogWithTitle([uint32]$proc.Id,$openTitle); if($h -ne [IntPtr]::Zero) {$h} } 30
    if(-not $dialog) {
        [T66Native]::Capture($window,[uint32]$proc.Id,(Join-Path $run 'po-otworz.png')) | Out-Null
        throw 'Nie pokazano natywnego dialogu otwarcia.'
    }
    $set=Complete-Dialog $openTitle $projectPath
    if(-not $set) {
        [IO.File]::WriteAllText((Join-Path $run 'dialog-controls.txt'),[T66Native]::DescribeDialog($dialog,[uint32]$proc.Id))
        throw 'Nie obsluzono pol dialogu otwarcia procesu.'
    }
    $play=Wait-Until { $b=Find-Button $uia ([string]::Concat('Odtw',[char]0x00f3,'rz')); if($b -and $b.Current.IsEnabled){$b} } 5
    if(-not $play) {Start-Sleep -Seconds 5}
    if(-not [T66Native]::Capture($window,[uint32]$proc.Id,(Join-Path $run 'otwarty-projekt.png'))) {throw 'Nie udalo sie zapisac okna.'}
    if(-not $EditSave) {
        if($play) {Invoke-Button $play} elseif(-not [T66Native]::Space($window,[uint32]$proc.Id)) {throw 'Nie mozna uruchomic odtwarzania.'}
        $peak=0.0
        $end=[DateTime]::UtcNow.AddSeconds(12)
        while([DateTime]::UtcNow -lt $end) { if($proc.HasExited){throw 'Proces zakonczyl sie podczas odtwarzania.'}; $p=[T66Native]::Peak([uint32]$proc.Id); $peak=[Math]::Max($peak,$p); if($peak -gt 0.0001){break}; Start-Sleep -Milliseconds 100 }
        if($peak -le 0.0001) {throw 'Brak wykrytego sygnalu sesji audio procesu.'}
        Log "Audio sesji procesu peak=$peak"
        $pause=Find-Button $uia 'Pauza'; if($pause -and $pause.Current.IsEnabled) {Invoke-Button $pause}
    }
    if($EditSave) {
        Log "Stan przed edycja: $([T66Native]::DescribeWindow($window,[uint32]$proc.Id))"
        [T66Native]::Click($window,[uint32]$proc.Id,[int](223*$scale),[int](526*$scale)) | Out-Null
        [T66Native]::Click($window,[uint32]$proc.Id,[int](223*$scale),[int](565*$scale)) | Out-Null
        Start-Sleep -Milliseconds 500
        if(-not [T66Native]::Key($window,[uint32]$proc.Id,0x53)) {throw 'Nie wyslano podzialu.'}
        Start-Sleep -Seconds 1
        [T66Native]::Capture($window,[uint32]$proc.Id,(Join-Path $run 'po-podziale.png')) | Out-Null
        $closeState=[T66Native]::DescribeWindow($window,[uint32]$proc.Id)
        [IO.File]::WriteAllText((Join-Path $run 'owned-windows.txt'),[T66Native]::DescribeOwnedWindows([uint32]$proc.Id))
        if(-not [T66Native]::Close($window,[uint32]$proc.Id)) {throw "Nie wyslano zamkniecia wlasnego okna: $closeState Win32=$([T66Native]::LastError())"}
        Log "WM_CLOSE: $closeState"
        Start-Sleep -Seconds 2
        [T66Native]::Capture($window,[uint32]$proc.Id,(Join-Path $run 'potwierdzenie-zmian.png')) | Out-Null
        if(-not [T66Native]::Key($window,[uint32]$proc.Id,0x0d)) {throw 'Nie wyslano potwierdzenia zapisu.'}
        if(-not $proc.WaitForExit(30000)) {throw 'Okno nie zamknelo sie po zatwierdzeniu zapisu.'}
        Start-Sleep -Seconds 2
        $saved=(Get-FileHash -LiteralPath $projectPath -Algorithm SHA256).Hash
        if($saved -eq $sourceHashes[$projectPath]) {throw 'Nie potwierdzono zmiany i zapisu projektu.'}
        $changed=Get-Content -LiteralPath $projectPath -Encoding UTF8 -Raw | ConvertFrom-Json
        if(@($changed.clips).Count -le @($project.clips).Count) {throw 'Zapis nie zawiera podzialu klipu.'}
        foreach($name in $sourceHashes.Keys) {if($name -ne $projectPath -and (Get-FileHash -LiteralPath $name -Algorithm SHA256).Hash -ne $sourceHashes[$name]) {throw 'Zmiana syntetycznego zrodla.'}}
        Log "Zapisano podzial na osi: clips=$(@($project.clips).Count) -> $(@($changed.clips).Count) SHA256=$saved"
        Log "Projekt testowy: $projectPath"
        return
    }
    if($SeparateSrt) {
        $width=[T66Native]::ClientWidth($window,[uint32]$proc.Id)
        if(-not [T66Native]::Click($window,[uint32]$proc.Id,($width-[int](215*$scale)),[int](30*$scale))) {throw 'Nie mozna wybrac napisow SRT.'}
        Start-Sleep -Milliseconds 400
        [T66Native]::Key($window,[uint32]$proc.Id,0x28) | Out-Null
        [T66Native]::Key($window,[uint32]$proc.Id,0x0d) | Out-Null
        Start-Sleep -Milliseconds 400
    }
    $export=Wait-Until { $b=Find-Button $uia 'Eksportuj MP4'; if($b -and $b.Current.IsEnabled){$b} } 5
    if($export) {Invoke-Button $export} else {
        $width=[T66Native]::ClientWidth($window,[uint32]$proc.Id)
        if($width -lt 1000 -or -not [T66Native]::Click($window,[uint32]$proc.Id,($width-[int](70*$scale)),[int](30*$scale))) {throw 'Nie mozna kliknac eksportu we wlasnym oknie.'}
    }
    $target=Join-Path $run 'Wynik syntetyczny.mp4'
    $saveTitle='Wybierz now'+[char]0x0105+' nazw'+[char]0x0119+' filmu'
    $dialog=Wait-Until { $h=[T66Native]::DialogWithTitle([uint32]$proc.Id,$saveTitle); if($h -ne [IntPtr]::Zero) {$h} } 30
    if(-not $dialog -or -not (Complete-Dialog $saveTitle $target)) {throw 'Nie obsluzono dialogu zapisu procesu.'}
    $done=Wait-Until { if($proc.HasExited){throw 'Proces zakonczyl sie podczas eksportu.'}; if((Test-Path -LiteralPath $target -PathType Leaf) -and @(Get-ChildItem -LiteralPath $run -Filter '*.partial.mp4' -File -Force).Count -eq 0){$true} } 300
    if(-not $done) {throw 'Eksport nie zakonczyl sie lub pozostal partial.'}
    if($SeparateSrt) {
        $srt=[IO.Path]::ChangeExtension($target,'.srt')
        if(-not (Test-Path -LiteralPath $srt -PathType Leaf)) {throw 'Nie zapisano SRT.'}
        $srtText=Get-Content -LiteralPath $srt -Raw -Encoding UTF8
        if($srtText -notmatch '00:00:01,000 --> 00:00:03,000') {throw 'Niepoprawne czasy SRT.'}
        Log 'Zapisano SRT z czasem 1-3 s.'
    }
    if(-not [T66Native]::Capture($window,[uint32]$proc.Id,(Join-Path $run 'eksport.png'))) {throw 'Nie udalo sie zapisac okna po eksporcie.'}
    $proc.Refresh(); $modules=@($proc.Modules | ForEach-Object { [pscustomobject]@{name=$_.ModuleName; path=$_.FileName; version=$_.FileVersionInfo.FileVersion} })
    $modules | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $run 'modules.json') -Encoding UTF8
    foreach($name in @('Qt6Core.dll','Qt6Gui.dll','avcodec-63.dll','avformat-63.dll','avutil-61.dll','avfilter-12.dll','swscale-10.dll','swresample-7.dll','windowsmediaplugin.dll')) {
        $found=@($modules | Where-Object { $_.name -ieq $name }); if($found.Count -ne 1 -or -not $found[0].path.StartsWith($package,[StringComparison]::OrdinalIgnoreCase)) {throw "Niewlasciwy modul $name"}
    }
    foreach($module in @($modules | Where-Object { $_.name -match '^Qt6.*\.dll$' })) {
        if(-not $module.path.StartsWith($package+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) {throw "Zewnetrzny modul Qt: $($module.name)"}
    }
    if(@($modules | Where-Object { $_.name -match '(?i)ffmpegmediaplugin|avcodec-(?!63)|avformat-(?!63)' }).Count -gt 0) {throw 'Wykryto konflikt wersji FFmpeg.'}
    $probeOut=Join-Path $run 'ffprobe.json'; $probeErr=Join-Path $run 'ffprobe-stderr.txt'
    $p=Start-Process $probe -ArgumentList @('-v','error','-count_frames','-show_streams','-show_format','-of','json',('"'+$target+'"')) -Wait -PassThru -NoNewWindow -RedirectStandardOutput $probeOut -RedirectStandardError $probeErr
    if($p.ExitCode -ne 0) {throw 'ffprobe zakonczyl sie bledem.'}
    $data=Get-Content $probeOut -Raw -Encoding UTF8 | ConvertFrom-Json
    $video=@($data.streams | Where-Object codec_type -eq 'video'); $audio=@($data.streams | Where-Object codec_type -eq 'audio')
    if($video.Count -ne 1 -or $audio.Count -ne 1 -or $video[0].codec_name -ne 'h264' -or [int]$video[0].nb_read_frames -ne 360 -or $audio[0].codec_name -ne 'aac' -or $audio[0].sample_rate -ne '48000') {throw 'Niepoprawne parametry filmu T53.'}
    $p=Start-Process $ff -ArgumentList @('-v','error','-xerror','-nostdin','-i',('"'+$target+'"'),'-map','0:v:0','-map','0:a:0','-f','null','NUL') -Wait -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $run 'decode-stdout.txt') -RedirectStandardError (Join-Path $run 'decode-stderr.txt')
    if($p.ExitCode -ne 0) {throw 'Blad pelnego dekodowania FFmpeg.'}
    foreach($name in $sourceHashes.Keys) {if((Get-FileHash -LiteralPath $name -Algorithm SHA256).Hash -ne $sourceHashes[$name]) {throw 'Zmiana syntetycznego zrodla.'}}
    Log "Projekt testowy: $projectPath"
    Log 'PASS: projekt, audio procesu, eksport, ffprobe, pelne dekodowanie i moduly.'
} finally {
    if($proc.Id -and -not $proc.HasExited) { $proc.CloseMainWindow() | Out-Null; if(-not $proc.WaitForExit(15000)) { $proc.Kill(); $proc.WaitForExit() } }
    if($stdout) {[IO.File]::WriteAllText((Join-Path $run 'app-stdout.txt'),$stdout.Result)}
    if($stderr) {[IO.File]::WriteAllText((Join-Path $run 'app-stderr.txt'),$stderr.Result)}
}
