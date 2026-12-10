<#
  build-loader.ps1 - Builds the standalone KeyAuth loader & auto-updater.

    .\build-loader.ps1

  Output: ..\bin\Solis.exe  (x64, static CRT, UAC requireAdministrator)
  Also prints the SHA-256 digest for KeyAuth hash / self-update setup.
#>

$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$root  = (Resolve-Path (Join-Path $here '..')).Path
$out   = Join-Path $root 'bin'
$obj   = Join-Path $out 'loader_obj'
$imgui = Join-Path $root 'third_party\imgui'
New-Item -ItemType Directory -Force $out | Out-Null
New-Item -ItemType Directory -Force $obj | Out-Null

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
$compile += " /I`"$here`" /I`"$root`" /I`"$imgui`" /I`"$imgui\backends`""
$res = Join-Path $obj 'solis.res'
$link = '/link /SUBSYSTEM:WINDOWS /MACHINE:X64 /MANIFEST:EMBED /MANIFESTUAC:"level=''requireAdministrator'' uiAccess=''false''"'
$link += ' user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib d3d11.lib dxgi.lib winhttp.lib bcrypt.lib crypt32.lib'

$imguiSrc = @(
    'imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp', 'backends\imgui_impl_dx11.cpp'
) | ForEach-Object { "`"$imgui\$_`"" }
$sources = @("`"$here\loader.cpp`"") + $imguiSrc

$fe  = Join-Path $out 'Solis.exe.next'
$rc  = Join-Path $here 'solis.rc'
$cmd = "call `"$vcvars`" >nul 2>&1 && rc /nologo /fo `"$res`" `"$rc`" && cl $compile $($sources -join ' ') `"$res`" /Fo:`"$obj\\`" /Fe:`"$fe`" $link"

Write-Host '== Solis'
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "loader build failed with exit $LASTEXITCODE" }

$hash = (Get-FileHash -Path $fe -Algorithm SHA256).Hash.ToLowerInvariant()
Get-ChildItem $fe |
    Select-Object Name, @{ N = 'KB'; E = { [math]::Round($_.Length / 1KB, 1) } } |
    Format-Table -AutoSize
Write-Host "SHA256: $hash"
