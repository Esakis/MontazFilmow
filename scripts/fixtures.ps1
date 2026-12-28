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
    if (-not (Test-Path -LiteralPath $ffmpeg -PathType Leaf) -or -not (Test-Path -LiteralPath $ffprobe -PathType Leaf)) { throw 'Brak ffmpeg.exe lub ffprobe.exe.' }
    $dir = Join-Path $root 'build\fixtures'
    foreach ($folder in @((Join-Path $root 'build'), $dir)) {
        if (Test-Path -LiteralPath $folder) {
            $item = Get-Item -LiteralPath $folder -Force
            if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Niebezpieczny katalog: $folder" }
        } else { New-Item -ItemType Directory -Path $folder | Out-Null }
    }
    if (-not ('T05FileLinks' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class T05FileLinks {
    [StructLayout(LayoutKind.Sequential)] public struct Info {
        public uint attrs, creationLow, creationHigh, accessLow, accessHigh, writeLow, writeHigh, volume, sizeHigh, sizeLow, links, indexHigh, indexLow;
    }
    [DllImport("kernel32.dll", SetLastError=true)] public static extern bool GetFileInformationByHandle(SafeFileHandle h, out Info i);
    public static uint Count(string path) {
        using (var f = System.IO.File.Open(path, System.IO.FileMode.Open, System.IO.FileAccess.Read, System.IO.FileShare.ReadWrite | System.IO.FileShare.Delete)) {
            Info i; if (!GetFileInformationByHandle(f.SafeFileHandle, out i)) throw new System.ComponentModel.Win32Exception(); return i.links;
        }
    }
}
'@
    }
    function Assert-SafeFile([string]$path) {
        $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
        if ($null -ne $item -and ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or [T05FileLinks]::Count($path) -ne 1)) { throw "Niebezpieczny plik lub dowiązanie: $path" }
    }
    function Test-Fixture([string]$path, [string]$kind) {
        $json = & $ffprobe -v error -count_frames -show_streams -show_format -of json $path
        if ($LASTEXITCODE -ne 0 -or -not $json) { return $false }
        try { $data = ($json -join "`n") | ConvertFrom-Json } catch { return $false }
        $v = @($data.streams | Where-Object codec_type -eq 'video')
        $a = @($data.streams | Where-Object codec_type -eq 'audio')
        $seconds = 0.0
        if (-not [double]::TryParse([string]$data.format.duration, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$seconds)) { return $false }
        if ($kind -in @('numbered-30', 'numbered-60', 'numbered-vfr')) {
            if ($v.Count -ne 1 -or $a.Count -ne 1 -or $v[0].codec_name -ne 'h264' -or $v[0].width -ne 640 -or $v[0].height -ne 360 -or $v[0].pix_fmt -ne 'yuv420p' -or $v[0].has_b_frames -lt 1 -or $a[0].codec_name -ne 'aac' -or $a[0].sample_rate -ne '48000' -or $a[0].channels -ne 2) { return $false }
            $framesJson = & $ffprobe -v error -select_streams v:0 -show_frames -show_entries frame=best_effort_timestamp,key_frame,pict_type -of json $path
            if ($LASTEXITCODE -ne 0 -or -not $framesJson) { return $false }
            try { $frames = @(($framesJson -join "`n" | ConvertFrom-Json).frames) } catch { return $false }
            if ($frames.Count -ne 150 -or @($frames | Where-Object pict_type -eq 'B').Count -lt 1) { return $false }
            $deltas = @{}
            for ($i = 0; $i -lt $frames.Count; $i++) {
                if ([int]$frames[$i].key_frame -ne [int]($i % 60 -eq 0)) { return $false }
                if ($i -gt 0) {
                    $delta = [long]$frames[$i].best_effort_timestamp - [long]$frames[$i-1].best_effort_timestamp
                    if ($delta -le 0) { return $false }
                    $deltas[[string]$delta] = $true
                }
            }
            return (($kind -eq 'numbered-vfr' -and $deltas.Count -gt 1) -or ($kind -ne 'numbered-vfr' -and $deltas.Count -eq 1))
        }
        if ($kind -in @('seek-cfr', 'seek-vfr')) {
            if ($v.Count -ne 1 -or $a.Count -ne 0 -or $v[0].codec_name -ne 'h264' -or $v[0].width -ne 320 -or $v[0].height -ne 180 -or $v[0].pix_fmt -ne 'yuv420p' -or $v[0].has_b_frames -lt 1) { return $false }
            $framesJson = & $ffprobe -v error -select_streams v:0 -show_frames -show_entries frame=best_effort_timestamp,key_frame,pict_type -of json $path
            if ($LASTEXITCODE -ne 0 -or -not $framesJson) { return $false }
            try { $frames = @(($framesJson -join "`n" | ConvertFrom-Json).frames) } catch { return $false }
            $expectedCount = if ($kind -eq 'seek-cfr') { 150 } else { 120 }
            if ($frames.Count -ne $expectedCount -or @($frames | Where-Object key_frame -eq 1).Count -lt 3 -or @($frames | Where-Object pict_type -eq 'B').Count -lt 1) { return $false }
            $deltas = @{}
            for ($i = 1; $i -lt $frames.Count; $i++) {
                $delta = [long]$frames[$i].best_effort_timestamp - [long]$frames[$i-1].best_effort_timestamp
                if ($delta -le 0) { return $false }
                $deltas[[string]$delta] = $true
            }
            return (($kind -eq 'seek-cfr' -and $deltas.Count -eq 1) -or ($kind -eq 'seek-vfr' -and $deltas.Count -gt 1))
        }
        if ($kind -eq 't52-rotated') {
            $rotation = @($v[0].side_data_list | Where-Object { $_.side_data_type -eq 'Display Matrix' -and [int]$_.rotation -eq 90 })
            return ($v.Count -eq 1 -and $a.Count -eq 0 -and $v[0].codec_name -eq 'hevc' -and $v[0].width -eq 640 -and $v[0].height -eq 480 -and $v[0].pix_fmt -eq 'yuv420p' -and $v[0].color_primaries -eq 'bt709' -and $v[0].color_transfer -eq 'bt709' -and $v[0].nb_read_frames -eq '30' -and $rotation.Count -eq 1 -and [math]::Abs($seconds-1) -lt 0.1)
        }
        if ($kind -eq 'voice') { return ($v.Count -eq 0 -and $a.Count -eq 1 -and $a[0].codec_name -eq 'mp3' -and $a[0].sample_rate -eq '48000' -and $a[0].channels -eq 2 -and [math]::Abs($seconds-20) -lt 0.1) }
        if ($kind -eq 'music') { return ($v.Count -eq 0 -and $a.Count -eq 1 -and $a[0].codec_name -eq 'pcm_s16le' -and $a[0].sample_rate -eq '48000' -and $a[0].channels -eq 2 -and [math]::Abs($seconds-20) -lt 0.01) }
        if ($v.Count -ne 1 -or $v[0].codec_name -ne 'h264' -or $v[0].width -ne 640 -or $v[0].height -ne 360 -or $v[0].pix_fmt -ne 'yuv420p' -or $v[0].r_frame_rate -ne '30/1' -or $v[0].nb_read_frames -ne '150' -or $v[0].has_b_frames -lt 1 -or $v[0].color_primaries -ne 'bt709' -or $v[0].color_transfer -ne 'bt709' -or [math]::Abs($seconds-5) -ge 0.1) { return $false }
        if ($kind -eq 'silent') { return $a.Count -eq 0 }
        return ($a.Count -eq 1 -and $a[0].codec_name -eq 'aac' -and $a[0].sample_rate -eq '48000' -and $a[0].channels -eq 2)
    }
    function Save-Fixture([string]$name, [string]$kind, [string]$color, [int]$frequency) {
        $target = Join-Path $dir $name
        $marker = Join-Path $dir ('.' + $name + '.sha256')
        Assert-SafeFile $target
        Assert-SafeFile $marker
        $hasTarget = Test-Path -LiteralPath $target -PathType Leaf
        $hasMarker = Test-Path -LiteralPath $marker -PathType Leaf
        if ($hasTarget -or $hasMarker) {
            if (-not $hasTarget -or -not $hasMarker) { throw "Niepełna para plik i znacznik: $target. Sprawdź i przenieś je ręcznie." }
            $saved = (Get-Content -LiteralPath $marker -Raw).Trim()
            $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
            $sameCopy = $kind -ne 'copy' -or $hash -eq (Get-FileHash -LiteralPath (Join-Path $dir 'A.mp4')).Hash
            if ($saved -notmatch '^[A-Fa-f0-9]{64}$' -or $hash -ne $saved -or -not $sameCopy -or -not (Test-Fixture $target $kind)) { throw "Nie nadpisuję zmienionej lub niepoprawnej próbki: $target. Sprawdź i przenieś ją wraz ze znacznikiem ręcznie." }
            Write-Host "Pominięto poprawny: $name"; return
        }
        $temp = Join-Path $dir ('.t05-' + [guid]::NewGuid().ToString('N') + [IO.Path]::GetExtension($name))
        try {
            if ($kind -eq 't52-rotated') {
                $intermediate = Join-Path $dir ('.t52-' + [guid]::NewGuid().ToString('N') + '.mov')
                try {
                    # Bia?e ko?o na ciemnoszarym tle i czerwony znacznik w lewym g?rnym rogu.
                    $filter = "geq=lum='if(lte((X-320)*(X-320)+(Y-240)*(Y-240),10000),220,48)':cb=128:cr=128,drawbox=x=40:y=40:w=80:h=60:color=red:t=fill"
                    & $ffmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i 'color=c=gray:s=640x480:r=30:d=1' -vf $filter -an -c:v libx265 -preset ultrafast -threads 2 -x265-params 'pools=1:frame-threads=1:colorprim=bt709:transfer=bt709:colormatrix=bt709' -pix_fmt yuv420p -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 $intermediate
                    if ($LASTEXITCODE -ne 0) { throw "ffmpeg kodowanie $name : kod $LASTEXITCODE" }
                    & $ffmpeg -hide_banner -loglevel error -nostdin -n -display_rotation:v:0 90 -i $intermediate -map 0:v:0 -c copy $temp
                    if ($LASTEXITCODE -ne 0) { throw "ffmpeg obr?t $name : kod $LASTEXITCODE" }
                } finally { if (Test-Path -LiteralPath $intermediate) { Remove-Item -LiteralPath $intermediate -Force } }
            } elseif ($kind -eq 'copy') {
                Copy-Item -LiteralPath (Join-Path $dir 'A.mp4') -Destination $temp
            } elseif ($kind -eq 'music') {
                & $ffmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i 'sine=frequency=220:sample_rate=48000:duration=20' -ac 2 -c:a pcm_s16le $temp
                if ($LASTEXITCODE -ne 0) { throw "ffmpeg $name : kod $LASTEXITCODE" }
            } elseif ($kind -eq 'voice') {
                & $ffmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i 'sine=frequency=660:sample_rate=48000:duration=20' -ac 2 -c:a libmp3lame -b:a 192k $temp
                if ($LASTEXITCODE -ne 0) { throw "ffmpeg $name : kod $LASTEXITCODE" }
            } elseif ($kind -in @('numbered-30', 'numbered-60', 'numbered-vfr')) {
                # Pola 40x40, x=16+48*bit, y=300; bit 0 po lewej. Numer obrazu od 1.
                # W VFR select jest przed numerowaniem: numer odpowiada pozycji prezentacji.
                $rate = if ($kind -eq 'numbered-60') { 60 } else { 30 }
                $duration = if ($kind -eq 'numbered-vfr') { 6.3 } elseif ($rate -eq 60) { 2.5 } else { 5 }
                $filter = if ($kind -eq 'numbered-vfr') { 'select=not(eq(mod(n\,5)\,2)),' } else { '' }
                $filter += "drawtext=fontfile='C\:/Windows/Fonts/arial.ttf':text='%{eif\:n+1\:d}':fontcolor=white:fontsize=48:box=1:boxcolor=black@0.8:x=16:y=16"
                for ($bit = 0; $bit -lt 8; $bit++) {
                    $x = 16 + 48 * $bit
                    $divisor = [int][math]::Pow(2, $bit)
                    $filter += ",drawbox=x=${x}:y=300:w=40:h=40:color=black:t=fill,drawbox=x=${x}:y=300:w=40:h=40:color=white:t=fill:enable='eq(mod(floor((n+1)/${divisor})\,2)\,1)'"
                }
                # Chirp 400 + 100*t Hz: częstotliwość pozwala sprawdzić chwilę źródła po cięciu.
                $arguments = @('-hide_banner','-loglevel','error','-nostdin','-n','-f','lavfi','-i',"testsrc2=size=640x360:rate=${rate}:duration=${duration}",'-f','lavfi','-i',"aevalsrc=0.25*sin(2*PI*(400*t+50*t*t)):s=48000:d=${duration}",'-vf',$filter,'-fps_mode','vfr','-frames:v','150','-map','0:v:0','-map','1:a:0','-c:v','libx264','-preset','medium','-pix_fmt','yuv420p','-g','60','-keyint_min','60','-sc_threshold','0','-bf','3','-video_track_timescale','15360','-c:a','aac','-b:a','192k','-ar','48000','-ac','2','-movflags','+faststart',$temp)
                & $ffmpeg @arguments
                if ($LASTEXITCODE -ne 0) { throw "ffmpeg $name : kod $LASTEXITCODE" }
            } elseif ($kind -in @('seek-cfr', 'seek-vfr')) {
                $arguments = @('-hide_banner','-loglevel','error','-nostdin','-n','-f','lavfi','-i','testsrc2=size=320x180:rate=30:duration=5')
                if ($kind -eq 'seek-vfr') { $arguments += @('-vf','select=not(eq(mod(n\,5)\,2))','-fps_mode','vfr') }
                $arguments += @('-an','-c:v','libx264','-preset','medium','-pix_fmt','yuv420p','-g','30','-keyint_min','30','-sc_threshold','0','-bf','3','-video_track_timescale','15360',$temp)
                & $ffmpeg @arguments
                if ($LASTEXITCODE -ne 0) { throw "ffmpeg $name : kod $LASTEXITCODE" }
            } else {
                $arguments = @('-hide_banner','-loglevel','error','-nostdin','-n','-f','lavfi','-i',"color=c=${color}:s=640x360:r=30:d=5")
                if ($kind -ne 'silent') { $arguments += @('-f','lavfi','-i',"sine=frequency=${frequency}:sample_rate=48000:duration=5") }
                $arguments += @('-map','0:v:0','-c:v','libx264','-preset','medium','-profile:v','high','-pix_fmt','yuv420p','-g','60','-keyint_min','60','-sc_threshold','0','-bf','3','-color_range','tv','-colorspace','bt709','-color_primaries','bt709','-color_trc','bt709','-x264-params','colorprim=bt709:transfer=bt709:colormatrix=bt709','-video_track_timescale','15360')
                if ($kind -eq 'silent') { $arguments += '-an' } else { $arguments += @('-map','1:a:0','-c:a','aac','-b:a','192k','-ar','48000','-ac','2') }
                $arguments += @('-t','5','-movflags','+faststart',$temp)
                & $ffmpeg @arguments
                if ($LASTEXITCODE -ne 0) { throw "ffmpeg $name : kod $LASTEXITCODE" }
            }
            if (-not (Test-Fixture $temp $kind)) { throw "Niepoprawna próbka tymczasowa: $name" }
            $hash = (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash
            [IO.File]::Move($temp, $target)
            $markerStream = [IO.File]::Open($marker, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
            try { $bytes = [Text.Encoding]::ASCII.GetBytes($hash); $markerStream.Write($bytes, 0, $bytes.Length) } finally { $markerStream.Dispose() }
            Write-Host "Przygotowano: $name"
        } finally { if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force } }
    }
    Save-Fixture 't52-rotated-hevc.mov' 't52-rotated' '' 0
    Save-Fixture 'seek-cfr.mp4' 'seek-cfr' '' 0
    Save-Fixture 'seek-vfr.mp4' 'seek-vfr' '' 0
    Save-Fixture 't17-numbered-30.mp4' 'numbered-30' '' 0
    Save-Fixture 't17-numbered-60.mp4' 'numbered-60' '' 0
    Save-Fixture 't17-numbered-vfr.mp4' 'numbered-vfr' '' 0
    Save-Fixture 'A.mp4' 'clip' 'red' 440
    Save-Fixture 'B.mp4' 'clip' 'blue' 880
    Save-Fixture 'silent.mp4' 'silent' 'black' 0
    Save-Fixture 'music.wav' 'music' '' 0
    Save-Fixture 'voice.mp3' 'voice' '' 0
    Save-Fixture 'żółty klip.mp4' 'copy' '' 0
} catch { Write-Error $_; exit 1 }
exit 0
