<#
.SYNOPSIS
  从指定实例目录启动原版 gamemd.exe（工作目录 = 实例目录）。
.DESCRIPTION
  Day-1 临时启动器；后续由 crates/runner 接管。返回进程对象信息，不等待退出。
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$InstanceDir,
  [string[]]$ArgumentList = @()
)
$ErrorActionPreference = 'Stop'
$dir = (Resolve-Path -LiteralPath $InstanceDir).Path
$exe = Join-Path $dir 'gamemd.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "缺少 gamemd.exe: $exe" }
$p = Start-Process -FilePath $exe -WorkingDirectory $dir -ArgumentList $ArgumentList -PassThru
[pscustomobject]@{ Pid=$p.Id; Instance=$dir; Args=($ArgumentList -join ' '); StartedAt=(Get-Date).ToString('HH:mm:ss') } | Format-List
