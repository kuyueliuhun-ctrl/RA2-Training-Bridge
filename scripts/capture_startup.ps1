#requires -Version 7
param([string]$Instance = 'inst09', [int]$Seconds = 26)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$inst = (Resolve-Path (Join-Path $root ('.local\instances\' + $Instance))).Path
$exe = Join-Path $inst 'gamemd.exe'
$outDir = Join-Path $root '.local\evidence\loading'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
# 可见窗口、保留绘制、不关音频：复现用户看到的启动过程
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 7 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 0 -SkipRender 0 -Seed 4242 -SkipLogoLoad 1 | Out-Null
$sp = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
$t0 = Get-Date
foreach ($t in 1,2,3,4,5,6,8,10,12,15,18,22,25) {
  $wait = $t - ((Get-Date) - $t0).TotalSeconds
  if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
  $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | Select-Object -First 1
  if (-not $g) { Write-Output ('t=' + $t + 's: no process'); continue }
  $png = Join-Path $outDir ('t' + $t + '.png')
  & pwsh -NoProfile -File (Join-Path $root 'tools\capture_window.ps1') -TargetPid $g.ProcessId -Out $png 2>&1 | ForEach-Object { if ($_ -match 'Exception|throw|no main window') { Write-Output ('   capture error: ' + $_) } }
  $vis = (& pwsh -NoProfile -File (Join-Path $root 'tools\window_state.ps1') -TargetPid $g.ProcessId 2>&1 | Out-String).Trim()
  if (Test-Path $png) { Write-Output ('t=' + $t + 's: ' + (Get-Item $png).Length + ' bytes | ' + $vis) } else { Write-Output ('t=' + $t + 's: capture failed | ' + $vis) }
}
Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
if (-not $sp.HasExited) { Stop-Process -Id $sp.Id -Force -ErrorAction SilentlyContinue }
Write-Output 'done'
