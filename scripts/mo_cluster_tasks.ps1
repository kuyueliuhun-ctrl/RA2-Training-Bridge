#requires -Version 7
<#
.SYNOPSIS
  为每个 MO 实例注册一个免 UAC 的计划任务（与 VOLKNET-MO-Launch 同构），并可选修正原任务的并发策略。
.DESCRIPTION
  为什么需要：MO 的 gamemd.exe/Syringe.exe 带 RUNASADMIN，非提升启动会弹"无法启始，请重新安装。"（实测：非提升实例 frame 恒为 0）；
  而计划任务默认 MultipleInstances=IgnoreNew，第二次启动会被丢弃 —— 所以多实例 = 每实例一个任务（各自 WorkingDirectory）。
  注册需要一次提权（之后永久免 UAC）。
.USAGE
  pwsh scripts/mo_cluster_tasks.ps1 -Count 4              # 只打印将执行的动作
  pwsh scripts/mo_cluster_tasks.ps1 -Count 4 -Register    # 在提权会话里真正注册
#>
param(
  [int]$Count = 4,
  [string]$BaseDir = 'E:\',
  [string]$NamePrefix = 'Mental Omega-',
  [string]$TemplateTask = 'VOLKNET-MO-Launch',
  [switch]$Register,
  [switch]$FixTemplateConcurrency
)
$ErrorActionPreference = 'Stop'
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
$tpl = Get-ScheduledTask -TaskName $TemplateTask
$act = $tpl.Actions[0]
Write-Output ('模板任务: ' + $TemplateTask)
Write-Output ('  exe=' + $act.Execute)
Write-Output ('  args=' + $act.Arguments)
Write-Output ('  runlevel=' + $tpl.Principal.RunLevel + ' user=' + $tpl.Principal.UserId + ' multipleInstances=' + $tpl.Settings.MultipleInstances)
Write-Output ('提权: ' + $isAdmin)
Write-Output ''
for ($i = 2; $i -le $Count; $i++) {
  $name = $NamePrefix + ('{0:D2}' -f $i)
  $dir = Join-Path $BaseDir $name
  $taskName = $TemplateTask + '-' + ('{0:D2}' -f $i)
  if (-not (Test-Path $dir)) { Write-Output ('SKIP (目录不存在，先跑 mo_cluster_prepare.ps1): ' + $dir); continue }
  Write-Output ('注册 ' + $taskName + '  wd=' + $dir)
  if ($Register) {
    $action = New-ScheduledTaskAction -Execute (Join-Path $dir 'Syringe.exe') -Argument $act.Arguments -WorkingDirectory $dir
    $principal = New-ScheduledTaskPrincipal -UserId $tpl.Principal.UserId -LogonType Interactive -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -MultipleInstances Parallel -ExecutionTimeLimit (New-TimeSpan -Hours 72) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
    Write-Output ('  -> ' + $taskName + ' ready')
  }
}
if ($FixTemplateConcurrency) {
  Write-Output ('把 ' + $TemplateTask + ' 的 MultipleInstances 改为 Parallel（允许同任务再次启动 = 多开）')
  if ($Register) {
    $s = $tpl.Settings; $s.MultipleInstances = 'Parallel'
    Set-ScheduledTask -TaskName $TemplateTask -Settings $s | Out-Null
    Write-Output '  -> done'
  }
}
if (-not $Register) { Write-Output ''; Write-Output '（未执行：加 -Register 且在提权会话中运行）' }
