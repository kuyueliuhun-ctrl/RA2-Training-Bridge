<#
.SYNOPSIS
  关闭《尤里的复仇》的开场动画/过场影片（把影片包换成 0 字节文件，可完全还原）。
.DESCRIPTION
  原理与 CnCNet 官方安装一致：C:\Ra2Game412 里的 movies01.mix / movmd03.mix 就是 0 字节。
  做法：把原文件移动到 <目录>\.movies_backup\ 保存，再在原位建立 0 字节同名文件。
  还原：-Restore 会把备份移回原位。
.USAGE
  pwsh scripts/disable_movies.ps1 -GameDir 'E:\RA2YR' -WhatIf     # 先看会动哪些文件
  pwsh scripts/disable_movies.ps1 -GameDir 'E:\RA2YR'             # 执行
  pwsh scripts/disable_movies.ps1 -GameDir 'E:\RA2YR' -Restore    # 还原
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
  [Parameter(Mandatory)][string]$GameDir,
  [switch]$Restore,
  [string[]]$Movies = @('movies01.mix','movies02.mix','movies03.mix','movmd03.mix','movmo03.mix')
)
$ErrorActionPreference = 'Stop'
$dir = (Resolve-Path -LiteralPath $GameDir).Path
$backup = Join-Path $dir '.movies_backup'

if ($Restore) {
  if (-not (Test-Path $backup)) { Write-Host '没有备份目录，无需还原'; return }
  Get-ChildItem $backup -File | ForEach-Object {
    $target = Join-Path $dir $_.Name
    if ($PSCmdlet.ShouldProcess($target, '还原影片包')) {
      if (Test-Path $target) { Remove-Item -LiteralPath $target -Force }
      Move-Item -LiteralPath $_.FullName -Destination $target -Force
      Write-Host ('restored ' + $_.Name)
    }
  }
  return
}

New-Item -ItemType Directory -Force -Path $backup | Out-Null
foreach ($m in $Movies) {
  $f = Join-Path $dir $m
  if (-not (Test-Path $f)) { continue }
  $len = (Get-Item $f).Length
  if ($len -eq 0) { Write-Host ($m + ' 已经是 0 字节，跳过'); continue }
  if ($PSCmdlet.ShouldProcess($f, ('移入备份并置空（原 ' + [math]::Round($len/1MB,1) + ' MB）'))) {
    Move-Item -LiteralPath $f -Destination (Join-Path $backup $m) -Force
    New-Item -ItemType File -Path $f | Out-Null
    Write-Host ('disabled ' + $m + ' (原 ' + [math]::Round($len/1MB,1) + ' MB -> 0)')
  }
}
Write-Host ('备份目录: ' + $backup + '（还原：加 -Restore）')
