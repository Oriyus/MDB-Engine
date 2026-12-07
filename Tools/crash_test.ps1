# Crashes Game.exe on purpose, every way Core/CrashHandler catches, and checks each crash report.
#   powershell -ExecutionPolicy Bypass -File Tools/crash_test.ps1 [-Config Debug|Release] [-Kinds access,abort]
# Each run: MDB_TEST_CRASH=<kind> (the crash at the 60th frame), MDB_CRASH_DIR = a fresh folder, MDB_CRASH_QUIET=1 (no
# message box). A crash passes when the process ends with a non-zero code and the folder holds one <stamp>_crash.txt
# and .dmp, the text has the expected reason, a stack trace naming CrashHandler::TestCrash (PDB beside the exe), the
# context lines and the last log lines. "hang" stops the main thread past MDB_HANG_SECONDS=2: one hang report, and the
# game goes on and quits by itself (exit code 0). Exit code 0 only if every kind passed.
param(
    [string]$Config = "Debug",
    [string[]]$Kinds = @("access", "abort", "terminate", "exception", "stack", "divide", "purecall", "invalid", "hang")
)

$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\bin\$Config\Game.exe"
if (-not (Test-Path $exe)) { Write-Host "No $exe (build the Game first)"; exit 2 }
$work = Join-Path $root "build\crash-test"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force $work | Out-Null

$expect = @{
    access    = "Access violation writing address 0x0"
    abort     = "abort() was called"
    terminate = "std::terminate was called"
    exception = "MDB_TEST_CRASH: an exception nobody catches"
    stack     = "Stack overflow"
    divide    = "Integer divide by zero"
    purecall  = "A pure virtual function was called"
    invalid   = "An invalid parameter was passed"
    hang      = "The main thread hasn't finished a frame"
}

$failures = 0
foreach ($kind in $Kinds) {
    $dir = Join-Path $work $kind
    New-Item -ItemType Directory -Force $dir | Out-Null
    $env:MDB_TEST_CRASH = $kind
    $env:MDB_CRASH_DIR = $dir
    $env:MDB_CRASH_QUIET = "1"
    $env:MDB_HANG_SECONDS = "2"
    $quit = if ($kind -eq "hang") { "12" } else { "40" }
    $log = Join-Path $dir "stdout.txt"
    $argList = "--project `"$root\Examples`" --scene demo.json --windowed --width 640 --height 360 --quit-after $quit"
    $p = Start-Process $exe -ArgumentList $argList -RedirectStandardOutput $log -PassThru -Wait -WindowStyle Minimized
    $code = $p.ExitCode
    $want = if ($kind -eq "hang") { "hang" } else { "crash" }
    $txt = Get-ChildItem $dir -Filter "*_$want.txt" | Select-Object -First 1
    $dmp = Get-ChildItem $dir -Filter "*_$want.dmp" | Select-Object -First 1
    $problems = @()
    if ($kind -eq "hang") { if ($code -ne 0) { $problems += "exit code $code (expected the game to go on and quit)" } }
    elseif ($code -eq 0) { $problems += "exit code 0" }
    if (-not $txt) { $problems += "no report" }
    else {
        $text = Get-Content $txt.FullName -Raw
        if ($text -notmatch [regex]::Escape($expect[$kind])) { $problems += "reason: " + (($text -split "`n")[1]).Trim() }
        if ($text -notmatch "TestCrash|CrashHandler::Heartbeat") { $problems += "no TestCrash frame in the stack" }   # Release may inline TestCrash into Heartbeat
        if ($text -notmatch "Scene: demo.json") { $problems += "no Scene context" }
        if ($text -notmatch "GPU: ") { $problems += "no GPU line" }
        if ($text -notmatch "MDB_TEST_CRASH: crashing now") { $problems += "no log lines" }
        $count = (Get-ChildItem $dir -Filter "*.txt" | Where-Object { $_.Name -ne "stdout.txt" }).Count
        if ($count -ne 1) { $problems += "$count reports" }
    }
    if (-not $dmp) { $problems += "no minidump" }
    elseif ($dmp.Length -lt 10000) { $problems += "minidump of only $($dmp.Length) bytes" }
    $size = if ($dmp) { "{0:N0} KB dump" -f ($dmp.Length / 1KB) } else { "" }
    if ($problems.Count -eq 0) { Write-Host ("{0,-10} PASS   exit 0x{1:X8}  {2}" -f $kind, $code, $size) }
    else { $failures++; Write-Host ("{0,-10} FAIL   exit 0x{1:X8}  {2}" -f $kind, $code, ($problems -join "; ")) }
}
Remove-Item Env:MDB_TEST_CRASH, Env:MDB_CRASH_DIR, Env:MDB_CRASH_QUIET, Env:MDB_HANG_SECONDS -ErrorAction SilentlyContinue
Write-Host ""
if ($failures -eq 0) { Write-Host "All $($Kinds.Count) kinds passed (reports in $work)"; exit 0 }
Write-Host "$failures of $($Kinds.Count) kinds failed (reports in $work)"
exit 1
