<#
.SYNOPSIS
  把一个实例目录装配成“可直进场景”的运行目录：SyringeEx + yr_hook.dll + 地图 + SPAWN.INI。
.USAGE
  pwsh scripts/instance_deploy.ps1 -InstanceDir .local/instances/inst01 [-Color 5] [-Side 0] [-Scenario spawnmap.ini]
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$InstanceDir,
  [int]$Color = 5,
  [int]$Side = 0,
  [string]$Scenario = 'Barrel.mmx',
  [int]$UnitCount = 10,
  [int]$AIPlayers = 1,
  [int]$AIDifficulty = 0,
  [int]$HumanHouses = 1,
  [int]$Headless = 0,
  [int]$SkipRender = 0,
  [int]$Seed = 0,
  [int]$SkipIntro = 0,
  [int]$SkipLogoLoad = 0,
  [int]$ProbeBeginProd = 0,
  [int]$ShortGame = -1,      # -1 = 保留模板值；0/1 = 覆盖（1 = 拆掉建造厂即结束）
  [int]$ObsFilter = -1,      # -1 = 保留模板值；1 = 观测只给本机玩家可见信息（训练默认口径）
  [int]$SkipLoadingScreen = -1,  # -1 = 保留模板值；1 = 不绘制遭遇战载入画面
  [int]$MuteBeforeMatch = -1,    # -1 = 保留模板值；1 = 进局前静音（进局自动恢复）
  [int]$HideUntilMatch = -1,     # -1 = 保留模板值；1 = 进局前隐藏窗口（进局显示）
  [int]$NoWindow = -1,           # -1 = 跟随 Headless；1 = 窗口**任何时刻都不出现**（导入表补丁，无闪窗）
  [int]$NoSound = -1,            # -1 = 跟随 Headless；1 = 全程无声（Bink 音轨 + 声卡设备 + 引擎总开关 + [Audio] 置 0）
  [int]$MuteAll = -1,            # -1 = 保留模板值；1 = 引擎两个音频总开关一直为 0（不恢复）
  [int]$ForceGameSpeed = -1,     # -1 = 关；0..6 = 每帧把 GameOptionsClass::GameSpeed 钉在该档（战役模式钉档用这个）
  [int]$GameSpeed = -1,          # -1 = 保留模板值；0..6 = 开局写入的 GameSpeed（0 最快）
  [int]$PauseEngineMode = -1,    # -1 = 保留模板值；1 = 控制通道 paused=1 用引擎真实暂停（0x684060/0x684180）
  [int]$PauseTest = -1,          # -1 = 保留模板值；>0 = 自测 N 次引擎暂停/取消暂停（耗时写 yr_hook.log）
  [int]$PauseTestHoldMs = -1,    # -1 = 保留模板值；自测每次暂停保持的墙钟毫秒
  [int]$SwFireTest = -1,         # -1 = 保留模板值；1 = 进局后跑一次超级武器实测（本玩家超武清单 + 迷雾格/可见格 ClickFire 对照）
  [int]$SwFireTestFrame = -1,    # -1 = 保留模板值；超武实测触发帧（进局后 framesRan）
  [int]$ObsMaxEntities = -1,     # -1 = 保留模板值；观测实体表写入上限（200..16384，v5）
  [int]$ObsTerrain = -1,         # -1 = 保留模板值；地形区开关（0/1，v6）
  [int]$ObsTerrainPeriod = -1,   # -1 = 保留模板值；地形扫描周期（帧，v6）
  [int]$MatchDetect = -1,        # -1 = 保留模板值；局身份检测（1 = 开 / 0 = 关 / 2 = 诊断）
  [int]$Obs = -1,                # -1 = 保留模板值；0 = 不建主观测段，只写极小存活段（R5）
  [int]$BuildScan = -1,          # -1 = 保留模板值；0 = 关闭 canbuild 建造可用性查询（v9）
  [int]$ProducePrecheck = -1,    # -1 = 保留模板值；1 = produce 前做 CanBuild 前置查询（实测会让 produce 崩，默认 0）
  [int]$BuildScanPerFrame = -1,  # -1 = 保留模板值；每帧评估多少类型（1..1024）
  [switch]$KeepMovies,
  [string]$MapSource = 'E:\Mental Omega\spawnmap.ini',
  [string]$SpawnTemplate = 'configs\spawn.default.ini',
  [string]$SyringeExe = '.local\third_party\syringex\Release\Syringe.exe',
  [string]$HookDll = 'native\yr_hook\build\yr_hook.dll'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$dir = (Resolve-Path -LiteralPath $InstanceDir).Path

foreach ($p in @($SyringeExe, $HookDll)) {
  $full = Join-Path $repo $p
  if (-not (Test-Path $full)) { throw "缺少 $p（先构建：pwsh native/yr_hook/build.ps1；SyringeEx 见 docs/architecture.md）" }
}
Copy-Item (Join-Path $repo $SyringeExe) (Join-Path $dir 'Syringe.exe') -Force
Copy-Item (Join-Path $repo $HookDll) (Join-Path $dir 'yr_hook.dll') -Force

# 地图：本地文件（SPAWN.INI 里的 Scenario 名必须与落地文件名一致）
if ($MapSource -and (Test-Path $MapSource)) {
  if ($Scenario -notmatch '\.') { Copy-Item $MapSource (Join-Path $dir $Scenario) -Force }
}

# 影片/开场动画：与 CnCNet 参考安装同样处理——把影片包换成 0 字节文件。
# 注意：实例里的这些文件是硬链接，必须先 Remove-Item 断开链接再新建空文件，绝不能就地写入（会改到基准/原版）。
if (-not $KeepMovies) {
  foreach ($m in 'movies01.mix','movies02.mix','movmd03.mix') {
    $f = Join-Path $dir $m
    if (Test-Path $f) {
      Remove-Item -LiteralPath $f -Force
      New-Item -ItemType File -Path $f | Out-Null
    }
  }
}

# SPAWN.INI：模板 + 本实例覆盖
# NoWindow/NoSound 缺省跟随 Headless（训练实例默认既无窗口也无声音）
$effNoWindow = if ($NoWindow -ge 0) { $NoWindow } else { $Headless }
$effNoSound  = if ($NoSound  -ge 0) { $NoSound  } else { $Headless }
$tpl = Get-Content (Join-Path $repo $SpawnTemplate) -Encoding UTF8
$out = foreach ($line in $tpl) {
  if ($line -match '^\s*Scenario\s*=') { 'Scenario=' + $Scenario }
  elseif ($line -match '^\s*Color\s*=') { 'Color=' + $Color }
  elseif ($line -match '^\s*Side\s*=')  { 'Side=' + $Side }
  elseif ($line -match '^\s*UnitCount\s*=') { 'UnitCount=' + $UnitCount }
  elseif ($line -match '^\s*AIPlayers\s*=') { 'AIPlayers=' + $AIPlayers }
  elseif ($line -match '^\s*AIDifficulty\s*=') { 'AIDifficulty=' + $AIDifficulty }
  elseif ($line -match '^\s*HumanHouses\s*=') { 'HumanHouses=' + $HumanHouses }
  elseif ($line -match '^\s*Headless\s*=') { 'Headless=' + $Headless }
  elseif ($line -match '^\s*SkipRender\s*=') { 'SkipRender=' + $SkipRender }
  elseif ($line -match '^\s*Seed\s*=') { 'Seed=' + $Seed }
  elseif ($line -match '^\s*SkipIntro\s*=') { 'SkipIntro=' + $SkipIntro }
  elseif ($line -match '^\s*SkipLogoLoad\s*=') { 'SkipLogoLoad=' + $SkipLogoLoad }
  elseif ($line -match '^\s*ProbeBeginProd\s*=') { 'ProbeBeginProd=' + $ProbeBeginProd }
  elseif ($ShortGame -ge 0 -and $line -match '^\s*ShortGame\s*=') { 'ShortGame=' + $ShortGame }
  elseif ($ObsFilter -ge 0 -and $line -match '^\s*ObsFilter\s*=') { 'ObsFilter=' + $ObsFilter }
  elseif ($SkipLoadingScreen -ge 0 -and $line -match '^\s*SkipLoadingScreen\s*=') { 'SkipLoadingScreen=' + $SkipLoadingScreen }
  elseif ($MuteBeforeMatch -ge 0 -and $line -match '^\s*MuteBeforeMatch\s*=') { 'MuteBeforeMatch=' + $MuteBeforeMatch }
  elseif ($HideUntilMatch -ge 0 -and $line -match '^\s*HideUntilMatch\s*=') { 'HideUntilMatch=' + $HideUntilMatch }
  elseif ($line -match '^\s*NoWindow\s*=') { 'NoWindow=' + $effNoWindow }
  elseif ($line -match '^\s*NoSound\s*=')  { 'NoSound=' + $effNoSound }
  elseif ($MuteAll -ge 0 -and $line -match '^\s*MuteAll\s*=') { 'MuteAll=' + $MuteAll }
  elseif ($line -match '^\s*ForceGameSpeed\s*=') { 'ForceGameSpeed=' + $ForceGameSpeed }
  elseif ($GameSpeed -ge 0 -and $line -match '^\s*GameSpeed\s*=') { 'GameSpeed=' + $GameSpeed }
  elseif ($PauseEngineMode -ge 0 -and $line -match '^\s*PauseEngineMode\s*=') { 'PauseEngineMode=' + $PauseEngineMode }
  elseif ($PauseTestHoldMs -ge 0 -and $line -match '^\s*PauseTestHoldMs\s*=') { 'PauseTestHoldMs=' + $PauseTestHoldMs }
  elseif ($PauseTest -ge 0 -and $line -match '^\s*PauseTest\s*=') { 'PauseTest=' + $PauseTest }
  elseif ($SwFireTestFrame -ge 0 -and $line -match '^\s*SwFireTestFrame\s*=') { 'SwFireTestFrame=' + $SwFireTestFrame }
  elseif ($ObsMaxEntities -ge 0 -and $line -match '^\s*ObsMaxEntities\s*=') { 'ObsMaxEntities=' + $ObsMaxEntities }
  elseif ($ObsTerrain -ge 0 -and $line -match '^\s*ObsTerrain\s*=') { 'ObsTerrain=' + $ObsTerrain }
  elseif ($ObsTerrainPeriod -ge 0 -and $line -match '^\s*ObsTerrainPeriod\s*=') { 'ObsTerrainPeriod=' + $ObsTerrainPeriod }
  elseif ($MatchDetect -ge 0 -and $line -match '^\s*MatchDetect\s*=') { 'MatchDetect=' + $MatchDetect }
  elseif ($Obs -ge 0 -and $line -match '^\s*Obs\s*=') { 'Obs=' + $Obs }
  elseif ($BuildScan -ge 0 -and $line -match '^\s*BuildScan\s*=') { 'BuildScan=' + $BuildScan }
  elseif ($ProducePrecheck -ge 0 -and $line -match '^\s*ProducePrecheck\s*=') { 'ProducePrecheck=' + $ProducePrecheck }
  elseif ($BuildScanPerFrame -ge 0 -and $line -match '^\s*BuildScanPerFrame\s*=') { 'BuildScanPerFrame=' + $BuildScanPerFrame }
  elseif ($SwFireTest -ge 0 -and $line -match '^\s*SwFireTest\s*=') { 'SwFireTest=' + $SwFireTest }
  else { $line }
}
# 用 UTF-8 无 BOM：保留模板里的中文注释（游戏只解析键值，注释无所谓），避免写成问号
Set-Content -Path (Join-Path $dir 'SPAWN.INI') -Value $out -Encoding utf8NoBOM
# [Audio] 音量置 0：引擎启动时会按 INI 设自己的音量，光靠运行期开会话可能晚一拍（实测"开局响一会儿"）。
# 这些 INI 是 ANSI(GBK)，用 .NET 按 936 往返读写，避免 PowerShell 默认编码把中文注掉。
if ($effNoSound) {
  $enc = [System.Text.Encoding]::GetEncoding(936)
  foreach ($ini in 'RA2.INI','RA2MD.INI','RA2MO.ini','RA2MD.INI') {
    $f = Join-Path $dir $ini
    if (-not (Test-Path $f)) { continue }
    $text = [System.IO.File]::ReadAllText($f, $enc)
    $new = [regex]::Replace($text, '(?m)^(\s*(?:SoundVolume|VoiceVolume|ScoreVolume)\s*=\s*)[0-9.]+', '10.000000')
    if ($new -ne $text) { [System.IO.File]::WriteAllText($f, $new, $enc) }
  }
}
[pscustomobject]@{ Instance=$dir; Scenario=$Scenario; Color=$Color; Side=$Side; UnitCount=$UnitCount; AIPlayers=$AIPlayers; AIDifficulty=$AIDifficulty; NoWindow=$effNoWindow; NoSound=$effNoSound; Syringe=(Test-Path (Join-Path $dir 'Syringe.exe')); Hook=(Test-Path (Join-Path $dir 'yr_hook.dll')) } | Format-List
