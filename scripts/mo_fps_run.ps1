#requires -Version 7
<#
.SYNOPSIS
  MO 帧率对照：遭遇战 + 指定 GameSpeed，比较"开启/关闭图形化"的帧率。
.DESCRIPTION
  配方（2026-10-13 实测可用）：
    1) spawn.ini 以用户的遭遇战模板 spawn.ini.n36speed.bak 为底本（UTF-8 无 BOM），只改 GameSpeed。
       —— 必须保留客户端那套遭遇战模式键（UIGameMode/UIMapName/PlayerCount/Side=10...），否则 Phobos 崩。
    2) 先停游戏再写配置：游戏退出时会重写/清空 spawn.ini。
    3) 我们的开关放 RA_r.ini（Headless/SkipRender/MuteAll）。
.USAGE
  pwsh scripts/mo_fps_run.ps1 -SkipRender 0 -Headless 1 -GameSpeed 0 -Seconds 20 -Tag A
#>
param(
  [int]$SkipRender = 0,
  [int]$Headless = 1,
  [int]$HideUntilMatch = 1,
  [int]$GameSpeed = 0,
  [int]$Seconds = 20,
  [string]$Tag = '',
  [string]$Mo = 'E:\Mental Omega',
  [string]$Template = 'E:\Mental Omega\spawn.ini.n36speed.bak',
  [int]$ReadyTimeoutSec = 120,
  [switch]$KeepRunning
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

Start-ScheduledTask -TaskName 'VOLKNET-MO-Stop' | Out-Null
Start-Sleep -Seconds 8

# spawn.ini：UTF-8 字节级补丁，只改速度档
$enc = New-Object Text.UTF8Encoding($false)
$t = $enc.GetString([IO.File]::ReadAllBytes($Template))
if ($t -notmatch 'GameSpeed=') { throw ('模板里没有 GameSpeed= : ' + $Template) }
[IO.File]::WriteAllBytes((Join-Path $Mo 'spawn.ini'), $enc.GetBytes(($t -replace 'GameSpeed=\d+', ('GameSpeed=' + $GameSpeed))))

# RA_r.ini：只改我们的开关
$ra = [IO.File]::ReadAllText((Join-Path $Mo 'RA_r.ini'), [Text.Encoding]::UTF8)
$ra = $ra -replace 'SkipRender=\d+', ('SkipRender=' + $SkipRender)
$ra = $ra -replace 'Headless=\d+', ('Headless=' + $Headless)
$ra = $ra -replace 'HideUntilMatch=\d+', ('HideUntilMatch=' + $HideUntilMatch)
[IO.File]::WriteAllText((Join-Path $Mo 'RA_r.ini'), $ra, (New-Object Text.UTF8Encoding($false)))

Remove-Item (Join-Path $Mo 'yr_hook.log') -Force -ErrorAction SilentlyContinue
Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch' | Out-Null

$t0 = Get-Date; $ready = $false; $s = $null
while (((Get-Date) - $t0).TotalSeconds -lt $ReadyTimeoutSec) {
  Start-Sleep -Milliseconds 1200
  try { $s = (py -3 (Join-Path $root 'tools\yr_observe.py') --instance $Mo | ConvertFrom-Json) } catch { continue }
  if ($s -and $s.frame -gt 200) { $ready = $true; break }
}
if (-not $ready) {
  Write-Output ('[' + $Tag + '] NOT READY'); Get-Content (Join-Path $Mo 'debug\debug.log') -Tail 5
  Start-ScheduledTask -TaskName 'VOLKNET-MO-Stop' | Out-Null; return
}
$p0 = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Select-Object -First 1
$ta = Get-Date; $fa = $s.frame; $cpuA = $p0.UserModeTime
Start-Sleep -Seconds $Seconds
$s2 = (py -3 (Join-Path $root 'tools\yr_observe.py') --instance $Mo | ConvertFrom-Json)
$p1 = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Select-Object -First 1
$dt = ((Get-Date) - $ta).TotalSeconds
Write-Output ('[' + $Tag + '] SkipRender=' + $SkipRender + ' Headless=' + $Headless + ' GameSpeed=' + $GameSpeed +
              ' | frames ' + $fa + '->' + $s2.frame + ' in ' + [math]::Round($dt,1) + 's | FPS=' + [math]::Round(($s2.frame-$fa)/$dt,1) +
              ' | CPU=' + [math]::Round((($p1.UserModeTime-$cpuA)/10000000)/$dt,2) + '核 | mem=' + [math]::Round($p1.WorkingSetSize/1MB,0) + 'MB')
if (-not $KeepRunning) { Start-ScheduledTask -TaskName 'VOLKNET-MO-Stop' | Out-Null; Start-Sleep -Seconds 4 }
