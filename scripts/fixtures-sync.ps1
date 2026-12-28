#requires -Version 5.1
param(
    [Parameter(Mandatory = $true)][string]$OutputDirectory,
    [string]$FFmpeg = (Join-Path (Split-Path -Parent $PSScriptRoot) 'deps\ffmpeg\bin\ffmpeg.exe')
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $FFmpeg -PathType Leaf)) { throw "Brak FFmpeg: $FFmpeg" }
$directory = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $directory) { throw "Katalog już istnieje: $directory" }
$parent = Split-Path -Parent $directory
if (-not (Test-Path -LiteralPath $parent -PathType Container)) { throw "Brak katalogu nadrzędnego: $parent" }
New-Item -ItemType Directory -Path $directory -ErrorAction Stop | Out-Null

# Czasy znaczników są wspólne dla obrazu i audio; CFR używa dokładnych PTS klatek 15 i 105.
# 60 Hz jako źródło VFR zapewnia po odrzuceniu klatek próbkowanie błysków.
$audioVfr = "aevalsrc=if(gte(t\,0.4)*lt(t\,0.5)+gte(t\,3.5)*lt(t\,3.6)\,0.7*sin(2*PI*1000*t)\,0):s=48000:d=4"
$audioFractional = "aevalsrc=if(gte(t\,0.5005)*lt(t\,0.6006)+gte(t\,3.5035)*lt(t\,3.6036)\,0.7*sin(2*PI*1000*t)\,0):s=48000:d=4"
$flash = "drawbox=x=0:y=0:w=iw:h=ih:color=white:t=fill:enable='between(t,0.4,0.5)+between(t,3.5,3.6)'"
foreach ($variant in @('fractional', 'vfr')) {
    $rate = if ($variant -eq 'fractional') { '30000/1001' } else { '60' }
    $filter = if ($variant -eq 'fractional') { "drawbox=x=0:y=0:w=iw:h=ih:color=white:t=fill:enable='between(n,15,17)+between(n,105,107)'" } else { "$flash,select='not(mod(n,3))+not(mod(n,5))'" }
    $audio = if ($variant -eq 'fractional') { $audioFractional } else { $audioVfr }
    $output = Join-Path $directory ($variant + '.mp4')
    & $FFmpeg -hide_banner -loglevel error -nostdin -n -f lavfi -i "color=c=black:s=160x90:r=$rate`:d=4" -f lavfi -i $audio -vf $filter -fps_mode vfr -c:v libx264 -pix_fmt yuv420p -c:a aac -ac 2 -ar 48000 -t 4 $output
    if ($LASTEXITCODE -ne 0) { throw "Generowanie $variant zakończone kodem $LASTEXITCODE; zachowano $directory" }
}

