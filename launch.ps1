<#
  launch.ps1 - start the ESP elevated, then leave it running while you play.

    .\launch.ps1                one hour, default process
    .\launch.ps1 -Minutes 30
    .\launch.ps1 -Process other.exe
    .\launch.ps1 -Pin            paint over every window (screenshot checks)
    .\launch.ps1 -Force -Pin    force-start + pin overlay over all windows (verification only)

  The overlay needs SeDebugPrivilege, and ros64.exe carries a DACL that denies
  PROCESS_VM_READ even to Administrators. Elevation alone is not enough: the
  privilege has to be explicitly enabled, which means the process must start
  elevated. Doing that through the PalaceLabProbe scheduled task avoids a UAC
  prompt every time.

  Stop it early with: schtasks /end /tn PalaceLabProbe
#>

param(
    [int]    $Minutes = 60,
    [string] $Process = 'ros64.exe',
    [switch] $Menu,
    [switch] $Force,
    [switch] $Pin,
    [switch] $WithUpdate
)

$ErrorActionPreference = 'Stop'

$here  = $PSScriptRoot
# The build falls back to a second name when the first is locked by whatever
# still holds a handle on it, so the launcher takes the newest binary present
# instead of a fixed path.
$exe = Get-ChildItem (Join-Path $here 'bin') -Filter 'rosesp*.exe' -ErrorAction SilentlyContinue |
       Sort-Object LastWriteTime -Descending |
       Select-Object -First 1 -ExpandProperty FullName
if (-not $exe) { $exe = Join-Path $here 'bin\rosesp.exe' }
$task  = 'PalaceLabProbe'
$root   = Split-Path (Split-Path $here -Parent) -Parent
$jobDir = Join-Path $root 'projects\rosdump'
$jobTxt = Join-Path $jobDir 'job.txt'
$log    = Join-Path $jobDir 'job.log'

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
$extra = ''
if (-not $WithUpdate) { $extra += ' --no-update' }
if ($Menu)  { $extra += ' --menu' }
if ($Force) { $extra += ' --force' }
# -Pin is the deliberate paint-over-everything switch for verification runs.
# -Force only means "start and stay up without the game"; it must not disable
# the foreground gate, or the overlay floats over every other window.
if ($Pin)   { $extra += ' --pin' }
$line = "$exe --seconds $seconds$extra $Process"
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
Write-Host "running for $Minutes minute(s).  Insert/F4 menu  F1 toggle  F2 all/one  F12 quit"
Write-Host "stop early:  schtasks /end /tn $task"
