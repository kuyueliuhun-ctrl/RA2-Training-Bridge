<#
.SYNOPSIS
  故障演练：三实例在跑 → 强杀其一 → 验证其余继续推进（帧号增长）→ 用管理器单独重建故障实例。
.USAGE
  pwsh scripts/fault_injection.ps1 -Victim inst02 -Others inst01,inst03
#>
param(
  [string]$Victim = 'inst02',
  [string[]]$Others = @('inst01','inst03'),
  [int]$WaitSeconds = 60,
  [string]$Log = '.local\evidence\fault_injection.log'
)
$ErrorActionPreference = 'Continue'
$Others = $Others -split ',' | Where-Object { $_ }
$root = Split-Path -Parent $PSScriptRoot
function Say($m) { $line = ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m); Write-Host $line; Add-Content -Path (Join-Path $root $Log) -Value $line }
function ExeOf($n) { Join-Path (Resolve-Path (Join-Path $root ('.local\instances\' + $n))).Path 'gamemd.exe' }
function Ours($n) { $e = ExeOf $n; Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $e } }
function Launch($n) {
  $d = (Resolve-Path (Join-Path $root ('.local\instances\' + $n))).Path
  Start-Process -FilePath (Join-Path $d 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $d -PassThru | Out-Null
}
function StateOf($n) {
  $out = (& py -3 (Join-Path $root 'tools\yr_observe.py') --instance (Join-Path $root ('.local\instances\' + $n)) 2>&1 | Out-String)
  if ($out -match '\{') { try { return ($out | ConvertFrom-Json) } catch { return $null } }
  return $null
}
function WaitInMatch($n) {
  for ($k = 0; $k -lt ($WaitSeconds * 2); $k++) {
    $s = StateOf $n
    if ($s -and $s.in_match -eq 1 -and $s.frame -gt 0) { return $s }
    Start-Sleep -Milliseconds 500
  }
  return $null
}
Say '=== fault injection start ==='
foreach ($n in (@($Victim) + $Others)) { if (-not (Ours $n)) { Launch $n; Say ('launched ' + $n) } }
$before = @{}
foreach ($n in (@($Victim) + $Others)) {
  $s = WaitInMatch $n
  $before[$n] = $s
  if ($s) { Say ('up ' + $n + ': in_match=' + $s.in_match + ' frame=' + $s.frame + ' match_id=' + $s.match_id) }
  else { Say ('up ' + $n + ': NOT IN MATCH within ' + $WaitSeconds + 's') }
}
Say ('--- killing victim ' + $Victim + ' (path-verified) ---')
foreach ($p in (Ours $Victim)) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
Start-Sleep -Seconds 20
$alive = 0
foreach ($n in $Others) {
  $s = StateOf $n
  $adv = $null -ne $s -and $s.frame -gt $before[$n].frame
  if ($adv) { $alive++ }
  Say ('after-kill ' + $n + ': frame=' + $s.frame + ' (was ' + $before[$n].frame + ') advancing=' + $adv)
}
$v = Ours $Victim; Say ('victim ' + $Victim + ' processes=' + (($v | Measure-Object).Count))
Say '--- rebuild victim via instance_manager ---'
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_manager.ps1') -Action rebuild -Instance $Victim | ForEach-Object { Say $_ }
$s2 = StateOf $Victim; Say ('rebuilt ' + $Victim + ': in_match=' + $s2.in_match + ' frame=' + $s2.frame + ' match_id=' + $s2.match_id + ' (old ' + $before[$Victim].match_id + ')')
Say '=== fault injection done ==='
