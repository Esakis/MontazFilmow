$ErrorActionPreference = 'Stop'
$root = (Get-Location).Path
$run = Join-Path $root ('build/test-output/r27-fixtures/' + [guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $run | Out-Null
$ffmpeg = Join-Path $root 'deps/ffmpeg/bin/ffmpeg.exe'
foreach ($transfer in @('smpte2084', 'arib-std-b67')) {
    $transferCode = if ($transfer -eq "smpte2084") { 16 } else { 18 }
    $file = Join-Path $run ($transfer + '.mp4')
    $filter = "nullsrc=s=1024x256:r=30:d=2,format=yuv420p10le,geq=lum='if(lt(Y,192),64+876*X/1023,if(lt(X,256),250,if(lt(X,512),500,if(lt(X,768),700,850))))':cb='if(lt(Y,96),512,if(lt(X,128),300,if(lt(X,256),700,512)))':cr='if(lt(Y,96),512,if(lt(X,128),700,if(lt(X,256),300,512)))'"
    & $ffmpeg -hide_banner -loglevel error -f lavfi -i $filter -f lavfi -i 'sine=frequency=440:sample_rate=48000:duration=2' -t 2 -c:v libx265 -preset ultrafast -x265-params "lossless=1:pools=1:frame-threads=1:log-level=error:colorprim=bt2020:transfer=${transferCode}:colormatrix=bt2020nc" -pix_fmt yuv420p10le -color_primaries bt2020 -color_trc $transfer -colorspace bt2020nc -color_range tv -tag:v hvc1 -c:a aac -ac 2 -y $file
    if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed $transfer" }
    & (Join-Path $root 'deps/ffmpeg/bin/ffprobe.exe') -v error -show_streams -of json $file | Set-Content -Encoding UTF8 (Join-Path $run ($transfer + '-probe.json'))
    if ($LASTEXITCODE -ne 0) { throw "ffprobe failed $transfer" }
    Get-FileHash -Algorithm SHA256 $file | Format-List | Out-File (Join-Path $run ($transfer + '-sha256.txt')) -Encoding UTF8
}
Write-Output $run
