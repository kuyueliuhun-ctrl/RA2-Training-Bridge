#requires -Version 7
<#
.SYNOPSIS
  为 Mental Omega 准备 N 个训练实例目录：从 E:\Mental Omega 硬链接克隆 + 安装 RA_r 钩子与配置。
.USAGE
  pwsh scripts/mo_cluster_prepare.ps1 -Count 4
  pwsh scripts/mo_cluster_prepare.ps1 -Count 4 -BaseDir 'E:\'
#>
param(
  [int]$Count = 4,
  [string]$Source = 'E:\Mental Omega',
  [string]$BaseDir = 'E:\',
  [string]$NamePrefix = 'Mental Omega-',
  [switch]$Force
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dll = Join-Path $root 'native\yr_hook\build\yr_hook.dll'
if (-not (Test-Path $dll)) { throw ('先构建钩子：pwsh native/yr_hook/build.ps1（缺 ' + $dll + '）') }
$src = (Resolve-Path -LiteralPath $Source).Path
for ($i = 2; $i -le $Count; $i++) {
  $name = $NamePrefix + ('{0:D2}' -f $i)
  $dest = Join-Path $BaseDir $name
  if (Test-Path $dest) {
    if (-not $Force) { Write-Output ('skip (exists): ' + $dest); continue }
    Remove-Item -LiteralPath $dest -Recurse -Force
  }
  & pwsh -NoProfile -File (Join-Path $root 'scripts\game_copy.ps1') -Source $src -Dest $dest -SkipExtension '.sav','.pdb','.dat' | Out-Null
  Copy-Item $dll (Join-Path $dest 'yr_hook.dll') -Force
  & py -3 (Join-Path $root '.local\tools\gen_inj.py') (Join-Path $root 'native\yr_hook\yr_hook.cpp') (Join-Path $dest 'yr_hook.dll.inj') | Out-Null
  Copy-Item (Join-Path $src 'RA_r.ini') (Join-Path $dest 'RA_r.ini') -Force
  $mb = [math]::Round((Get-ChildItem $dest -Recurse -File -ErrorAction SilentlyContinue | Measure-Object -Property Length -Sum).Sum / 1MB, 0)
  Write-Output ('prepared: ' + $dest + '  (' + $mb + ' MB 逻辑大小，绝大部分是硬链接)')
}
Write-Output ''
Write-Output '下一步（需一次提权）：pwsh scripts/mo_cluster_tasks.ps1 -Count N -Register'
