<#
  build-ui-test.ps1 - renders the loader deck offscreen to BMP.

    .\build-ui-test.ps1

  Builds ui_smoke.cpp against the same loader_ui.hpp / nl_ui.hpp the shipped
  Solis.exe uses, with ImGui's contract checks live, and writes one image per
  deck state into this folder. Nothing is uploaded, nothing is licensed, no UAC.
#>
$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$root  = (Resolve-Path (Join-Path $here '..')).Path
$out   = Join-Path $here 'ui'
$obj   = Join-Path $out 'obj'
$imgui = Join-Path $root 'third_party\imgui'
New-Item -ItemType Directory -Force $out | Out-Null
New-Item -ItemType Directory -Force $obj | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with VC.Tools.x86.x64 not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$flags = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /DUNICODE /D_UNICODE'
$flags += " /I`"$here`" /I`"$root`" /I`"$imgui`" /I`"$imgui\backends`""

$imguiSrc = @(
    'imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp', 'backends\imgui_impl_dx11.cpp'
) | ForEach-Object { "`"$imgui\$_`"" }

$exe = Join-Path $out 'ui_smoke.exe'
$sources = @("`"$here\ui_smoke.cpp`"") + $imguiSrc
$cmd = "call `"$vcvars`" >nul 2>&1 && cl $flags $($sources -join ' ') /Fo:`"$obj\\`" /Fe:`"$exe`" /link user32.lib gdi32.lib d3d11.lib dxgi.lib"

Push-Location $out
try {
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "ui smoke build failed with exit $LASTEXITCODE" }
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "ui smoke run failed with exit $LASTEXITCODE" }
}
finally {
    Pop-Location
}
