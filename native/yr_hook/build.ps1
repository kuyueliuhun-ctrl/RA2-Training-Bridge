<#
.SYNOPSIS
  构建 native/yr_hook（32 位钩子 DLL）：生成补丁头 → MSVC x86 编译 → dumpbin 校验元数据。
.USAGE
  pwsh native/yr_hook/build.ps1 [-YrppDir <路径>] [-OutDir <路径>]
#>
[CmdletBinding()]
param(
  [string]$YrppDir,
  [string]$VcVars32 = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat',
  [string]$OutDir
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$repo = (Resolve-Path (Join-Path $here '..\..')).Path

if (-not $YrppDir) {
  foreach ($cand in @((Join-Path $repo '.local\third_party\yrpp'), (Join-Path $repo '.local\analysis\_src\yrpp'))) {
    if (Test-Path (Join-Path $cand 'Syringe.h')) { $YrppDir = $cand; break }
  }
}
if (-not $YrppDir -or -not (Test-Path (Join-Path $YrppDir 'Syringe.h'))) {
  throw 'YRpp not found (need a directory containing Syringe.h). Pass -YrppDir, e.g. git clone https://github.com/Phobos-developers/YRpp .local/third_party/yrpp'
}
if (-not (Test-Path $VcVars32)) { throw ('vcvars32.bat not found: ' + $VcVars32) }

$out = if ($OutDir) { $OutDir } else { Join-Path $here 'build' }
$out = (New-Item -ItemType Directory -Force -Path $out).FullName

Write-Host '[gen] generating patches.generated.h ...'
& py -3 (Join-Path $repo 'tools\gen_patches.py') --config (Join-Path $repo 'configs\gamemd_1001.json') --out (Join-Path $here 'patches.generated.h')
if ($LASTEXITCODE -ne 0) { throw 'gen_patches.py failed' }

$q = [char]34
$cl = 'cl /nologo /LD /utf-8 /MT /O2 /GS- /GR- /std:c++20 /D SYR_VER=2 /D WIN32 /D _WINDOWS /D NOMINMAX /D _CRT_SECURE_NO_WARNINGS /D _WIN32_WINNT=0x0601 /D NTDDI_VERSION=0x06010000'
$cl += ' /I ' + $q + $YrppDir + $q + ' /I ' + $q + $here + $q
$cl += ' /W4 /wd4100 /wd4201 /wd4819 yr_hook.cpp /Fe:' + $q + (Join-Path $out 'yr_hook.dll') + $q + ' /Fo:' + $q + (Join-Path $out 'yr_hook.obj') + $q
$cl += ' /link /INCREMENTAL:NO /SUBSYSTEM:WINDOWS'
$dll = Join-Path $out 'yr_hook.dll'
$cmd = 'call ' + $q + $VcVars32 + $q + ' >nul 2>&1 && cd /d ' + $q + $here + $q + ' && ' + $cl
$cmd += ' && echo CL_EXIT=%ERRORLEVEL%'
$cmd += ' && dumpbin /nologo /headers ' + $q + $dll + $q + ' | findstr /C:"machine (x86)" /C:".syhks00" /C:".syexe00"'
$cmd += ' && dumpbin /nologo /exports ' + $q + $dll + $q + ' | findstr /C:"SyringeHandshake" /C:"YRHook"'

$log = & cmd.exe /c $cmd 2>&1
$log | ForEach-Object { Write-Host $_ }
$text = ($log | Out-String)
if ($text -notmatch 'CL_EXIT=0') { throw 'compile failed (see output above)' }
if ($text -notmatch 'machine \(x86\)') { throw 'DLL is not x86' }
if ($text -notmatch 'syhks00') { throw 'DLL has no .syhks00 section' }
if ($text -notmatch 'SyringeHandshake' -or $text -notmatch 'YRHook_FrameStep_End') { throw 'DLL is missing required exports' }
Write-Host ('[ok] ' + $dll) -ForegroundColor Green
