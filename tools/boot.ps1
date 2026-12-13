# Rebuilds BurnoutCrash.exe, runs it muted for a few seconds and prints the log
# from the main thread's start. Usage: tools\boot.ps1 [seconds] [-NoBuild]
param([int]$Seconds = 30, [switch]$NoBuild)
$r = Split-Path $PSScriptRoot -Parent
if (-not $NoBuild) {
    & cmd /c "`"$r\tools\build.bat`"" > "$r\work\build_game.log" 2>&1
    if ($LASTEXITCODE -ne 0) {
        "BUILD FAILED"
        Get-Content "$r\work\build_game.log" | Select-String "error|FAILED" | Select-Object -First 20
        exit 1
    }
}
$env:BURNOUT_MUTE = "1"
$p = Start-Process -FilePath "$r\build\game\BurnoutCrash.exe" -ArgumentList "`"$r\game`"" `
    -WorkingDirectory "$r\build\game" -PassThru -RedirectStandardError "$r\work\boot.err"
$null = $p.WaitForExit($Seconds * 1000)
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; "-- still running after $Seconds s (stopped)" }
else { "-- exited with code $($p.ExitCode)" }
$log = Get-Content "$r\build\game\userdata\burnout.log"
$start = ($log | Select-String -SimpleMatch "started main thread" | Select-Object -First 1).LineNumber
if (-not $start) { $start = 1 }
$log | Select-Object -Skip ($start - 1) | Where-Object { $_ -notmatch "XexGetModuleHandle\('(xam\.xex|xboxkrnl\.exe)'\)" } | Select-Object -First 120
