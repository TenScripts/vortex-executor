param(
    [Parameter(Mandatory = $true)][string]$BinDir,
    [Parameter(Mandatory = $true)][string]$VortexExe
)

# Optional end-to-end check against the real Vortex client.  The workflow runs
# this only when the VORTEX_WIN_TOKEN secret can download Vortex.exe from the
# private TenScripts/vortex-win repository.  A Windows runner has a desktop and
# a WARP display adapter, but no hardware GPU; if Vortex's renderer refuses to
# start, the logs from %LOCALAPPDATA%\Vortex\logs are printed for diagnosis.

$ErrorActionPreference = 'Stop'

function Assert-True([bool]$Condition, [string]$What, [string]$Detail = '') {
    if ($Condition) { Write-Host "  PASS  $What" }
    else {
        Write-Host "  FAIL  $What"
        if ($Detail) { Write-Host "        $Detail" }
        throw "Test failed: $What"
    }
}

$injector = Join-Path $BinDir 'VxInjector.exe'
$run = Join-Path $BinDir 'VxRun.exe'
$dll = Join-Path $BinDir 'VxDll.dll'
$logDir = Join-Path $env:LOCALAPPDATA 'Vortex\logs'
$vortex = $null

function Show-VortexLogs {
    if (Test-Path $logDir) {
        Get-ChildItem $logDir -File | Sort-Object LastWriteTime -Descending | Select-Object -First 4 | ForEach-Object {
            Write-Host "----- $($_.FullName) -----"
            Get-Content $_.FullName -Tail 80 -ErrorAction SilentlyContinue
        }
    } else {
        Write-Host "No Vortex log directory at $logDir"
    }
}

try {
    Write-Host "test: start Vortex.exe"
    $vortex = Start-Process -FilePath $VortexExe -PassThru
    $deadline = (Get-Date).AddSeconds(60)
    $windowSeen = $false
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        if ($vortex.HasExited) { break }
        $vortex.Refresh()
        if ($vortex.MainWindowHandle -ne [IntPtr]::Zero) { $windowSeen = $true; break }
    }
    if ($vortex.HasExited) {
        Show-VortexLogs
        throw "Vortex.exe exited before a window appeared (exit code $($vortex.ExitCode))"
    }
    Assert-True (-not $vortex.HasExited) "Vortex.exe is running (PID $($vortex.Id))"
    Write-Host "  INFO  main window seen: $windowSeen; waiting 8 seconds for the menu and Luau VM"

    Start-Sleep -Seconds 8
    if ($vortex.HasExited) {
        Show-VortexLogs
        throw "Vortex.exe exited while waiting for the main menu"
    }

    Write-Host "test: inject VxDll.dll into Vortex.exe"
    $injectText = & $injector --pid $vortex.Id --dll $dll --wait 2 2>&1 | Out-String
    $injectCode = $LASTEXITCODE
    $injectText = $injectText.Trim() -replace "`r`n", "`n"
    Write-Host $injectText
    Assert-True ($injectCode -eq 0 -and $injectText -match 'INJECT_OK') "manual map and worker heartbeat succeed on Vortex" $injectText
    Assert-True (-not $vortex.HasExited) "Vortex is still alive after injection"

    Write-Host "test: run print('hello') and executor basics in Vortex"
    $hello = (& $run --pid $vortex.Id --script 'print("hello")' 2>&1 | Out-String) -replace "`r`n", "`n"
    Assert-True ($LASTEXITCODE -eq 0 -and $hello -match '(?m)^hello$') "print('hello') runs inside Vortex" $hello
    Assert-True (-not $vortex.HasExited) "Vortex is still alive after running print"

    $basics = @'
print("hello")
warn("careful")
local name, ver = identifyexecutor()
print("id", name, ver)
getgenv().n = 7
local f = loadstring("return 6 * 7")
print("load", f())
local P = game:GetService("Players")
print("players", P.Name, #P:GetPlayers(), P.LocalPlayer and P.LocalPlayer.Name)
local part = Instance.new("Part")
part.Name = "VxPart"
part.Parent = game.Workspace
print("part", part.Name, part:IsA("BasePart"), game.Workspace:FindFirstChild("VxPart") == part)
error("expected failure")
'@
    $script = Join-Path $env:TEMP 'vx_vortex_basics.luau'
    [IO.File]::WriteAllText($script, $basics, [Text.UTF8Encoding]::new($false))
    $out = (& $run --pid $vortex.Id --file $script 2>&1 | Out-String) -replace "`r`n", "`n"
    $code = $LASTEXITCODE
    Write-Host $out.Trim()
    Assert-True ($code -eq 2) "the final error() returns ERROR" $out
    Assert-True ($out -match '(?m)^hello$') "print works in Vortex" $out
    Assert-True ($out -match '(?m)^\[WARN\] careful$') "warn works in Vortex" $out
    Assert-True ($out -match '(?m)^id Vortex 0\.12\.0$') "identifyexecutor works in Vortex" $out
    Assert-True ($out -match '(?m)^load 42$') "loadstring works in Vortex" $out
    Assert-True ($out -match '(?m)^players Players 1 LocalPlayer$') "Players service works in Vortex" $out
    Assert-True ($out -match '(?m)^part VxPart true true$') "Instance.new works in Vortex" $out
    Assert-True (-not $vortex.HasExited) "Vortex is still alive after an error"

    $again = (& $run --pid $vortex.Id --script 'print("again", getgenv().n)' 2>&1 | Out-String) -replace "`r`n", "`n"
    Assert-True ($LASTEXITCODE -eq 0 -and $again -match '(?m)^again 7$') "Vortex runs a second script after the error" $again

    $loopOk = $true
    for ($i = 0; $i -lt 6; $i++) {
        $r = (& $run --pid $vortex.Id --script "print('loop $i')" 2>&1 | Out-String) -replace "`r`n", "`n"
        if ($LASTEXITCODE -ne 0 -or $r -notmatch "loop $i") { $loopOk = $false }
    }
    Assert-True $loopOk "six more scripts run without restarting Vortex"
    Assert-True (-not $vortex.HasExited) "Vortex is still alive at the end of the test"
} finally {
    if ($vortex -and -not $vortex.HasExited) {
        Stop-Process -Id $vortex.Id -Force -ErrorAction SilentlyContinue
        try { $vortex.WaitForExit(5000) | Out-Null } catch {}
    }
    if (Test-Path (Join-Path $env:TEMP 'vx_vortex_basics.luau')) {
        Remove-Item -Force (Join-Path $env:TEMP 'vx_vortex_basics.luau') -ErrorAction SilentlyContinue
    }
}

Write-Host "ALL VORTEX END-TO-END TESTS PASSED"
