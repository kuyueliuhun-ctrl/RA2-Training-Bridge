#requires -Version 7
param([string]$Instance = 'inst09', [string]$Want = 'Power Plant', [string]$Unit = 'Grizzly Battle Tank', [int]$TimeoutSec = 420)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$inst = Join-Path $root ('.local\instances\' + $Instance)
$exe  = Join-Path $inst 'gamemd.exe'
function Say($m) { $line = ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m); Write-Host $line; Add-Content -Path (Join-Path $root '.local\logs\loop_test.log') -Value $line }
$busy = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue
if ($busy) { Say 'ABORT: gamemd already running'; exit 0 }
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 7 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 -ProbeBeginProd 1 | Out-Null
$pyOut = Join-Path $root '.local\logs\loop_test.py.txt'
$env:PYTHONUNBUFFERED = '1'
  $pyArgs = @('-3', (Join-Path $root '.local\tools\loop_test.py'), $inst, ('"' + $Want + '"'), ('"' + $Unit + '"'))
$py = Start-Process -FilePath 'py' -ArgumentList $pyArgs -RedirectStandardOutput $pyOut -RedirectStandardError ($pyOut + '.err') -NoNewWindow -PassThru
Start-Sleep -Milliseconds 400
$p = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
$null = $py | Wait-Process -Timeout $TimeoutSec -ErrorAction SilentlyContinue
if (-not $py.HasExited) { Stop-Process -Id $py.Id -Force -ErrorAction SilentlyContinue }
if (Test-Path $pyOut) { $t = Get-Content $pyOut -Raw; if ($null -ne $t) { Say $t } }
if (Test-Path ($pyOut + '.err')) { $e = Get-Content ($pyOut + '.err') -Raw; if ($null -ne $e -and $e.Trim()) { Say ('[stderr] ' + $e) } }
Say '--- hook log tail ---'
$lg = Join-Path $inst 'yr_hook.log'
if (Test-Path $lg) { (Get-Content $lg -Tail 25) | ForEach-Object { Say $_ } }
Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" | Where-Object { $_.ExecutablePath -eq $exe } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Say '=== done ==='

