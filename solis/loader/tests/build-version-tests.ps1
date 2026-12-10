<#
  tests\build-version-tests.ps1 - builds and runs the self-update comparator tests.
#>
$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
$out   = Join-Path $here 'version_tests.exe'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

Push-Location $here
try {
    $cmd = "call `"$vcvars`" >nul 2>&1 && cl /nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT /I`"$here\..`" /Fe:`"$out`" `"$here\version_tests.cpp`""
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "test build failed with exit $LASTEXITCODE" }
    & $out
    if ($LASTEXITCODE -ne 0) { throw "version tests failed with exit $LASTEXITCODE" }
}
finally {
    Pop-Location
}
