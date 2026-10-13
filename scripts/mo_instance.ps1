#requires -Version 7
<#
.SYNOPSIS
  装配/启动 Mental Omega 实例：拷我们的钩子 DLL + 生成 .inj + 写 MO 版 SPAWN.INI + 用 MO 自带 Syringe 启动。
.USAGE
  pwsh scripts/mo_instance.ps1 -Instance mo01 [-Headless 1] [-SkipRender 1] [-Launch]
#>
param(
  [Parameter(Mandatory)][string]$Instance = 'mo01',
  [string]$Scenario = 'spawnmap.ini',
  [int]$Headless = 1,
  [int]$SkipRender = 1,
  [int]$AIPlayers = 0,
  [int]$UnitCount = 6,
  [int]$Seed = 4242,
  [int]$Color = 5,
  [int]$Side = 2,
  [int]$HumanHouses = 1,
  [int]$SkipLogoLoad = 0,        # MO: Ares 自带 Ares_NoLogo，我们的补丁会让位
  [switch]$Launch
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = (Resolve-Path (Join-Path $root ('.local\instances\' + $Instance))).Path
Copy-Item (Join-Path $root 'native\yr_hook\build\yr_hook.dll') (Join-Path $dir 'yr_hook.dll') -Force
& py -3 (Join-Path $root '.local\tools\gen_inj.py') (Join-Path $root 'native\yr_hook\yr_hook.cpp') (Join-Path $dir 'yr_hook.dll.inj') | Out-Null
$ini = @(
  '; RA_r Mental Omega 实例配置（同时也被游戏当 spawn.ini 读取）'
  '[Settings]'
  ('Scenario=' + $Scenario)
  ('Color=' + $Color)
  ('Side=' + $Side)
  ('UnitCount=' + $UnitCount)
  ('AIPlayers=' + $AIPlayers)
  ('HumanHouses=' + $HumanHouses)
  ('Headless=' + $Headless)
  ('SkipRender=' + $SkipRender)
  ('Seed=' + $Seed)
  'Credits=10000'
  'GameSpeed=0'
  'SkipLoadingScreen=1'
  'MuteBeforeMatch=1'
  'HideUntilMatch=1'
  'ObsFilter=0'
  ('SkipLogoLoad=' + $SkipLogoLoad)
  'SkipIntro=0'
  'ProbeBeginProd=0'
  'ShortGame=False'
  'MCVRedeploy=True'
  'Bases=True'
  'Superweapons=True'
  'Crates=False'
  'FogOfWar=False'
  'AIDifficulty=1'
  'Name=Player'
  ''
  '[Multi1]'
  'SpawnLocations=-2'
)
# 目标文件若是硬链接，必须先删再写，绝不就地写（会改到原版 MO 安装）
$spawn = Join-Path $dir 'SPAWN.INI'
foreach ($old in @('SPAWN.INI','spawn.ini')) { $p = Join-Path $dir $old; if (Test-Path $p) { Remove-Item -LiteralPath $p -Force } }
Set-Content -Path $spawn -Value $ini -Encoding utf8NoBOM
Write-Output ('deployed ' + $Instance + ': dll=' + (Test-Path (Join-Path $dir 'yr_hook.dll')) + ' inj=' + (Test-Path (Join-Path $dir 'yr_hook.dll.inj')) + ' spawn=' + $Scenario)
if ($Launch) {
  Remove-Item (Join-Path $dir 'syringe.log') -Force -ErrorAction SilentlyContinue
  $sp = Start-Process -FilePath (Join-Path $dir 'Syringe.exe') -ArgumentList 'gamemd.exe','-CD','-LOG' -WorkingDirectory $dir -PassThru
  Write-Output ('launched pid=' + $sp.Id)
}
