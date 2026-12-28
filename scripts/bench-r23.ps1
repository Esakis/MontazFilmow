param(
    [Parameter(Mandatory=$true)][ValidateSet('1080p60','4k30')][string]$Size,
    [Parameter(Mandatory=$true)][ValidateSet('original','proxy')][string]$Mode,
    [Parameter(Mandatory=$true)][ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Label,
    [ValidateSet('normal','seek-only','pixels')][string]$Diagnostic = 'normal',
    [switch]$QueueDiagnostics
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$runId = if ($Size -eq '1080p60') { '0551d991-174e-47b8-9a70-95e71ad64cee' } else { '527ace64-c7ba-48bf-a10c-d6a78cadffde' }
$run = Join-Path $root "build/test-output/bench/$runId"
$source = Join-Path $run "$Size-0.mp4"
$expected = (Get-Content -LiteralPath "$source.sha256" -Raw).Trim().ToLowerInvariant()
$actual = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actual -ne $expected) { throw "SHA256 mismatch for synthetic input: $source" }
$guid = [guid]::NewGuid().ToString()
$trial = Join-Path $run $guid
$evidence = Join-Path $root 'build/evidence'
New-Item -ItemType Directory -Path $trial, $evidence -Force | Out-Null
$prefix = Join-Path $evidence "R23-$Label-$guid"
$cfg = Import-PowerShellDataFile (Join-Path $root 'local.paths.psd1')
$qt = $cfg.QtRoot
$ff = $cfg.FFmpegRoot
if (-not [IO.Path]::IsPathRooted($qt)) { $qt = Join-Path $root $qt }
if (-not [IO.Path]::IsPathRooted($ff)) { $ff = Join-Path $root $ff }
$oldPath = $env:PATH
$oldDiag = $env:MONTAZ_QUEUE_DIAGNOSTICS
try {
    $env:PATH = "$(Join-Path $qt 'bin');$(Join-Path $ff 'bin');$oldPath"
    if ($QueueDiagnostics) { $env:MONTAZ_QUEUE_DIAGNOSTICS = '1' } else { Remove-Item Env:MONTAZ_QUEUE_DIAGNOSTICS -ErrorAction SilentlyContinue }
    $exe = Join-Path $root 'build/release/bench_long_preview.exe'
    $benchArgs = @(('"' + $run + '"'), $Size, ('"' + $trial + '"'), $Mode)
    if ($Diagnostic -ne 'normal') { $benchArgs += $Diagnostic }
    @("source=$source", "sha256=$actual", "trial=$trial", "size=$Size", "mode=$Mode", "diagnostic=$Diagnostic", "queue_diagnostics=$QueueDiagnostics", 'status=running') |
        Set-Content -LiteralPath "$prefix-result.txt" -Encoding UTF8
    Write-Output "running trial=$trial evidence=$prefix-result.txt"
    $process = Start-Process -FilePath $exe -ArgumentList $benchArgs -WorkingDirectory $root -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput "$prefix-stdout.txt" -RedirectStandardError "$prefix-stderr.txt"
    @('status=finished', "exit_code=$($process.ExitCode)") | Add-Content -LiteralPath "$prefix-result.txt" -Encoding UTF8
    Get-Content -LiteralPath "$prefix-result.txt"
    exit $process.ExitCode
} finally {
    $env:PATH = $oldPath
    if ($null -eq $oldDiag) { Remove-Item Env:MONTAZ_QUEUE_DIAGNOSTICS -ErrorAction SilentlyContinue } else { $env:MONTAZ_QUEUE_DIAGNOSTICS = $oldDiag }
}
