#requires -Version 5.1
param(
    [Parameter(Mandatory=$true)] [ValidateSet('1080p60','4k30')] [string]$Size,
    [ValidateSet('All','Prepare','Preview','Export','LongExport')] [string]$Mode = 'All',
    [string]$ResumeId,
    [ValidateSet('copy','gpu','cpu')] [string]$LongRoute = 'copy',
    [ValidateRange(1,40)] [int]$LongPairs = 40,
    [string]$LongLabel = 'trial'
)
$ErrorActionPreference = 'Stop'
$previousPath = $env:PATH
try {
    $root = Split-Path -Parent $PSScriptRoot
    $config = Import-PowerShellDataFile -LiteralPath (Join-Path $root 'local.paths.psd1')
    $qtroot = $config.QtRoot
    if ($qtroot -isnot [string] -or [string]::IsNullOrWhiteSpace($qtroot)) { throw 'Brak QtRoot.' }
    if (-not [IO.Path]::IsPathRooted($qtroot)) { $qtroot = Join-Path $root $qtroot }
    $qtroot = [IO.Path]::GetFullPath($qtroot)
    if (-not (Test-Path -LiteralPath (Join-Path $qtroot 'bin') -PathType Container)) { throw 'Brak katalogu Qt bin.' }
    $ffroot = $config.FFmpegRoot
    if ($ffroot -isnot [string] -or [string]::IsNullOrWhiteSpace($ffroot)) { throw 'Brak FFmpegRoot.' }
    if (-not [IO.Path]::IsPathRooted($ffroot)) { $ffroot = Join-Path $root $ffroot }
    $ffmpeg = [IO.Path]::GetFullPath((Join-Path $ffroot 'bin\ffmpeg.exe'))
    $ffprobe = [IO.Path]::GetFullPath((Join-Path $ffroot 'bin\ffprobe.exe'))
    foreach ($tool in @($ffmpeg, $ffprobe)) { if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Brak narzędzia: $tool" } }
    $env:PATH = "$(Join-Path $ffroot 'bin');$(Join-Path $qtroot 'bin');$env:PATH"
    if ($Mode -eq 'LongExport') {
        if ($Size -ne '1080p60' -or -not $ResumeId) { throw 'LongExport wymaga 1080p60 i ResumeId przygotowanych syntetycznych wejść.' }
        if ($LongLabel -notmatch '^[A-Za-z0-9_-]+$') { throw 'Niepoprawna etykieta próby.' }
        $parsed = [guid]::Empty
        if (-not [guid]::TryParseExact($ResumeId, 'D', [ref]$parsed)) { throw 'ResumeId musi być UUID.' }
        $inputDir = Join-Path $root ("build\test-output\bench\" + $parsed.ToString('D'))
        $hashes = @{}
        foreach ($segment in 0,1) {
            $input = Join-Path $inputDir "1080p60-$segment.mp4"
            $marker = "$input.sha256"
            if (-not (Test-Path -LiteralPath $input -PathType Leaf) -or -not (Test-Path -LiteralPath $marker -PathType Leaf)) { throw "Brak wejścia lub sumy: $input" }
            $hash = (Get-FileHash -LiteralPath $input -Algorithm SHA256).Hash
            if ($hash -ne (Get-Content -LiteralPath $marker -Raw).Trim()) { throw "Niezgodna suma wejścia: $input" }
            $hashes["segment$segment"] = $hash
        }
        $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($root))
        if ($drive.AvailableFreeSpace -lt 40GB) { throw 'Potrzeba co najmniej 40 GiB wolnego miejsca.' }
        $id = [guid]::NewGuid().ToString('D')
        $out = Join-Path $root "build\test-output\long-export\$id"
        $evidence = Join-Path $root "build\evidence\T64-export-$id"
        New-Item -ItemType Directory -Path $out,$evidence -ErrorAction Stop | Out-Null
        $disk = Get-Partition -DriveLetter ([IO.Path]::GetPathRoot($out).Substring(0,1)) | Get-Disk | Select-Object Number,FriendlyName,BusType,Size
        $os = Get-CimInstance Win32_OperatingSystem
        $cpu = @(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors)
        $gpu = @(& nvidia-smi --query-gpu=name,driver_version,pci.bus_id,memory.total --format=csv,noheader)
        if ($LASTEXITCODE -ne 0) { throw 'Nie odczytano danych GPU.' }
        $ffversion = & $ffmpeg -version
        if ($LASTEXITCODE -ne 0) { throw 'Nie odczytano wersji FFmpeg.' }
        $qtversion = & (Join-Path $qtroot 'bin\qmake.exe') -query QT_VERSION
        if ($LASTEXITCODE -ne 0) { throw 'Nie odczytano wersji Qt.' }
        $environment = [ordered]@{date=(Get-Date).ToString('o'); route=$LongRoute; label=$LongLabel; pairs=$LongPairs; input=$inputDir; hashes=$hashes; output=$out; freeBytes=$drive.AvailableFreeSpace; disk=$disk; windows=$os.Caption; windowsVersion=$os.Version; cpu=$cpu; gpu=$gpu; ffmpeg=$ffversion[0]; qt=$qtversion; build='Release'}
        [IO.File]::WriteAllText((Join-Path $evidence 'environment.json'), ($environment | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($true))
        Write-Host "T64 $LongRoute $LongLabel wynik: $out dowody: $evidence"
        $exe = Join-Path $root 'build\release\bench_long_export.exe'
        $arguments = @(('"' + $inputDir + '"'), ('"' + $out + '"'), $LongRoute, [string]$LongPairs)
        $process = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -Wait -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $evidence 'stdout.txt') -RedirectStandardError (Join-Path $evidence 'stderr.txt')
        [IO.File]::WriteAllText((Join-Path $evidence 'exit.txt'), [string]$process.ExitCode)
        foreach ($segment in 0,1) {
            $input = Join-Path $inputDir "1080p60-$segment.mp4"
            if ((Get-FileHash -LiteralPath $input -Algorithm SHA256).Hash -ne $hashes["segment$segment"]) { throw "Zmienione wejście: $input" }
        }
        if ($process.ExitCode -ne 0) { throw "T64 $LongRoute nie powiódł się: $($process.ExitCode); dowody: $evidence" }
        # Niezależny pomiar ciszy w każdym kanale, poza czasem eksportu.
        $movie = Join-Path $out 'output.mp4'
        $silenceArgs = @('-hide_banner','-nostdin','-v','info','-xerror','-i',('"'+$movie+'"'),'-map','0:a:0','-af','silencedetect=noise=-45dB:d=0.005:mono=1','-f','null','NUL')
        $silence = Start-Process -FilePath $ffmpeg -ArgumentList $silenceArgs -WorkingDirectory $root -Wait -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $evidence 'silence-stdout.txt') -RedirectStandardError (Join-Path $evidence 'silence-stderr.txt')
        [IO.File]::WriteAllText((Join-Path $evidence 'silence-exit.txt'), [string]$silence.ExitCode)
        if ($silence.ExitCode -ne 0 -or (Select-String -LiteralPath (Join-Path $evidence 'silence-stderr.txt') -Pattern 'silence_start' -Quiet)) { throw "Wykryto ciszę lub błąd kontroli audio: $evidence" }
        return
    }
    $base = Join-Path $root 'build\test-output\bench'
    foreach ($dir in @((Join-Path $root 'build'), (Join-Path $root 'build\test-output'), $base)) {
        if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -ErrorAction Stop | Out-Null }
        $item = Get-Item -LiteralPath $dir -Force
        if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Niebezpieczny katalog: $dir" }
    }
    if ($ResumeId) {
        $parsed = [guid]::Empty
        if (-not [guid]::TryParseExact($ResumeId, 'D', [ref]$parsed)) { throw 'ResumeId musi być UUID w postaci D.' }
        $id = $parsed.ToString('D')
        $run = Join-Path $base $id
        $item = Get-Item -LiteralPath $run -Force
        if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Niebezpieczny katalog serii.' }
    } else {
        $id = [guid]::NewGuid().ToString('D')
        $run = Join-Path $base $id
        if (Test-Path -LiteralPath $run) { throw 'UUID już istnieje.' }
        New-Item -ItemType Directory -Path $run -ErrorAction Stop | Out-Null
    }
    Write-Host "Seria: $run"
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($run))
    if ($drive.AvailableFreeSpace -lt 40GB) { throw 'Potrzeba co najmniej 40 GiB wolnego miejsca na serię i wyniki.' }
    if ($Size -eq '1080p60') { $width=1920; $height=1080; $fps=60; $frames=450; $timescale=15360 }
    else { $width=3840; $height=2160; $fps=30; $frames=225; $timescale=15360 }
    foreach ($segment in 0,1) {
        $target = Join-Path $run "$Size-$segment.mp4"
        $marker = "$target.sha256"
        $existing = (Test-Path -LiteralPath $target) -or (Test-Path -LiteralPath $marker)
        if ($existing) {
            if (-not (Test-Path -LiteralPath $target -PathType Leaf) -or -not (Test-Path -LiteralPath $marker -PathType Leaf)) { throw "Niepełny segment: $target; zachowano go do diagnostyki." }
            foreach ($file in @($target,$marker)) { if ((Get-Item -LiteralPath $file -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Dowiązanie: $file" } }
            if ((Get-Content -LiteralPath $marker -Raw).Trim() -ne (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash) { throw "Zmieniony segment: $target" }
            Write-Host "Zachowano zweryfikowany segment: $target"
        }
        if (-not $existing) {
        # 11 bitów mieści 900 numerów. N+1 jest globalnym numerem obrazu A+B.
        $offset = $segment * $frames + 1
        $filter = "drawtext=fontfile='C\:/Windows/Fonts/arial.ttf':text='%{eif\:n+$offset\:d}':fontcolor=white:fontsize=48:box=1:boxcolor=black@1:x=16:y=16"
        for ($bit=0; $bit -lt 11; $bit++) {
            $x = 16 + 48*$bit
            $divisor = [int][math]::Pow(2,$bit)
            $filter += ",drawbox=x=${x}:y=100:w=40:h=40:color=black:t=fill,drawbox=x=${x}:y=100:w=40:h=40:color=white:t=fill:enable='eq(mod(floor((n+${offset})/${divisor})\,2)\,1)'"
        }
        $frequency = 440 + 440*$segment
        & $ffmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i "testsrc2=size=${width}x${height}:rate=${fps}:duration=7.5" -f lavfi -i "sine=frequency=${frequency}:sample_rate=48000:duration=7.5" -vf $filter -t 7.5 -c:v libx264 -preset veryfast -crf 20 -pix_fmt yuv420p -g $fps -keyint_min $fps -sc_threshold 0 -bf 3 -x264-params 'colorprim=bt709:transfer=bt709:colormatrix=bt709' -color_primaries bt709 -color_trc bt709 -colorspace bt709 -color_range tv -c:a aac -b:a 192k -ar 48000 -ac 2 -video_track_timescale $timescale -movflags +faststart $target
        if ($LASTEXITCODE -ne 0) { throw "Generowanie nie powiodło się ($LASTEXITCODE): $target" }
        }
        $json = & $ffprobe -v error -count_frames -show_streams -show_format -of json $target
        if ($LASTEXITCODE -ne 0) { throw "ffprobe nie powiódł się: $target" }
        $data = ($json -join "`n") | ConvertFrom-Json
        $v = @($data.streams | Where-Object codec_type -eq 'video')
        $a = @($data.streams | Where-Object codec_type -eq 'audio')
        if ($v.Count -ne 1 -or $a.Count -ne 1 -or $v[0].codec_name -ne 'h264' -or $v[0].width -ne $width -or $v[0].height -ne $height -or $v[0].pix_fmt -ne 'yuv420p' -or $v[0].color_range -ne 'tv' -or $v[0].color_space -ne 'bt709' -or $v[0].color_transfer -ne 'bt709' -or $v[0].color_primaries -ne 'bt709' -or $v[0].r_frame_rate -ne "$fps/1" -or [int]$v[0].nb_read_frames -ne $frames -or [int]$v[0].has_b_frames -lt 1 -or $a[0].codec_name -ne 'aac' -or $a[0].sample_rate -ne '48000' -or $a[0].channels -ne 2) { throw "Niepoprawne parametry segmentu: $target" }
        foreach ($stream in @($v[0],$a[0])) {
            $duration = [double]::Parse([string]$stream.duration,[Globalization.CultureInfo]::InvariantCulture)
            if ([math]::Abs($duration - 7.5) -gt 0.001) { throw "Niepoprawny czas strumienia: $target" }
        }
        & $ffmpeg -hide_banner -v error -xerror -nostdin -i $target -map 0:v:0 -map 0:a:0 -f null NUL
        if ($LASTEXITCODE -ne 0) { throw "Pełny odczyt nie powiódł się: $target" }
        if (-not $existing) {
        $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
        $f = [IO.File]::Open($marker,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        try { $bytes = [Text.Encoding]::ASCII.GetBytes($hash); $f.Write($bytes,0,$bytes.Length) } finally { $f.Dispose() }
        Write-Host "Przygotowano: $target SHA256=$hash"
        }
    }
    if ($Mode -ne 'Prepare') {
        $programs = if ($Mode -eq 'All') { @('preview','export') } else { @($Mode.ToLowerInvariant()) }
        foreach ($program in $programs) {
            $exe = Join-Path $root "build\release\bench_$program.exe"
            if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Brak programu: $exe" }
            $trial = Join-Path $run ([guid]::NewGuid().ToString('D'))
            if (Test-Path -LiteralPath $trial) { throw "Katalog juz istnieje: $trial" }
            New-Item -ItemType Directory -Path $trial -ErrorAction Stop | Out-Null
            Write-Host "Pomiar $program`: $trial"
            $envFile = Join-Path $run ((Split-Path -Leaf $trial) + '-environment.json')
            $os = Get-CimInstance Win32_OperatingSystem
            $cpu = @(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors)
            $gpu = @(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,AdapterRAM,PNPDeviceID)
            $ffversion = & $ffmpeg -version
            if ($LASTEXITCODE -ne 0) { throw 'Nie odczytano wersji FFmpeg.' }
            $probeversion = & $ffprobe -version
            if ($LASTEXITCODE -ne 0) { throw 'Nie odczytano wersji ffprobe.' }
            $qtVersion = $null
            $qmake = Join-Path $qtroot 'bin\qmake.exe'
            if (Test-Path -LiteralPath $qmake -PathType Leaf) {
                $qtVersion = & $qmake -query QT_VERSION
                if ($LASTEXITCODE -ne 0) { $qtVersion = $null }
            }
            $nvidia = $null
            $smi = Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
            if ($smi) {
                $nvidia = @(& $smi.Source --query-gpu=name,driver_version --format=csv,noheader)
                if ($LASTEXITCODE -ne 0) { $nvidia = @('nvidia-smi: error') }
            }
            $environment = [ordered]@{ windows = $os.Caption; windowsVersion = $os.Version; cpu = $cpu; gpu = $gpu; nvidia = $nvidia; freeBytes = $drive.AvailableFreeSpace; ffmpeg = $ffversion[0]; ffprobe = $probeversion[0]; qtVersion = $qtVersion; qtRoot = $qtroot; ffmpegRoot = $ffroot; size = $Size; run = $run; trial = $trial }
            $jsonBytes = [Text.UTF8Encoding]::new($true).GetBytes(($environment | ConvertTo-Json -Depth 6))
            $file = [IO.File]::Open($envFile,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
            try { $file.Write($jsonBytes,0,$jsonBytes.Length) } finally { $file.Dispose() }
            & $exe $run $Size $trial
            if ($LASTEXITCODE -ne 0) { throw "Pomiar $program nie powiodl sie ($LASTEXITCODE): $trial" }
        }
    }
} catch { Write-Error $_; exit 1 }
finally { $env:PATH = $previousPath }
