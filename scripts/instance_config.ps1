<#
.SYNOPSIS
  为单个游戏实例写入隔离配置：窗口化、固定分辨率、不抢焦点、关闭开场动画。
.DESCRIPTION
  只改实例目录内的 RA2MD.INI 与 ddraw.ini（真实副本），不动原版安装；可重复执行。
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$InstanceDir,
  [int]$Width = 800,
  [int]$Height = 600,
  [int]$MaxFps = 60,
  [int]$PosX = -1,
  [int]$PosY = -1,
  [switch]$Fullscreen
)

$ErrorActionPreference = 'Stop'
$nl = [string][char]13 + [string][char]10
$dir = (Resolve-Path -LiteralPath $InstanceDir).Path
$ini = Join-Path $dir 'RA2MD.INI'
$ddraw = Join-Path $dir 'ddraw.ini'
if (-not (Test-Path -LiteralPath $ini))   { throw "缺少 RA2MD.INI: $ini" }
if (-not (Test-Path -LiteralPath $ddraw)) { throw "缺少 ddraw.ini: $ddraw" }

function Set-IniValue {
  param([string[]]$Lines, [string]$Section, [string]$Key, [string]$Value)
  $out = New-Object System.Collections.Generic.List[string]
  $secFound = $false; $keySet = $false; $inSection = $false
  foreach ($line in $Lines) {
    if ($line -match '^\s*\[(.+?)\]\s*$') {
      if ($inSection -and -not $keySet) { $out.Add("$Key=$Value"); $keySet = $true }
      $inSection = ($matches[1].Trim() -ieq $Section)
      if ($inSection) { $secFound = $true }
      $out.Add($line); continue
    }
    if ($inSection -and $line -match '^\s*([^;=]+?)\s*=' -and $matches[1].Trim() -ieq $Key) {
      $out.Add("$Key=$Value"); $keySet = $true; continue
    }
    $out.Add($line)
  }
  if ($inSection -and -not $keySet) { $out.Add("$Key=$Value"); $keySet = $true }
  if (-not $secFound) { $out.Add(''); $out.Add("[$Section]"); $out.Add("$Key=$Value") }
  return $out.ToArray()
}

$gbk = [Text.Encoding]::GetEncoding(936)
$lines = $gbk.GetString([IO.File]::ReadAllBytes($ini)) -split "\r?\n"

$lines = Set-IniValue $lines 'Intro'  'Play'            'no'
$lines = Set-IniValue $lines 'Video'  'ScreenWidth'     $Width
$lines = Set-IniValue $lines 'Video'  'ScreenHeight'    $Height
$lines = Set-IniValue $lines 'Video'  'VideoBackBuffer' 'no'
$lines = Set-IniValue $lines 'Video'  'AllowVRAMSidebar' 'no'
$lines = Set-IniValue $lines 'Video'  'AllowHiResModes' 'yes'
# YR 自带的窗口化键（CnCNet 安装同样使用）：与 cnc-ddraw 的 windowed=true 双保险，避免开场视频切独占全屏
$lines = Set-IniValue $lines 'Video'  'Windowed'       ($(if ($Fullscreen) { 'False' } else { 'True' }))
$lines = Set-IniValue $lines 'Video'  'NoWindowFrame'  ($(if ($Fullscreen) { 'False' } else { 'True' }))
[IO.File]::WriteAllText($ini, ($lines -join $nl), $gbk)

$dLines = $gbk.GetString([IO.File]::ReadAllBytes($ddraw)) -split "\r?\n"
# cnc-ddraw 的全局段 [ddraw] 对所有游戏生效；窗口化是同一桌面会话多实例的必要条件
$dLines = Set-IniValue $dLines 'ddraw' 'windowed'      ($(if ($Fullscreen) { 'false' } else { 'true' }))
$dLines = Set-IniValue $dLines 'ddraw' 'fullscreen'    ($(if ($Fullscreen) { 'true'  } else { 'false' }))
$dLines = Set-IniValue $dLines 'ddraw' 'noactivateapp' 'true'
$dLines = Set-IniValue $dLines 'ddraw' 'maxfps'        $MaxFps
$dLines = Set-IniValue $dLines 'ddraw' 'maintas'       'false'
if ($PosX -ge 0) { $dLines = Set-IniValue $dLines 'ddraw' 'posX' $PosX }
if ($PosY -ge 0) { $dLines = Set-IniValue $dLines 'ddraw' 'posY' $PosY }
[IO.File]::WriteAllText($ddraw, ($dLines -join $nl), $gbk)

[pscustomobject]@{ Instance=$dir; Screen="$Width x $Height"; Windowed=(-not $Fullscreen); MaxFps=$MaxFps } | Format-List
