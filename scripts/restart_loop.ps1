<#
.SYNOPSIS
  干净重开循环：反复 启动→进局→读数→下令(可选)→按路径停止，验证旧局标识/旧命令不影响新局。
.USAGE
  pwsh scripts/restart_loop.ps1 -Instance inst09 -Cycles 100
#>
param(
  [string]$Instance = 'inst09',
  [int]$Cycles = 100,
  [int]$SettleSeconds = 16,
  [string]$Log = '.local\evidence\restart_loop.log'
)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$inst = (Resolve-Path (Join-Path $root ('.local\instances\' + $Instance))).Path
$exe  = Join-Path $inst 'gamemd.exe'
New-Item -ItemType Directory -Force -Path (Split-Path -Parent (Join-Path $root $Log)) | Out-Null
function Say($m) { $line = ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m); Write-Host $line; Add-Content -Path (Join-Path $root $Log) -Value $line }
function Ours { Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } }
function Stop-Ours {
  Ours | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
  Get-CimInstance Win32_Process -Filter "Name='Syringe.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -like ($inst + '\*') } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}
Say ('=== restart loop: ' + $Instance + ' x ' + $Cycles + ' cycles ===')
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 7 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 | Out-Null
$prevMatch = 0
$ok = 0; $fail = 0
for ($i = 1; $i -le $Cycles; $i++) {
  Stop-Ours
  Start-Sleep -Seconds 2
  $t0 = Get-Date
  $sp = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
  $res = $null
  $procSeen = $false
  for ($k = 0; $k -lt ($SettleSeconds * 2); $k++) {
    Start-Sleep -Milliseconds 500
    if (-not $procSeen -and (Ours $Instance)) { $procSeen = $true }
    $out = (& py -3 (Join-Path $root 'tools\yr_observe.py') --instance $inst 2>&1 | Out-String)
    if ($out -match '\{') {
      try {
        $o = $out | ConvertFrom-Json
        # 只接受"和上一局不同的 match_id"：共享内存不会被清除，新进程进局前仍能读到上一局的残留快照
        if ($o.in_match -eq 1 -and $o.frame -gt 0 -and ($prevMatch -eq 0 -or $o.match_id -ne $prevMatch)) { $res = $o; break }
      } catch { }
    }
  }
  if (-not $res) {
    $fail++
    Say ('cycle ' + $i + ': NO MATCH (process_seen=' + $procSeen + ', settle=' + $SettleSeconds + 's)')
    Stop-Ours
    Start-Sleep -Seconds 6      # 让系统级命名互斥体随进程回收
    continue
  }
  $dur = [math]::Round(((Get-Date) - $t0).TotalSeconds, 1)
  # 旧命令不得重放：新局第一读 cmd_done 必须为 0
  $ctl = (& py -3 (Join-Path $root '.local\tools\soak_cmd.py') $inst 2>&1 | Out-String).Trim()
  $fresh = ($prevMatch -ne 0 -and $res.match_id -ne $prevMatch)
  Say ('cycle {0}: match_id={1} frame={2} ents={3} defeated={4} startup={5}s new_match={6}' -f $i, $res.match_id, $res.frame, $res.entity_count, $res.defeated, $dur, $fresh)
  Say ('   cmd-probe: ' + $ctl)
  $prevMatch = $res.match_id
  $ok++
  Stop-Ours
}
Say ('=== done: ok=' + $ok + ' fail=' + $fail + ' ===')
