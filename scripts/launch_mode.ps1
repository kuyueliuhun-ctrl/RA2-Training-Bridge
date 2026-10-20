<#
.SYNOPSIS
  一键切换 RA_r 实例的显示模式：图形化（窗口 + 渲染）或 headless（无窗口 + 跳过绘制）。

.DESCRIPTION
  切换会重启目标实例（Headless / NoWindow / SkipRender 都是启动期配置，不能在不重启的情况下可靠切换）。
  只停止 ExecutablePath 等于目标实例 gamemd.exe 的进程；若还有其他 gamemd 在跑，会拒绝启动，避免 AutoPlayMutex 卡死。
  部署完成后用 Syringe 启动，并等待 obs 的 in_match=1。

.USAGE
  pwsh scripts/launch_mode.ps1 -Mode graphical
  pwsh scripts/launch_mode.ps1 -Mode headless -InstanceDir .local\instances\inst09
#>
[CmdletBinding()]
param(
  [ValidateSet('graphical', 'headless')]
  [string]$Mode = 'graphical',
  [string]$InstanceDir = '.local\instances\inst09',
  [string]$Scenario = 'Barrel.mmx',
  [int]$Seed = 4242,
  [int]$UnitCount = 6,
  [int]$AIPlayers = 0,
  [int]$HumanHouses = 1,
  [int]$GameSpeed = 2,
  [int]$ObsFilter = 1,
  [int]$WaitSeconds = 90,
  [int]$Attempts = 2
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$inst = (Resolve-Path -LiteralPath (Join-Path $repo $InstanceDir)).Path
$exe = Join-Path $inst 'gamemd.exe'
$deploy = Join-Path $repo 'scripts\instance_deploy.ps1'
$log = Join-Path $inst 'yr_hook.log'

if (-not (Test-Path $exe)) { throw "找不到实例 exe: $exe" }

# 1) 只停目标实例；若还有其他 gamemd，拒绝启动（AutoPlayMutex 会互相卡住）。
$running = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue
$target = @($running | Where-Object { $_.ExecutablePath -eq $exe })
foreach ($p in $target) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
for ($i = 0; $i -lt 15; $i++) {
  Start-Sleep -Seconds 1
  $still = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue |
            Where-Object { $_.ExecutablePath -eq $exe }
  if (-not $still) { break }
}
$others = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue |
          Where-Object { $_.ExecutablePath -ne $exe }
if ($others) {
  $others | Select-Object ProcessId, ExecutablePath | Format-Table -AutoSize | Out-String | Write-Host
  throw '还有其他 gamemd 在运行；先关闭它们，避免 AutoPlayMutex 卡死。'
}
# 给 DLL 解锁留时间
Start-Sleep -Seconds 2

# 2) 按模式部署。显示/绘制/窗口都是启动期配置，切换必须重新部署 + 重启。
$headless = if ($Mode -eq 'headless') { 1 } else { 0 }
$argsList = @(
  '-NoProfile', '-File', $deploy,
  '-InstanceDir', $inst,
  '-Color', '7', '-Side', '2',
  '-Scenario', $Scenario,
  '-AIPlayers', "$AIPlayers",
  '-HumanHouses', "$HumanHouses",
  '-UnitCount', "$UnitCount",
  '-Seed', "$Seed",
  '-GameSpeed', "$GameSpeed",
  '-ObsFilter', "$ObsFilter",
  '-SkipLoadingScreen', '1',
  '-SkipLogoLoad', '1',
  '-SkipIntro', '1',
  '-MuteAll', '1'
)
if ($Mode -eq 'graphical') {
  # 图形化：窗口可见、正常绘制；MuteAll 保持静音，避免测试时突然出声。
  $argsList += @('-Headless', '0', '-SkipRender', '0', '-NoWindow', '0', '-NoSound', '0', '-HideUntilMatch', '0')
} else {
  $argsList += @('-Headless', '1', '-SkipRender', '1', '-NoWindow', '1', '-NoSound', '1', '-HideUntilMatch', '1')
}
& pwsh @argsList | Out-Null

Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue

# 3) Syringe 启动 + 等进局。
$syringe = Join-Path $inst 'Syringe.exe'
if (-not (Test-Path $syringe)) { throw "找不到 Syringe: $syringe" }
$snap = $null
$sp = $null
$game = $null
if ($Attempts -lt 1) { $Attempts = 1 }
for ($attempt = 1; $attempt -le $Attempts; $attempt++) {
  if ($attempt -gt 1) {
    Write-Warning ("第 {0} 次启动未进局，重启目标实例后重试" -f ($attempt - 1))
    Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue |
      Where-Object { $_.ExecutablePath -eq $exe } |
      ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 3
  }
  $sp = Start-Process -FilePath $syringe -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
  Write-Host ("mode={0} attempt={1} syringe_pid={2}" -f $Mode, $attempt, $sp.Id)
  $deadline = (Get-Date).AddSeconds($WaitSeconds)
  while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 1
    try {
      $j = (py -3 (Join-Path $repo 'tools\yr_observe.py') --instance $inst 2>$null) | ConvertFrom-Json
      if ($j.in_match -eq 1 -and $j.frame -gt 0) { $snap = $j; break }
    } catch {}
  }
  if ($snap) { break }
}
$game = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.ExecutablePath -eq $exe } | Select-Object -First 1
if (-not $snap) {
  throw ("{0} 模式启动后未在 {1}s 内 in_match（gamemd={2}）" -f $Mode, $WaitSeconds, ($game.ProcessId))
}

$dll = Join-Path $inst 'yr_hook.dll'
[pscustomobject]@{
  Mode = $Mode
  Instance = $inst
  SyringePid = $sp.Id
  GamePid = $game.ProcessId
  Frame = $snap.frame
  MatchId = $snap.match_id
  DllHash = (Get-FileHash -Algorithm SHA256 $dll).Hash
} | Format-List
