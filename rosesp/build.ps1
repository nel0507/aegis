<#
  build.ps1 - builds rosep.exe.

    .\build.ps1

  Output: bin\rosesp_<ver>_<HHmmss>.exe

  Every build gets its own name on purpose. Windows can hold an exclusive handle
  on a freshly linked image for minutes after the process is gone - a scanner,
  not the overlay - and a fixed output name then fails to link with LNK1104
  while the file sits there, unwritable and undeletable. A timestamped name
  sidesteps it entirely, and launch.ps1 already takes the newest binary present.

  Needs Visual Studio with the C++ workload. No WDK, no driver.
#>

param(
    [switch]$DevLocal
)

$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$out   = Join-Path $here 'bin'
$src   = Join-Path $here 'rosesp.cpp'
$imgui = Join-Path $here 'third_party\imgui'
New-Item -ItemType Directory -Force $out | Out-Null

# Objects go to a per-build directory under bin\obj\. Windows can hold a
# freshly written .obj the same way it holds a fresh .exe - a scanner or the
# indexer takes an exclusive handle and the next cl run dies with C1083
# "Permission denied" on a file nothing is running. A fresh object in a new
# bin\obj\<stamp>\ is never the locked one, so a locked stray can never fail a
# build again - and two builds started in the same second no longer truncate
# each other's objects either. $objDir is created once $stamp exists below.

if (-not (Test-Path (Join-Path $imgui 'imgui.cpp'))) {
    throw "Dear ImGui is missing from $imgui"
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vcvars = $null
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if ($vs) { $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat' }
}
if (-not $vcvars -or -not (Test-Path $vcvars)) {
    $candidates = @(
        'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
    )
    $vcvars = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $vcvars -or -not (Test-Path $vcvars)) { throw 'Visual Studio with VC.Tools.x86.x64 not found' }

$verFile = Join-Path $here 'VERSION'
$ver     = if (Test-Path $verFile) { (Get-Content $verFile -Raw).Trim() } else { '1.0.0' }
Write-Host "== version $ver"

$compile = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /GS /guard:cf /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS'
if ($DevLocal) {
    $compile += ' /DROSESP_DEV_LOCAL_BYPASS'
}
$compile += " /DROSESP_VERSION_STR=\`"$ver\`""
$compile += " /I`"$imgui`" /I`"$imgui\backends`""
$link    = '/link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /MACHINE:X64 /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /DEBUG:NONE user32.lib gdi32.lib dwmapi.lib psapi.lib advapi32.lib d3d11.lib dxgi.lib winhttp.lib bcrypt.lib shell32.lib ole32.lib windowscodecs.lib'

$imguiSrc = @(
    'imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp', 'backends\imgui_impl_dx11.cpp'
) | ForEach-Object { "`"$imgui\$_`"" }
$sources = @("`"$src`"") + $imguiSrc

# The linked image must be a name nothing else can already own. A scanner or the
# indexer can hold a freshly written exe for minutes after the process is gone,
# and linking to that name fails with LNK1104 while the file sits there. A stamp
# makes every build a new file; launch.ps1 takes the newest one present.
$stamp = Get-Date -Format 'HHmmss'
$objDir = Join-Path $out ('obj\' + $stamp)
New-Item -ItemType Directory -Force $objDir | Out-Null
$name  = 'rosesp_' + $ver + '_' + $stamp + '.exe'
$fe    = Join-Path $out $name
$logFile = Join-Path $out ('build_' + $stamp + '.log')

# The icon resource has to be compiled before the link, and rc.exe lives in the
# Windows SDK that vcvars64.bat puts on PATH. A .res is a link input like an
# .obj, so it goes in the same command.
$rcFile = Join-Path $here 'rosesp.rc'
$resFile = Join-Path $objDir 'rosesp.res'
$rcStep = "rc /nologo /fo `"$resFile`" `"$rcFile`" && "

$cmd  = "call `"$vcvars`" >nul 2>&1 && $rcStep cl $compile $($sources -join ' ') `"$resFile`" /Fo:`"$objDir\\`" /Fe:`"$fe`" $link > `"$logFile`" 2>&1"

Write-Host '== rosep'
cmd /c $cmd
if ($LASTEXITCODE -ne 0) {
    if (Test-Path $logFile) { Get-Content $logFile | Select-Object -Last 60 | ForEach-Object { Write-Host $_ } }
    throw "build failed with exit $LASTEXITCODE  (full log: $logFile)"
}
if (Test-Path $logFile) { Get-Content $logFile | Select-Object -Last 8 | ForEach-Object { Write-Host $_ } }

Get-ChildItem $out -Filter 'rosesp_*.exe' | Sort-Object LastWriteTime -Descending |
    Select-Object -Skip 3 | Remove-Item -Force -ErrorAction SilentlyContinue

Get-ChildItem $fe |
    Select-Object Name, @{ N = 'KB'; E = { [math]::Round($_.Length / 1KB, 1) } } |
    Format-Table -AutoSize