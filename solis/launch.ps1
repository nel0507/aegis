<#
  launch.ps1 - start the ESP elevated, then leave it running while you play.

    .\launch.ps1                one hour, default process
    .\launch.ps1 -Minutes 30
    .\launch.ps1 -Process other.exe

  The overlay needs SeDebugPrivilege, and ros64.exe carries a DACL that denies
  PROCESS_VM_READ even to Administrators. Elevation alone is not enough: the
  privilege has to be explicitly enabled, which means the process must start
  elevated. Doing that through the PalaceLabProbe scheduled task avoids a UAC
  prompt every time.

  Stop it early with: schtasks /end /tn PalaceLabProbe
#>

param(
    [int]    $Minutes = 60,
    [string] $Process = 'ros64.exe'
)

$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
# One binary now: build.ps1 links to a temp name and moves it over
# client_runtime.exe, so the launcher takes the fixed path and falls back to
# whatever older name is present.
$exe = Join-Path $here 'bin\client_runtime.exe'
if (-not (Test-Path $exe)) {
    $exe = Get-ChildItem (Join-Path $here 'bin') -Filter 'solis_*.exe' -ErrorAction SilentlyContinue |
           Sort-Object LastWriteTime -Descending |
           Select-Object -First 1 -ExpandProperty FullName
}
if (-not $exe) {
    $exe = Get-ChildItem (Join-Path $here 'bin') -Filter 'rosesp*.exe' -ErrorAction SilentlyContinue |
           Sort-Object LastWriteTime -Descending |
           Select-Object -First 1 -ExpandProperty FullName
}
if (-not $exe) { $exe = Join-Path $here 'bin\solis.exe' }
$task   = 'PalaceLabProbe'
$lab    = (Resolve-Path (Join-Path $here '..\..')).Path
$jobDir = Join-Path $lab 'Projects\rosdump'
$jobTxt = Join-Path $jobDir 'job.txt'
$log    = Join-Path $lab 'Workspace\ros\out\job.log'

if (-not (Test-Path $exe)) {
    throw "rosesp.exe not found at $exe - run build.ps1 first"
}

# One instance only. A task that is still running silently refuses every later
# trigger, and the failure looks exactly like a broken overlay.
schtasks /query /tn $task /fo LIST 2>$null | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "scheduled task '$task' is not registered - run bootstrap.ps1 once, elevated"
}
schtasks /end /tn $task 2>$null | Out-Null
Start-Sleep -Milliseconds 300

$seconds = $Minutes * 60
# No --force: the overlay hides itself unless the game owns the foreground, so
# alt-tabbing to a browser leaves the desktop clean.
$line = "$exe --seconds $seconds $Process"
Set-Content -Path $jobTxt -Value $line -NoNewline
Remove-Item $log -ErrorAction SilentlyContinue

schtasks /run /tn $task | Out-Null
Start-Sleep -Seconds 3

if (Test-Path $log) {
    Get-Content $log | Select-Object -First 6
} else {
    Write-Host 'no log yet - the task may still be starting'
}

Write-Host ''
Write-Host "running for $Minutes minute(s).  F1 toggle  F2 all/one  F12 quit"
Write-Host "stop early:  schtasks /end /tn $task"
