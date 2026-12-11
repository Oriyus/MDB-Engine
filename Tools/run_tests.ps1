# Runs the test scripts of the Examples project (Examples/Assets/Scripts/*_test.lua) in the editor, one after another,
# and reports what passed and failed.
#
#   powershell -ExecutionPolicy Bypass -File Tools/run_tests.ps1 [-Config Debug|Release] [-Filter "ui_*,save_test"] [-Timeout 150] [-Renderer vulkan|opengl]
#
# Each test script's header says how to run it ("MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/x.lua",
# "MDB_SAVE_DIR=<folder>"): those variables are read from its first comment lines, so a new test needs nothing here.
# <folder> becomes a fresh folder per test. MDB_PROJECT=Examples and MDB_WINDOWED=1 are always set; -Renderer sets
# MDB_RENDERER for every test (the editor's graphics API; other MDB_* variables of the calling shell are cleared).
#
# A test has finished when it logs "<name>: N passed, M failed" or "<name>: done" (the editor is then closed). It
# fails on any "<name>: FAIL" line, a failed count above 0, a script error naming it, no PASS line at all, or no end
# within -Timeout seconds. Logs: build/test-logs/<name>.txt. Exit code 0 when everything passed, 1 otherwise.
param(
    [string]$Config = "Debug",
    [string]$Filter = "*",
    [int]$Timeout = 150,
    [string]$Exe = "",
    [string]$Renderer = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "build\bin\$Config\MDBEditor.exe" }
if (-not (Test-Path $Exe)) { Write-Host "No editor at $Exe (build it first: cmake --build build --config $Config)"; exit 2 }

$scriptDir = Join-Path $root "Examples\Assets\Scripts"
$patterns = $Filter -split "," | ForEach-Object { $_.Trim() } | Where-Object { $_ }   # (several: "a_test,b_*")
$tests = Get-ChildItem $scriptDir -Filter "*_test.lua" | Where-Object { $n = $_.BaseName; @($patterns | Where-Object { $n -like $_ }).Count -gt 0 } | Sort-Object Name
if (-not $tests) { Write-Host "No test scripts match '$Filter'"; exit 2 }
$logDir = Join-Path $root "build\test-logs"
New-Item -ItemType Directory -Force $logDir | Out-Null

function Clear-TestEnv {
    Get-ChildItem Env: | Where-Object { $_.Name -like "MDB_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
}

function Read-Log([string]$path) {
    # The editor keeps the file open for writing: open it shared
    try {
        $fs = [System.IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
        try { return (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
    } catch { return "" }
}

$results = @()
$start = Get-Date
Write-Host ("Running {0} test(s) with {1}{2}" -f $tests.Count, $Exe, $(if ($Renderer) { " ($Renderer)" } else { "" }))
foreach ($t in $tests) {
    $name = $t.BaseName
    # The run line: every MDB_X=value in the header's comment lines (it may wrap)
    $header = (Get-Content $t.FullName -TotalCount 20) | Where-Object { $_ -match '^\s*--' }
    $vars = [ordered]@{}
    foreach ($m in [regex]::Matches(($header -join ' '), 'MDB_[A-Z0-9_]+=[^\s]+')) {
        $kv = $m.Value.Split('=', 2)
        $vars[$kv[0]] = $kv[1].TrimEnd(',', ')', '.')
    }
    if (-not $vars.Contains('MDB_TEST_SCRIPT')) {
        $results += [pscustomobject]@{ Test = $name; Result = "SKIP"; Passed = 0; Failed = 0; Seconds = 0; Note = "no run line in its header" }
        continue
    }
    $saveDir = Join-Path $logDir "$name-saves"
    if (Test-Path $saveDir) { Remove-Item -Recurse -Force $saveDir }

    Clear-TestEnv
    $env:MDB_PROJECT = "Examples"
    $env:MDB_WINDOWED = "1"
    $env:MDB_QUIT_AFTER = [string]($Timeout + 10)        # a safety net: the runner closes it sooner
    if ($Renderer) { $env:MDB_RENDERER = $Renderer }
    foreach ($k in $vars.Keys) {
        $v = $vars[$k]
        if ($v -eq '<folder>') { $v = $saveDir }
        Set-Item "Env:$k" $v
    }
    $log = Join-Path $logDir "$name.txt"
    $began = Get-Date
    $p = Start-Process -FilePath $Exe -WorkingDirectory (Split-Path $Exe) -RedirectStandardOutput $log `
        -RedirectStandardError "$log.err" -PassThru
    Clear-TestEnv

    $endPattern = [regex]::Escape($name) + ': (\d+) passed, (\d+) failed|' + [regex]::Escape($name) + ': done'
    $finished = $false
    while (-not $p.HasExited -and ((Get-Date) - $began).TotalSeconds -lt $Timeout) {
        Start-Sleep -Milliseconds 300
        if ((Read-Log $log) -match $endPattern) { $finished = $true; break }
    }
    if (-not $p.HasExited) {
        Start-Sleep -Milliseconds 300                     # let the last lines land
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
        $p.WaitForExit(5000) | Out-Null
    }
    $text = Read-Log $log
    if (-not $finished) { $finished = $text -match $endPattern }
    $seconds = [math]::Round(((Get-Date) - $began).TotalSeconds, 1)

    $passLines = ([regex]::Matches($text, [regex]::Escape($name) + ': PASS')).Count
    $failLines = [regex]::Matches($text, '[^\r\n]*' + [regex]::Escape($name) + ': FAIL[^\r\n]*')
    $errors = [regex]::Matches($text, '[^\r\n]*\[script\][^\r\n]*' + [regex]::Escape($name) + '\.lua[^\r\n]*')
    $summary = [regex]::Match($text, [regex]::Escape($name) + ': (\d+) passed, (\d+) failed')
    $passed = if ($summary.Success) { [int]$summary.Groups[1].Value } else { $passLines }
    $failed = if ($summary.Success) { [int]$summary.Groups[2].Value } else { $failLines.Count }

    $note = ""
    if (-not $finished) { $result = "TIMEOUT"; $note = "no end line within $Timeout s" }
    elseif ($errors.Count -gt 0) { $result = "FAIL"; $note = "script error" }
    elseif ($failed -gt 0 -or $failLines.Count -gt 0) { $result = "FAIL" }
    elseif ($passed -eq 0) { $result = "FAIL"; $note = "no checks passed" }
    else { $result = "PASS" }

    $results += [pscustomobject]@{ Test = $name; Result = $result; Passed = $passed; Failed = $failed; Seconds = $seconds; Note = $note }
    $color = if ($result -eq "PASS") { "Green" } else { "Red" }
    Write-Host ("{0,-26} {1,-7} {2,3} passed {3,3} failed {4,6} s  {5}" -f $name, $result, $passed, $failed, $seconds, $note) -ForegroundColor $color
    if ($result -ne "PASS") {
        foreach ($l in $failLines) { Write-Host ("    " + $l.Value.Trim()) }
        foreach ($l in $errors) { Write-Host ("    " + $l.Value.Trim()) }
        Write-Host "    log: $log"
    }
}

$bad = @($results | Where-Object { $_.Result -ne "PASS" -and $_.Result -ne "SKIP" })
$checks = ($results | Measure-Object -Property Passed -Sum).Sum
$total = [math]::Round(((Get-Date) - $start).TotalSeconds)
Write-Host ""
if ($bad.Count -eq 0) {
    Write-Host ("All {0} tests passed ({1} checks) in {2} s" -f @($results | Where-Object { $_.Result -eq "PASS" }).Count, $checks, $total) -ForegroundColor Green
    exit 0
}
Write-Host ("{0} of {1} tests did not pass: {2}" -f $bad.Count, $results.Count, (($bad | ForEach-Object { $_.Test }) -join ", ")) -ForegroundColor Red
exit 1
