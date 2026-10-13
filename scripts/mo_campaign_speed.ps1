#requires -Version 7
<#
.SYNOPSIS
  战役模式速度对照：以客户端原始战役配置为底本，测 ForceGameSpeed=-1/0..6 时战役的实际帧率。
.USAGE
  pwsh scripts/mo_campaign_speed.ps1 -ForceGameSpeed 0 -Tag 强制0档
#>
param(
  [int]$ForceGameSpeed = -1,
  [int]$SkipRender = 1,
  [int]$Headless = 1,
  [int]$WarmupSec = 45,
  [int]$Seconds = 15,
  [string]$Tag = '',
  [string]$Mo = 'E:\Mental Omega',
  [string]$BaseIni = 'E:\Mental Omega\spawn.ini.ra_r_backup_20261013_225452.bak'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

Start-ScheduledTask -TaskName 'VOLKNET-MO-Stop' | Out-Null
Start-Sleep -Seconds 8

Copy-Item $BaseIni (Join-Path $Mo 'spawn.ini') -Force

# RA_r.ini：改已有键；ForceGameSpeed 若不存在则插到 [Settings] 之后
$raPath = Join-Path $Mo 'RA_r.ini'
$lines = @([IO.File]::ReadAllLines($raPath, [Text.Encoding]::UTF8))
$keys = @{ 'SkipRender' = $SkipRender; 'Headless' = $Headless; 'MuteAll' = 1 }
foreach ($k in $keys.Keys) {
  if ($lines -match ('^' + $k + '=')) { $lines = $lines -replace ('^' + $k + '=.*$'), ($k + '=' + $keys[$k]) }
}
if ($lines -match '^ForceGameSpeed=') {
  $lines = $lines -replace '^ForceGameSpeed=.*$', ('ForceGameSpeed=' + $ForceGameSpeed)
} else {
  $out = @(); $ins = $false
  foreach ($l in $lines) { $out += $l; if (-not $ins -and $l -match '^\[Settings\]') { $out += ('ForceGameSpeed=' + $ForceGameSpeed); $ins = $true } }
  if (-not $ins) { $out = @('[Settings]', ('ForceGameSpeed=' + $ForceGameSpeed)) + $out }
  $lines = $out
}
[IO.File]::WriteAllLines($raPath, $lines, (New-Object Text.UTF8Encoding($false)))

$eff = (Select-String -Path $raPath -Pattern '^(ForceGameSpeed|SkipRender|Headless)=' | ForEach-Object { $_.Line }) -join ' '
Write-Output ('[' + $Tag + '] 配置: ' + $eff)

Remove-Item (Join-Path $Mo 'yr_hook.log') -Force -ErrorAction SilentlyContinue
Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch' | Out-Null
Start-Sleep -Seconds $WarmupSec

$obs = Join-Path $root 'tools\yr_observe.py'
$p0 = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $p0) { Write-Output ('[' + $Tag + '] 游戏未运行'); Get-Content (Join-Path $Mo 'debug\debug.log') -Tail 4; return }
$s1 = (py -3 $obs --instance $Mo | ConvertFrom-Json)
$ta = Get-Date; $fa = $s1.frame; $cpuA = $p0.UserModeTime
Start-Sleep -Seconds $Seconds
$s2 = (py -3 $obs --instance $Mo | ConvertFrom-Json)
$p1 = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1
$dt = ((Get-Date) - $ta).TotalSeconds
Write-Output ('[' + $Tag + '] ForceGameSpeed=' + $ForceGameSpeed + ' | frames ' + $fa + '->' + $s2.frame + ' in ' + [math]::Round($dt,1) + 's | FPS=' + [math]::Round(($s2.frame-$fa)/$dt,1) + ' | CPU=' + [math]::Round((($p1.UserModeTime-$cpuA)/10000000)/$dt,2) + '核 | ents=' + $s2.entity_count)
$sp = (Select-String -Path (Join-Path $Mo 'yr_hook.log') -Pattern 'speed: enforced' | Select-Object -First 1).Line
Write-Output ('   钩子日志: ' + $(if ($sp) { $sp } else { '(无 speed 强制记录)' }))
Start-ScheduledTask -TaskName 'VOLKNET-MO-Stop' | Out-Null
Start-Sleep -Seconds 4
