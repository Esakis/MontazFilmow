#requires -Version 5.1
$ErrorActionPreference = 'Stop'
try {
    $root = Split-Path -Parent $PSScriptRoot
    $config = Import-PowerShellDataFile -LiteralPath (Join-Path $root 'local.paths.psd1')
    $ffroot = $config.FFmpegRoot
    if ($ffroot -isnot [string] -or [string]::IsNullOrWhiteSpace($ffroot)) { throw 'Brak FFmpegRoot.' }
    if (-not [IO.Path]::IsPathRooted($ffroot)) { $ffroot = Join-Path $root $ffroot }
    $ffmpeg = Join-Path $ffroot 'bin\ffmpeg.exe'
    $ffprobe = Join-Path $ffroot 'bin\ffprobe.exe'
    foreach ($tool in @($ffmpeg, $ffprobe)) { if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Brak narzędzia: $tool" } }
    foreach ($folder in @((Join-Path $root 'build'), (Join-Path $root 'build\fixtures'))) {
        if (Test-Path -LiteralPath $folder) {
            $item = Get-Item -LiteralPath $folder -Force
            if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Niebezpieczny katalog: $folder" }
        } else { New-Item -ItemType Directory -Path $folder | Out-Null }
    }
    $dir = Join-Path $root 'build\fixtures'
    $target = Join-Path $dir 't18-numbered-1080p60.mp4'
    $marker = Join-Path $dir '.t18-numbered-1080p60.mp4.sha256'
    foreach ($itemPath in @($target, $marker)) {
        $item = Get-Item -LiteralPath $itemPath -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint))) { throw "Niebezpieczny plik lub dowiązanie: $itemPath" }
    }
    function Test-Video([string]$path) {
        $json = & $ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=codec_name,width,height,pix_fmt,r_frame_rate,nb_read_frames,has_b_frames -of json $path
        if ($LASTEXITCODE -ne 0) { throw "ffprobe nie powiódł się: $LASTEXITCODE" }
        $data = ($json -join "`n") | ConvertFrom-Json
        $streams = @($data.streams)
        if ($streams.Count -ne 1) { return $false }
        $s = $streams[0]
        return ($s.codec_name -eq 'h264' -and $s.width -eq 1920 -and $s.height -eq 1080 -and
            $s.pix_fmt -eq 'yuv420p' -and $s.r_frame_rate -eq '60/1' -and $s.nb_read_frames -eq '150' -and $s.has_b_frames -gt 0)
    }
    $hasTarget = Test-Path -LiteralPath $target -PathType Leaf
    $hasMarker = Test-Path -LiteralPath $marker -PathType Leaf
    if ($hasTarget -or $hasMarker) {
        if (-not $hasTarget -or -not $hasMarker) { throw "Niepełna para próbki i znacznika: $target. Sprawdź i przenieś ręcznie." }
        $saved = (Get-Content -LiteralPath $marker -Raw).Trim()
        $actual = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
        if ($saved -notmatch '^[A-Fa-f0-9]{64}$' -or $actual -ne $saved -or -not (Test-Video $target)) {
            throw "Nie nadpisuję zmienionej próbki: $target. Sprawdź i przenieś ją wraz ze znacznikiem ręcznie."
        }
        Write-Host "Pominięto poprawny: $target; SHA256=$actual"
        exit 0
    }
    $temp = Join-Path $dir ('.t18-' + [guid]::NewGuid().ToString('N') + '.mp4')
    try {
        # Jak T17: osiem pól 40x40 od x=16+48*bit, y=300; bit najmłodszy po lewej.
        $filter = "drawtext=fontfile='C\:/Windows/Fonts/arial.ttf':text='%{eif\:n+1\:d}':fontcolor=white:fontsize=48:box=1:boxcolor=black@0.8:x=16:y=16"
        for ($bit = 0; $bit -lt 8; $bit++) {
            $x = 16 + 48 * $bit
            $divisor = [int][math]::Pow(2, $bit)
            $filter += ",drawbox=x=${x}:y=300:w=40:h=40:color=black:t=fill,drawbox=x=${x}:y=300:w=40:h=40:color=white:t=fill:enable='eq(mod(floor((n+1)/${divisor})\,2)\,1)'"
        }
        & $ffmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i 'testsrc2=size=1920x1080:rate=60:duration=2.5' -vf $filter -frames:v 150 -an -c:v libx264 -preset medium -pix_fmt yuv420p -g 60 -keyint_min 60 -sc_threshold 0 -bf 3 -video_track_timescale 15360 -movflags +faststart $temp
        if ($LASTEXITCODE -ne 0) { throw "Generowanie FFmpeg nie powiodło się: $LASTEXITCODE" }
        if (-not (Test-Video $temp)) { throw 'Wygenerowany materiał nie spełnia parametrów.' }
        $hash = (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash
        [IO.File]::Move($temp, $target)
        $stream = [IO.File]::Open($marker, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
        try { $bytes = [Text.Encoding]::ASCII.GetBytes($hash); $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
        Write-Host "Przygotowano: $target; SHA256=$hash"
    } finally { if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force } }
} catch { Write-Error $_; exit 1 }
exit 0
