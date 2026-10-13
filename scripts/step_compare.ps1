#requires -Version 7
param([string]$Instance = 'inst09', [string]$Checkpoints = '1,2,3,5,10,30,100,300,1000,3000,5000,10000,20000', [string]$Modes = '0,1,1', [string]$Tail = 'step')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$inst = Join-Path $root ('.local\instances\' + $Instance)
$exe  = Join-Path $inst 'gamemd.exe'
$log  = Join-Path $root '.local\logs\render_compare.log'
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $log) | Out-Null
function Say($m) { $line = ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m); $line | Tee-Object -FilePath $log -Append | Out-Null; Write-Host $line }
$busy = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe }
if ($busy) { Say 'ABORT: this instance already running'; exit 0 }
$run = 0
foreach ($mode in $Modes.Split(',')) {
  $run++
  Say ('=== run ' + $run + ' SkipRender=' + $mode + ' ckpts=' + $Checkpoints + ' mode=' + $Tail + ' ===')
  & pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 7 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 10 -Headless 1 -SkipRender $mode -Seed 4242 -SkipLogoLoad 1 | Out-Null
  $pyOut = Join-Path $root ('.local\logs\rc_run' + $run + '.txt')
  $pyArgs = @('-3', (Join-Path $root '.local\tools\render_compare.py'), $inst, ('R' + $run + '-SR' + $mode), $Checkpoints, $Tail)
  $py = Start-Process -FilePath 'py' -ArgumentList $pyArgs -RedirectStandardOutput $pyOut -RedirectStandardError ($pyOut + '.err') -NoNewWindow -PassThru
  Start-Sleep -Milliseconds 400
  $p = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
  $null = $py | Wait-Process -Timeout 900 -ErrorAction SilentlyContinue
  if (-not $py.HasExited) { Stop-Process -Id $py.Id -Force -ErrorAction SilentlyContinue }
  if (Test-Path $pyOut) { $txt = Get-Content $pyOut -Raw; if ($null -ne $txt -and $txt.Trim()) { Say $txt } }
  if (Test-Path ($pyOut + '.err')) { $e = Get-Content ($pyOut + '.err') -Raw; if ($null -ne $e -and $e.Trim()) { Say ('[stderr] ' + $e) } }
  Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Where-Object { $_.ExecutablePath -eq $exe } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
  if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
  Start-Sleep -Seconds 4
}
Say '=== done ==='
