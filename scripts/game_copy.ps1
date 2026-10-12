<#
.SYNOPSIS
  从原版安装目录建立可复用的运行副本。
.DESCRIPTION
  只读大资源（MIX/MMX/YRO/美术/字体/DLL 等）用 NTFS 硬链接，避免每实例复制 2GB；
  可写文件（INI/DAT/EXE/存档等）按真实副本落盘，保证实例之间以及实例与原版安装互不影响。
  仅同一卷（NTFS）内可硬链接，跨卷自动退化为复制。
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Source,
  [Parameter(Mandatory)][string]$Dest,
  [switch]$Refresh,
  [string[]]$SkipExtension = @('.sav'),
  [string[]]$HardLinkExtension = @('.mix','.mmx','.yro','.fnt','.pcx','.wav','.aud','.shp','.vxl','.hva','.pal','.csf','.tlb','.ico','.bmp','.dll','.tbl')
)

$ErrorActionPreference = 'Stop'
$Source = (Resolve-Path -LiteralPath $Source).Path
if (-not (Test-Path -LiteralPath $Dest)) { New-Item -ItemType Directory -Path $Dest -Force | Out-Null }
$Dest = (Resolve-Path -LiteralPath $Dest).Path
$sameVolume = [IO.Path]::GetPathRoot($Source) -ieq [IO.Path]::GetPathRoot($Dest)

$stats = [ordered]@{ linked=0; copied=0; skipped=0; linkedBytes=0; copiedBytes=0; hardlinkFallback=0 }

Get-ChildItem -LiteralPath $Source -Recurse -File -Force | ForEach-Object {
  $file = $_
  $rel = $file.FullName.Substring($Source.Length).TrimStart('\')
  $target = Join-Path $Dest $rel
  $dir = Split-Path -Parent $target
  if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }

  $ext = $file.Extension.ToLowerInvariant()
  if ($SkipExtension -contains $ext) { $stats.skipped++; return }
  if ($file.Name -like '*.log') { $stats.skipped++; return }

  if (Test-Path -LiteralPath $target) {
    if (-not $Refresh) { $stats.skipped++; return }
    Remove-Item -LiteralPath $target -Force
  }

  if ($sameVolume -and ($HardLinkExtension -contains $ext)) {
    try {
      New-Item -ItemType HardLink -Path $target -Target $file.FullName | Out-Null
      $stats.linked++; $stats.linkedBytes += $file.Length
      return
    } catch { $stats.hardlinkFallback++ }
  }
  Copy-Item -LiteralPath $file.FullName -Destination $target -Force
  $stats.copied++; $stats.copiedBytes += $file.Length
}

[pscustomobject]@{
  Source=$Source; Dest=$Dest; SameVolume=$sameVolume
  Linked=$stats.linked; Copied=$stats.copied; Skipped=$stats.skipped; HardlinkFallback=$stats.hardlinkFallback
  LinkedMB=[math]::Round($stats.linkedBytes/1MB,1); CopiedMB=[math]::Round($stats.copiedBytes/1MB,1)
} | Format-List
