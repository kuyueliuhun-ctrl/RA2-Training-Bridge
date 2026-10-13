#requires -Version 7
$root = Split-Path -Parent $PSScriptRoot
$inst = (Resolve-Path (Join-Path $root '.local\instances\inst10')).Path
$exe = Join-Path $inst 'gamemd.exe'
& pwsh -NoProfile -File (Join-Path $root 'scripts\instance_deploy.ps1') -InstanceDir $inst -Color 3 -Side 2 -Scenario 'Barrel.mmx' -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 -ObsFilter 1 | Out-Null
$env:PYTHONUNBUFFERED = '1'
$pyOut = Join-Path $root '.local\logs\obs_filter.txt'
$py = Start-Process -FilePath 'py' -ArgumentList @('-3', (Join-Path $root '.local\tools\obs_filter_check.py'), $inst) -RedirectStandardOutput $pyOut -RedirectStandardError ($pyOut + '.err') -NoNewWindow -PassThru
Start-Sleep -Milliseconds 300
$sp = Start-Process -FilePath (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst -PassThru
$null = $py | Wait-Process -Timeout 180 -ErrorAction SilentlyContinue
if (-not $py.HasExited) { Stop-Process -Id $py.Id -Force -ErrorAction SilentlyContinue }
Get-Content $pyOut -Raw
$e = Get-Content ($pyOut + '.err') -Raw; if ($e) { 'ERR: ' + $e }
Get-CimInstance Win32_Process -Filter "Name='gamemd.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -eq $exe } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
if (-not $sp.HasExited) { Stop-Process -Id $sp.Id -Force -ErrorAction SilentlyContinue }
