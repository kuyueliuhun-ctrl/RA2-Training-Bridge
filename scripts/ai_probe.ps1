#requires -Version 7
param([string]$Instance = 'inst09', [int]$Seconds = 120)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$inst = Join-Path $root ('.local\instances\' + $Instance)
$exe  = Join-Path $inst 'gamemd.exe'
$busy = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue
if ($busy) { 'ABORT: gamemd already running'; exit 0 }
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 7 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 1 -AIDifficulty 1 -HumanHouses 1 -UnitCount 10 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 -ProbeBeginProd 1 | Out-Null
$p = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
Start-Sleep -Seconds $Seconds
$procs = Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue
foreach ($q in $procs) { if ($q.ExecutablePath -eq $exe) { Stop-Process -Id $q.ProcessId -Force -ErrorAction SilentlyContinue } }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
'probe run finished'
