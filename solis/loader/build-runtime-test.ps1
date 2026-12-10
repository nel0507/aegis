<#
  build-runtime-test.ps1 - builds the deck without the admin manifest so it can
  be launched from a normal shell for a live screenshot. Not a shipped build.
#>
$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$root  = (Resolve-Path (Join-Path $here '..')).Path
$out   = Join-Path $here 'ui'
$obj   = Join-Path $out 'rt'
$imgui = Join-Path $root 'third_party\imgui'
New-Item -ItemType Directory -Force $obj | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

$flags = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS'
$flags += " /I`"$here`" /I`"$root`" /I`"$imgui`" /I`"$imgui\backends`""

$imguiSrc = @(
    'imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp', 'backends\imgui_impl_dx11.cpp'
) | ForEach-Object { "`"$imgui\$_`"" }
$sources = @("`"$here\loader.cpp`"") + $imguiSrc

$exe  = Join-Path $out 'solis_rt.exe'
$link = '/link /SUBSYSTEM:WINDOWS /MACHINE:X64 user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib d3d11.lib dxgi.lib winhttp.lib bcrypt.lib crypt32.lib dwmapi.lib'
$cmd = "call `"$vcvars`" >nul 2>&1 && cl $flags $($sources -join ' ') /Fo:`"$obj\\`" /Fe:`"$exe`" $link"

cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "runtime test build failed with exit $LASTEXITCODE" }
Write-Host "built $exe"
