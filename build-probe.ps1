<#
  build-probe.ps1 - builds healthprobe, the differential health finder.

    .\build-probe.ps1

  Output: bin\healthprobe_<HHmmss>.exe

  Timestamped output for the same reason as build.ps1: Windows can hold an
  exclusive handle on a freshly linked image for minutes, and a fixed name then
  fails to link with LNK1104 while the file sits there undeletable.

  Needs Visual Studio with the C++ workload. No WDK, no driver.
#>

$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
$out  = Join-Path $here 'bin'
$src  = Join-Path $here 'healthprobe.cpp'
New-Item -ItemType Directory -Force $out | Out-Null

if (-not (Test-Path $src)) { throw "healthprobe.cpp not found at $src" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found: install Visual Studio with the C++ workload' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with VC.Tools.x86.x64 not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$compile = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS'
$link    = '/link /SUBSYSTEM:CONSOLE /MACHINE:X64 user32.lib psapi.lib advapi32.lib'

$name = 'healthprobe_' + (Get-Date -Format 'HHmmss') + '.exe'
$fe   = Join-Path $out $name
$cmd  = "call `"$vcvars`" >nul 2>&1 && cl $compile `"$src`" /Fo:`"$out\\`" /Fe:`"$fe`" $link"

Write-Host '== healthprobe'
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed with exit $LASTEXITCODE" }

Get-ChildItem $fe |
    Select-Object Name, @{ N = 'KB'; E = { [math]::Round($_.Length / 1KB, 1) } } |
    Format-Table -AutoSize
