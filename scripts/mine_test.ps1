#requires -Version 7
param([string]$Instance = 'inst10', [string]$Want = 'Ore Refinery', [int]$TimeoutSec = 300)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$inst = (Resolve-Path (Join-Path $root ('.local\instances\' + $Instance))).Path
$exe  = Join-Path $inst 'gamemd.exe'
$pyOut = Join-Path $root '.local\logs\mine_test.py.txt'
function Say($m) { $line = ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m); Write-Host $line; Add-Content -Path (Join-Path $root '.local\logs\mine_test.log') -Value $line }
$busy = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe }
if ($busy) { Say 'ABORT: this instance already running'; exit 0 }
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 3 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 -ObsFilter 1 | Out-Null
$env:PYTHONUNBUFFERED = '1'
$pyArgs = @('-3', (Join-Path $root '.local\tools\mine_test.py'), $inst, ('"' + $Want + '"'))
$py = Start-Process -FilePath 'py' -ArgumentList $pyArgs -RedirectStandardOutput $pyOut -RedirectStandardError ($pyOut + '.err') -NoNewWindow -PassThru
Start-Sleep -Milliseconds 400
$sp = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
$null = $py | Wait-Process -Timeout $TimeoutSec -ErrorAction SilentlyContinue
if (-not $py.HasExited) { Stop-Process -Id $py.Id -Force -ErrorAction SilentlyContinue }
if (Test-Path $pyOut) { $t = Get-Content $pyOut -Raw; if ($null -ne $t) { Say $t } }
if (Test-Path ($pyOut + '.err')) { $e = Get-Content ($pyOut + '.err') -Raw; if ($null -ne $e -and $e.Trim()) { Say ('[stderr] ' + $e) } }
Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
if (-not $sp.HasExited) { Stop-Process -Id $sp.Id -Force -ErrorAction SilentlyContinue }
Say '=== done ==='
