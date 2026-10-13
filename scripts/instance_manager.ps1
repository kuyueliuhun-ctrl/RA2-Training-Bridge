<#
.SYNOPSIS
  实例管理器：状态总览 / 单独重建 / 单独停止（全部按实例目录校验，绝不按进程名）。
.USAGE
  pwsh scripts/instance_manager.ps1 -Action status
  pwsh scripts/instance_manager.ps1 -Action rebuild -Instance inst05
#>
param(
  [ValidateSet('status','rebuild','stop','start','play')][string]$Action = 'status',
  [string]$Instance = '',
  [string[]]$Names = @('inst01','inst02','inst03','inst04','inst05','inst06','inst07','inst08'),
  [int]$SettleSeconds = 16
)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
function ExeOf($n) { return (Join-Path (Resolve-Path (Join-Path $root ('.local\instances\' + $n))).Path 'gamemd.exe') }
function Ours($n) { $e = ExeOf $n; return Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $e } }
function StopOne($n) { foreach ($p in (Ours $n)) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue } }
function StartOne($n) {
  $d = (Resolve-Path (Join-Path $root ('.local\instances\' + $n))).Path
  Start-Process -FilePath (Join-Path $d 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $d -PassThru | Out-Null
}
function StateOf($n) {
  $out = (& py -3 (Join-Path $root 'tools\yr_observe.py') --instance (Join-Path $root ('.local\instances\' + $n)) 2>&1 | Out-String)
  if ($out -match '\{') { try { return ($out | ConvertFrom-Json) } catch { return $null } }
  return $null
}

switch ($Action) {
  'status' {
    foreach ($n in $Names) {
      $p = Ours $n
      $s = $null
      if ($p) { $s = StateOf $n }
      if (-not $p) { Write-Output ('{0}: DOWN' -f $n) }
      elseif ($s) { Write-Output ('{0}: UP pid={1} in_match={2} frame={3} match_id={4} defeated={5} ents={6}' -f $n, $p.ProcessId, $s.in_match, $s.frame, $s.match_id, $s.defeated, $s.entity_count) }
      else { Write-Output ('{0}: UP pid={1} (no obs yet)' -f $n, $p.ProcessId) }
    }
  }
  'stop' { StopOne $Instance; Write-Output ('stopped ' + $Instance) }
  'start' { StartOne $Instance; Write-Output ('started ' + $Instance) }
  'play' {
    # 可见窗口 + 开启绘制 + 一个 AI 对手：给人玩的一局（启动阶段无载入画面、无声音）
    & pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir (Join-Path $root ('.local\instances\' + $Instance)) -Color 5 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 1 -AIDifficulty 1 -HumanHouses 1 -UnitCount 6 -Headless 0 -SkipRender 0 -Seed 0 -SkipLogoLoad 1 | Out-Null
    StartOne $Instance
    Write-Output ('playing ' + $Instance + ' (visible window, render on, 1 AI)')
  }
  'rebuild' {
    StopOne $Instance
    Start-Sleep -Seconds 2
    & pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir (Join-Path $root ('.local\instances\' + $Instance)) -AIPlayers 0 -HumanHouses 1 -UnitCount 6 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 | Out-Null
    StartOne $Instance
    $s = $null
    for ($k = 0; $k -lt ($SettleSeconds * 2); $k++) { Start-Sleep -Milliseconds 500; $s = StateOf $Instance; if ($s -and $s.in_match -eq 1 -and $s.frame -gt 0) { break } }
    if ($s) { Write-Output ('rebuilt {0}: in_match={1} frame={2} match_id={3}' -f $Instance, $s.in_match, $s.frame, $s.match_id) } else { Write-Output ('rebuilt ' + $Instance + ': no obs') }
  }
}
