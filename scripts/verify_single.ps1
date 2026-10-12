<#
.SYNOPSIS
  单实例验证：启动"一个"实例，检查（1）无开屏动画（2）固定种子是否真正钉住（3）进局与命令通路。
.DESCRIPTION
  用户约定：不做并发多开。脚本会先检测机器上是否已有 gamemd 在跑（例如用户自己的游戏），
  若有则直接退出不启动——因为 AutoPlayMutex 会把新实例卡在启动阶段。
.USAGE
  pwsh scripts/verify_single.ps1 -InstanceDir .local/instances/inst09 [-SkipRender 1] [-Seed 4242]
#>
[CmdletBinding()]
param(
  [string]$InstanceDir = '.local\instances\inst09',
  [int]$SkipRender = 1,
  [int]$Seed = 4242,
  [int]$WaitSeconds = 30
)
$ErrorActionPreference = 'Continue'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Push-Location $repo

$busy = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue
if ($busy) {
  Write-Host '检测到已有 gamemd 在运行（可能是用户自己的游戏）——为避免 AutoPlayMutex 卡住新实例，本次不启动。'
  $busy | Select-Object ProcessId, ExecutablePath | Format-Table -AutoSize | Out-String | Write-Host
  Pop-Location; return
}

$inst = (Resolve-Path -LiteralPath $InstanceDir).Path
$exe = Join-Path $inst "gamemd.exe"
Copy-Item "native\yr_hook\build\yr_hook.dll" (Join-Path $inst "yr_hook.dll") -Force
& "$repo\scripts\instance_deploy.ps1" -InstanceDir $inst -Color 7 -Side 2 -Scenario "Barrel.mmx" -AIPlayers 0 -HumanHouses 1 -UnitCount 10 -Headless 1 -SkipRender $SkipRender -Seed $Seed | Out-Null
Remove-Item (Join-Path $inst "yr_hook.log") -ErrorAction SilentlyContinue

$p = Start-Process -FilePath (Join-Path $inst "Syringe.exe") -ArgumentList "gamemd.exe","-i=yr_hook.dll","--handshakes","--detach" -WorkingDirectory $inst -PassThru
Start-Sleep -Seconds 3
Write-Host "--- t=3s：抓窗口（此时若有开场动画会拍到影片）---"
$g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Where-Object { $_.ExecutablePath -eq $exe }
if ($g) { pwsh -NoProfile -File tools\capture_window.ps1 -TargetPid $g.ProcessId -Out ".local\evidence\single_t3.png" 2>&1 | Select-Object -First 3 | Write-Host }
Start-Sleep -Seconds 8
Write-Host "--- t=11s ---"
$g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Where-Object { $_.ExecutablePath -eq $exe }
if ($g) { pwsh -NoProfile -File tools\capture_window.ps1 -TargetPid $g.ProcessId -Out ".local\evidence\single_t11.png" 2>&1 | Select-Object -First 3 | Write-Host }

for ($i = 0; $i -lt $WaitSeconds; $i += 3) {
  Start-Sleep -Seconds 3
  $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Where-Object { $_.ExecutablePath -eq $exe }
  if (-not $g) { break }
  $j = (py -3 tools\yr_observe.py --instance $inst) | ConvertFrom-Json
  if ($j.in_match -eq 1 -and $j.frame -gt 0) {
    Write-Host ("--- 进局：frame={0} seed={1} match_id={2} ents={3} ---" -f $j.frame, $j.seed, $j.match_id, $j.entity_count)
    $ent = (py -3 tools\yr_observe.py --instance $inst --entities --limit 5) | ConvertFrom-Json
    Write-Host ("    实体: " + (($ent.entities | ForEach-Object { "{0}:h{1}:({2},{3})" -f $_.id, $_.house, [int]($_.x/256), [int]($_.y/256) }) -join "  "))
    break
  }
}

Write-Host "--- 日志关键行 ---"
Get-Content (Join-Path $inst "yr_hook.log") -ErrorAction SilentlyContinue | Select-String -Pattern "seed:|render-stub|headless:|StartGame finished" | ForEach-Object { Write-Host ("    " + $_.Line) }
if ($g) { Stop-Process -Id $g.ProcessId -Force -ErrorAction SilentlyContinue }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Write-Host "--- 完成（实例已停止）---"
Pop-Location
