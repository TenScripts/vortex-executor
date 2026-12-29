param(
    [Parameter(Mandatory = $true)][string]$VortexExe,
    [Parameter(Mandatory = $true)][string]$BinDir,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [int]$SettleSeconds = 10
)

# Launches Vortex with the WARP-friendly environment, injects the freshly built
# VxDll.dll, and runs real scripts through VxRun.exe. This records exactly how
# far the executor gets on a runner with no hardware GPU.

$ErrorActionPreference = 'Stop'
$resultDir = Join-Path $OutDir 'attach'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
$report = Join-Path $resultDir 'attach.txt'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$ipcRoot = Join-Path $env:TEMP 'vortex_exec'

$injector = Join-Path $BinDir 'VxInjector.exe'
$runner = Join-Path $BinDir 'VxRun.exe'
$dll = Join-Path $BinDir 'VxDll.dll'
$process = $null

function Log {
    param([string]$Text)
    $Text | Tee-Object -FilePath $report -Append | Out-Host
}

function Save-Shot {
    param([string]$Name)
    try {
        Add-Type -AssemblyName System.Windows.Forms
        Add-Type -AssemblyName System.Drawing
        $bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $bitmap = New-Object System.Drawing.Bitmap $bounds.Width, $bounds.Height
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        try {
            $graphics.CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
            $bitmap.Save((Join-Path $resultDir $Name), [System.Drawing.Imaging.ImageFormat]::Png)
        }
        finally { $graphics.Dispose(); $bitmap.Dispose() }
    } catch { Log "screenshot $Name failed: $($_.Exception.Message)" }
}

function Stop-Vortex {
    Get-Process -Name 'Vortex' -ErrorAction SilentlyContinue | ForEach-Object {
        try { Stop-Process -Id $_.Id -Force -ErrorAction Stop } catch {}
    }
    Start-Sleep -Milliseconds 800
}

function Invoke-Tool {
    param([string]$Label, [string]$Exe, [string[]]$ToolArgs)
    Log "`n$ $Exe $($ToolArgs -join ' ')"
    $lines = @(& $Exe @ToolArgs 2>&1 | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    foreach ($line in $lines) { Log $line }
    Log "[$Label exit=$code]"
    return [pscustomobject]@{ Lines = $lines; Text = ($lines -join "`n"); ExitCode = $code }
}

Set-Content -Path $report -Value "Vortex attach probe - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8

$record = [ordered]@{
    vortex_exe        = $VortexExe
    bin_dir           = $BinDir
    files_present     = $false
    window_seen       = $false
    window_at_s       = $null
    injector_exit     = $null
    injector_output   = ''
    inject_inside     = $false
    hello_exit        = $null
    hello_output      = ''
    game_exit         = $null
    game_output       = ''
    second_hello_exit = $null
    second_hello_out  = ''
    alive_at_end      = $false
    note              = ''
}

try {
    if (-not (Test-Path -LiteralPath $VortexExe)) { throw "Vortex.exe not found: $VortexExe" }
    $missing = @(@($injector, $runner, $dll) | Where-Object { -not (Test-Path -LiteralPath $_) })
    if ($missing.Count -gt 0) {
        $record.note = 'executor build output missing: ' + ($missing -join ', ')
        Log $record.note
        $record | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $resultDir 'summary.json') -Encoding utf8
        return
    }
    $record.files_present = $true
    Log "files:"
    foreach ($file in @($injector, $runner, $dll)) {
        $item = Get-Item -LiteralPath $file
        Log ("  {0}  {1} bytes  sha256={2}" -f $item.FullName, $item.Length, (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant())
    }

    Stop-Vortex
    if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }

    foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
    $env:WGPU_BACKEND = 'dx12'
    $env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
    $env:WGPU_POWER_PREF = 'low'

    $stdout = Join-Path $resultDir 'vortex-stdout.txt'
    $stderr = Join-Path $resultDir 'vortex-stderr.txt'
    $started = Get-Date
    $process = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    Log "started Vortex PID $($process.Id) with WGPU_BACKEND=dx12 WGPU_FORCE_FALLBACK_ADAPTER=1 WGPU_POWER_PREF=low"

    $deadline = $started.AddSeconds(40)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        try { $process.Refresh() } catch {}
        if ($process.HasExited) { break }
        if ($process.MainWindowHandle -ne [IntPtr]::Zero) {
            $record.window_seen = $true
            $record.window_at_s = [math]::Round(((Get-Date) - $started).TotalSeconds, 1)
            Log "Vortex window seen after $($record.window_at_s)s: $($process.MainWindowTitle)"
            break
        }
    }
    if (-not $record.window_seen) {
        $record.note = 'Vortex did not open a window within 40s'
        Log $record.note
        throw $record.note
    }

    Start-Sleep -Seconds $SettleSeconds
    try { $process.Refresh() } catch {}
    if ($process.HasExited) { throw "Vortex exited before injection (exit=$($process.ExitCode))" }
    Log "Vortex still running after ${SettleSeconds}s settle: title='$($process.MainWindowTitle)' responding=$($process.Responding) mem_mb=$([math]::Round($process.WorkingSet64 / 1MB, 1))"
    Save-Shot -Name 'before-inject.png'

    $inj = Invoke-Tool -Label 'inject' -Exe $injector -ToolArgs @('--pid', "$($process.Id)", '--dll', $dll, '--wait', '7')
    $record.injector_exit = $inj.ExitCode
    $record.injector_output = $inj.Text
    $record.inject_inside = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
    Save-Shot -Name 'after-inject.png'

    $ipcPidDir = Join-Path $ipcRoot "$($process.Id)"
    New-Item -ItemType Directory -Force -Path $ipcPidDir | Out-Null

    # Enable the instance-access hook FIRST, so the guard is patched before the self test runs.
    $enHook = Invoke-Tool -Label 'enable-hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--enable-hook')
    Log ($enHook.Text)

    Start-Sleep -Seconds 2

    # Self-test now calls the PATCHED guard (trampoline), so the shim records 3 calls.
    $selfTestTrigger = Join-Path $ipcPidDir 'hook.self_test'
    '1' | Set-Content -Path $selfTestTrigger -Encoding utf8
    $selfTestFile = Join-Path $ipcPidDir 'hook.self_test.txt'
    $stDeadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $stDeadline -and -not (Test-Path -LiteralPath $selfTestFile)) {
        Start-Sleep -Seconds 2
    }
    if (Test-Path -LiteralPath $selfTestFile) {
        Copy-Item -LiteralPath $selfTestFile -Destination (Join-Path $resultDir 'hook.self_test.txt') -Force
        Log '===== hook.self_test.txt ====='
        Get-Content -LiteralPath $selfTestFile | ForEach-Object { Log $_ }
        Log '===== end hook.self_test.txt ====='
    } else {
        Log 'hook.self_test.txt did not appear within 60s'
    }

    Start-Sleep -Seconds 5
    $hookPatchFile = Join-Path $ipcPidDir 'hook_patch.txt'
    if (Test-Path -LiteralPath $hookPatchFile) {
        Copy-Item -LiteralPath $hookPatchFile -Destination (Join-Path $resultDir 'hook_patch.txt') -Force
        Log '===== hook_patch.txt ====='
        Get-Content -LiteralPath $hookPatchFile | ForEach-Object { Log $_ }
        Log '===== end hook_patch.txt ====='
    } else {
        Log 'hook_patch.txt did not appear'
    }

    if ($record.inject_inside) {
        Start-Sleep -Seconds 1
        $hello = Invoke-Tool -Label 'hello' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--script', 'print("hello")')
        $record.hello_exit = $hello.ExitCode
        $record.hello_output = $hello.Text
        Save-Shot -Name 'after-hello.png'

        $repoProbe = Join-Path $PSScriptRoot 'game_probe.luau'
        if (Test-Path -LiteralPath $repoProbe) {
            $probeFile = $repoProbe
            Log "using repo script file: $repoProbe"
        } else {
            $probe = @'
local P = game:GetService("Players")
print("players", P.Name, #P:GetPlayers(), P.LocalPlayer and P.LocalPlayer.Name)
'@
            $probeFile = Join-Path $resultDir 'game_probe.luau'
            Set-Content -LiteralPath $probeFile -Value $probe -Encoding utf8
        }
        $game = Invoke-Tool -Label 'game-probe' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--file', $probeFile)
        $record.game_exit = $game.ExitCode
        $record.game_output = $game.Text
        Save-Shot -Name 'after-game-probe.png'

        # Refresh diag.txt on demand so the artifact carries the latest evidence.
        $diagTrigger = Join-Path $ipcRoot "$($process.Id)\diag.trigger"
        New-Item -ItemType File -Path $diagTrigger -Force | Out-Null
        Start-Sleep -Seconds 2
        $diag = Invoke-Tool -Label 'diag' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--diag')
        $record.game_output = $record.game_output + "`n" + $diag.Text

        # Capture the live Lua state dump (registry, globals, string table, guard fn).
        $dumpLua = Invoke-Tool -Label 'dump-lua' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-lua')
        $record.game_output = $record.game_output + "`n" + $dumpLua.Text
        Set-Content -Path (Join-Path $resultDir 'dump_lua.txt') -Value $dumpLua.Text -Encoding utf8

        # Capture the instance-access hook ring buffer (counts + entries).
        $dumpHook = Invoke-Tool -Label 'dump-hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-hook')
        $record.game_output = $record.game_output + "`n" + $dumpHook.Text
        Set-Content -Path (Join-Path $resultDir 'dump_hook.txt') -Value $dumpHook.Text -Encoding utf8

        # 90 s of activity so the guard (if on the game path) records real instances.
        $treeProbe = Join-Path $PSScriptRoot 'test_tree.luau'
        if (Test-Path -LiteralPath $treeProbe) {
            $treeFile = $treeProbe
            Log "using repo script file: $treeProbe"
        } else {
            $treeFile = $probeFile
        }
        for ($i = 0; $i -lt 9; $i++) {
            $act = Invoke-Tool -Label ("activity-" + $i) -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--file', $treeFile)
            Log ("activity run " + $i + " exit=" + $act.ExitCode)
            Start-Sleep -Seconds 10
        }

        # Dump hook again after activity.
        $dumpHookAfter = Invoke-Tool -Label 'dump-hook-after' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-hook')
        $record.game_output = $record.game_output + "`n" + $dumpHookAfter.Text
        Set-Content -Path (Join-Path $resultDir 'dump_hook_after.txt') -Value $dumpHookAfter.Text -Encoding utf8

        $hello2 = Invoke-Tool -Label 'hello-again' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--script', 'print("hello again")')
        $record.second_hello_exit = $hello2.ExitCode
        $record.second_hello_out = $hello2.Text
    }
    else {
        $record.note = 'injection did not report INJECT_OK'
    }

    try { $process.Refresh(); $record.alive_at_end = (-not $process.HasExited) } catch { $record.alive_at_end = $false }
    Log "Vortex alive at end: $($record.alive_at_end)"

    $ipcOut = Join-Path $resultDir 'ipc'
    New-Item -ItemType Directory -Force -Path $ipcOut | Out-Null
    if ($process) {
        $pidDir = Join-Path $ipcRoot "$($process.Id)"
        if (Test-Path -LiteralPath $pidDir) { Copy-Item -Path (Join-Path $pidDir '*') -Destination $ipcOut -Force -ErrorAction SilentlyContinue }
    }
    $logsOut = Join-Path $resultDir 'vortex-logs'
    if (Test-Path -LiteralPath (Join-Path $appData 'logs')) { Copy-Item -LiteralPath (Join-Path $appData 'logs') -Destination $logsOut -Recurse -Force -ErrorAction SilentlyContinue }
}
catch {
    if (-not $record.note) { $record.note = $_.Exception.Message }
    Log "ERROR: $($_.Exception.Message)"
}
finally {
    Stop-Vortex
    $record | ConvertTo-Json -Depth 6 | Set-Content -Path (Join-Path $resultDir 'summary.json') -Encoding utf8
    Log "`nATTACH_SUMMARY window=$($record.window_seen) inject=$($record.injector_exit) inject_ok=$($record.inject_inside) hello=$($record.hello_exit) game=$($record.game_exit) alive=$($record.alive_at_end)"
}
