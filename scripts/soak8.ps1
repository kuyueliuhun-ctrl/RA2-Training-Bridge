<#
.SYNOPSIS
  八实例稳定性驻留：错峰启动 → 周期采样（帧号/match_id/内存）→ 结束时按路径清理。
.USAGE
  pwsh scripts/soak8.ps1 -Minutes 20 -StaggerSeconds 10
#>
[CmdletBinding()]
param(
  [int]$Minutes = 20,
  [int]$StaggerSeconds = 10,
  [string]$Log = '.local\evidence\soak8.log',
  [string[]]$Names = @('inst01','inst02','inst03','inst04','inst05','inst06','inst07','inst08'),
  [switch]$CommandProbe = $true
)
$ErrorActionPreference = 'Continue'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Push-Location $repo
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Log) | Out-Null

function Say([string]$m) {
  $line = ('[{0}] {1}' -f (Get-Date).ToString('HH:mm:ss'), $m)
  Write-Host $line
  Add-Content -Path $Log -Value $line -Encoding UTF8
}

function Stop-Ours {
  foreach ($n in $Names) {
    $d = (Resolve-Path ('.local\instances\' + $n)).Path
    $exe = Join-Path $d 'gamemd.exe'
    $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe }
    foreach ($p in $g) {
      $proc = Get-Process -Id $p.ProcessId -ErrorAction SilentlyContinue
      if ($proc -and $proc.Path -eq $exe) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
    }
  }
  Get-CimInstance Win32_Process -Filter "Name='Syringe.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -like '*instances*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}

Say (("=== soak start: " + $Names.Count) + " instances, " + $Minutes + " minutes ===")
Stop-Ours
$syringes = @()
foreach ($n in $Names) {
  $d = (Resolve-Path ('.local\instances\' + $n)).Path
  $sp = Start-Process -FilePath (Join-Path $d 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $d -PassThru
  $syringes += $sp
  Say ("launched " + $n + " (syringe pid=" + $sp.Id + ")")
  Start-Sleep -Seconds $StaggerSeconds
}

$deadline = (Get-Date).AddMinutes($Minutes)
$round = 0
while ((Get-Date) -lt $deadline) {
  Start-Sleep -Seconds 60
  $alive = 0; $inmatch = 0; $ws = 0; $frames = @(); $matches = @()
  foreach ($n in $Names) {
    $d = (Resolve-Path ('.local\instances\' + $n)).Path
    $exe = Join-Path $d 'gamemd.exe'
    $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | Select-Object -First 1
    if (-not $g) { continue }
    $alive++
    $p = Get-Process -Id $g.ProcessId -ErrorAction SilentlyContinue
    if ($p) { $ws += [math]::Round($p.WorkingSet64 / 1MB, 0) }
    $j = (py -3 tools\yr_observe.py --instance ('.local\instances\' + $n)) | ConvertFrom-Json
    if ($j.frame -gt 0) { $inmatch++; $frames += $j.frame; $matches += $j.match_id }
  }
  $distinct = ($matches | Sort-Object -Unique).Count
  $fmin = ($frames | Measure-Object -Minimum).Minimum
  $fmax = ($frames | Measure-Object -Maximum).Maximum
  Say (("alive=" + $alive + "/" + $Names.Count) + " inmatch=" + $inmatch + " distinct_matches=" + $distinct + " ws_total_MB=" + $ws + " frames=" + $fmin + ".." + $fmax)
  $round++
  if ($CommandProbe -and ($round % 5) -eq 0) {
    # 命令隔离探针：逐实例暂停->下令->按步->验证位移->恢复（每 5 轮一次）
    foreach ($n in $Names) {
      $d = (Resolve-Path ('.local\instances\' + $n)).Path
      $exe = Join-Path $d 'gamemd.exe'
      $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | Select-Object -First 1
      if (-not $g) { continue }
      $out = (& py -3 '.local\tools\soak_cmd.py' ('.local\instances\' + $n) 2>&1 | Out-String).Trim()
      Say ('cmd-probe ' + $n + ': ' + $out)
    }
  }
}

Say "=== soak end, cleaning up ==="
Stop-Ours
Say "cleaned"
Pop-Location
