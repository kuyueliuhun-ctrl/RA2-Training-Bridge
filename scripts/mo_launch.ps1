#requires -Version 7
<#
.SYNOPSIS
  启动 Mental Omega 实例：我们的注入器加载 Ares + Phobos + yr_hook，游戏参数 -CD [-SPAWN]。
.USAGE
  pwsh scripts/mo_launch.ps1 -Instance mo01 [-Spawn] [-Wait]
#>
param(
  [Parameter(Mandatory)][string]$Instance = 'mo01',
  [switch]$Spawn,
  [int]$WaitSeconds = 0
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = (Resolve-Path (Join-Path $root ('.local\instances\' + $Instance))).Path
$exe = Join-Path $dir 'gamemd.exe'
$running = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe }
if ($running) { Write-Output ('already running: ' + $Instance + ' pids=' + (($running | ForEach-Object { $_.ProcessId }) -join ',')); return }
$args = '-CD'
if ($Spawn) { $args = '-CD -SPAWN' }
$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = Join-Path $root '.local\third_party\syringex\Release\Syringe.exe'
$psi.Arguments = 'gamemd.exe -i=Ares.dll -i=Phobos.dll -i=yr_hook.dll --args="' + $args + '"'
$psi.WorkingDirectory = $dir
$psi.UseShellExecute = $false
$proc = [System.Diagnostics.Process]::Start($psi)
$g = $null
for ($i = 0; $i -lt ($WaitSeconds * 2); $i++) {
  Start-Sleep -Milliseconds 500
  $g = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | Select-Object -First 1
  if ($g -and $WaitSeconds -eq 0) { break }
  if ($g -and $WaitSeconds -gt 0) { break }
}
Write-Output ($Instance + ': syringe=' + $proc.Id + ' gamemd=' + ($(if ($g) { $g.ProcessId } else { 'none' })))
