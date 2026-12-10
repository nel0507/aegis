<#
  build-tests.ps1 - builds and runs the pure-helper tests.

    .\build-tests.ps1

  No game, no injection, no admin. The tests exercise rosesp_logic.hpp only.
#>
$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
$src  = Join-Path $here 'logic_tests.cpp'
$exe  = Join-Path $here 'logic_tests.exe'

$vcvars = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw 'vcvars64.bat not found' }

Push-Location $here
try {
  $flags = '/nologo /std:c++17 /EHsc /O2 /W4 /permissive- /MT'
  $cmd = "call `"$vcvars`" >nul 2>&1 && cl $flags /Fe:`"$exe`" `"$src`""
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) { throw "test build failed with exit $LASTEXITCODE" }

  & $exe
  if ($LASTEXITCODE -ne 0) { throw "tests failed with exit $LASTEXITCODE" }
}
finally {
  Pop-Location
}
