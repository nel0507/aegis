<#
  build.ps1 - builds rosep.exe.

    .\build.ps1

  Output: bin\rosesp_<HHmmss>.exe

  Every build gets its own name on purpose. Windows can hold an exclusive handle
  on a freshly linked image for minutes after the process is gone - a scanner,
  not the overlay - and a fixed output name then fails to link with LNK1104
  while the file sits there, unwritable and undeletable. A timestamped name
  sidesteps it entirely, and launch.ps1 already takes the newest binary present.

  Needs Visual Studio with the C++ workload. No WDK, no driver.
#>

param(
    [switch] $Release
)

$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$out   = Join-Path $here 'bin'
$src   = Join-Path $here 'rosesp.cpp'
$imgui = Join-Path $here 'third_party\imgui'
New-Item -ItemType Directory -Force $out | Out-Null

if (-not (Test-Path (Join-Path $imgui 'imgui.cpp'))) {
    throw "Dear ImGui is missing from $imgui"
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found: install Visual Studio with the C++ workload' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with VC.Tools.x86.x64 not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$compile = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS'
$compile += " /I`"$here`" /I`"$imgui`" /I`"$imgui\backends`""
$link    = '/link /SUBSYSTEM:CONSOLE /MACHINE:X64 user32.lib gdi32.lib psapi.lib advapi32.lib d3d11.lib dxgi.lib dcomp.lib'
if ($Release) {
    $compile += ' /DROS_REQUIRE_KEYAUTH'
    $link    += ' winhttp.lib bcrypt.lib crypt32.lib shell32.lib ole32.lib'
}

$imguiSrc = @(
    'imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp', 'backends\imgui_impl_dx11.cpp'
) | ForEach-Object { "`"$imgui\$_`"" }
$sources = @("`"$src`"") + $imguiSrc

$name = 'client_runtime.exe'
$fe   = Join-Path $out $name
# Linked to a temp name, then moved over the real one. A scanner can hold the
# final image open for minutes after the previous run; linking straight to it
# fails with LNK1104 and leaves no binary at all. The move is retried, and the
# temp is cleaned up either way.
$tmp  = Join-Path $out 'client_runtime.build.exe'
$rc   = Join-Path $here 'loader\solis.rc'
$res  = Join-Path $out 'solis.res'
$cmd  = "call `"$vcvars`" >nul 2>&1 && rc /nologo /fo `"$res`" `"$rc`" && cl $compile $($sources -join ' ') `"$res`" /Fo:`"$out\\`" /Fe:`"$tmp`" $link"

$banner = if ($Release) { '== solis (KeyAuth release)' } else { '== solis' }
Write-Host $banner
cmd /c $cmd
if ($LASTEXITCODE -ne 0) {
    Remove-Item $tmp -Force -ErrorAction SilentlyContinue
    throw "build failed with exit $LASTEXITCODE"
}

$moved = $false
for ($i = 0; $i -lt 10; $i++) {
    Move-Item -Path $tmp -Destination $fe -Force -ErrorAction SilentlyContinue
    if (Test-Path $fe -PathType Leaf) { $moved = $true; break }
    Start-Sleep -Milliseconds 300
}
if (-not $moved) {
    Remove-Item $tmp -Force -ErrorAction SilentlyContinue
    throw "could not replace $fe - close the running client and build again"
}

# The old timestamped builds are dead weight: 2 MB each, three kept.
Get-ChildItem $out -Filter 'solis_*.exe' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue

Get-ChildItem $fe |
    Select-Object Name, @{ N = 'KB'; E = { [math]::Round($_.Length / 1KB, 1) } } |
    Format-Table -AutoSize
if ($Release) {
    $hash = (Get-FileHash -Path $fe -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host "app_sha256: $hash"
}