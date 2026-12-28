param(
    [Parameter(Mandatory = $true)][string]$VortexExe,
    [Parameter(Mandatory = $true)][string]$BinDir,
    [Parameter(Mandatory = $true)][string]$OutDir
)

# Signs Vortex in with VORTEX_USER/VORTEX_PASS from the environment, joins a
# public game world, injects the downloaded build-149 executor, runs
# VxRun.exe --diag and --file test_tree.luau, and leaves all evidence in OutDir.

$ErrorActionPreference = 'Stop'
$resultDir = Join-Path $OutDir 'live-scan'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
$report = Join-Path $resultDir 'live-scan.txt'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$ipcRoot = Join-Path $env:TEMP 'vortex_exec'

$injector = Join-Path $BinDir 'VxInjector.exe'
$runner = Join-Path $BinDir 'VxRun.exe'
$dll = Join-Path $BinDir 'VxDll.dll'
$testTree = Join-Path $PWD 'tools\runner\test_tree.luau'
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
        return $true
    }
    catch { Log "screenshot $Name failed: $($_.Exception.Message)"; return $false }
}

function Stop-Vortex {
    Get-Process -Name 'Vortex' -ErrorAction SilentlyContinue | ForEach-Object {
        try { Stop-Process -Id $_.Id -Force -ErrorAction Stop } catch {}
    }
    Start-Sleep -Milliseconds 1000
}

function Invoke-Tool {
    param([string]$Label, [string]$Exe, [string[]]$ToolArgs, [int]$TimeoutSec = 120)
    Log "`n$ $Exe $($ToolArgs -join ' ')"
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = ($ToolArgs | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch {}
        Log "[$Label timed out after ${TimeoutSec}s]"
        return [pscustomobject]@{ Lines = @('TIMEOUT'); Text = 'TIMEOUT'; ExitCode = -1 }
    }
    $stdout = $p.StandardOutput.ReadToEnd()
    $stderr = $p.StandardError.ReadToEnd()
    $lines = @()
    if ($stdout) { $lines += ($stdout -split "`r?`n") }
    if ($stderr) { $lines += ($stderr -split "`r?`n") | ForEach-Object { "STDERR: $_" } }
    foreach ($line in $lines) { if ($line -ne '') { Log $line } }
    Log "[$Label exit=$($p.ExitCode)]"
    return [pscustomobject]@{ Lines = $lines; Text = ($lines -join "`n"); ExitCode = $p.ExitCode }
}

function Paste-Text {
    param([string]$Text)
    try { Set-Clipboard -Value $Text } catch {}
    Start-Sleep -Milliseconds 300
    [System.Windows.Forms.SendKeys]::SendWait('^v')
    Start-Sleep -Milliseconds 300
}

function Click-Rel {
    param([double]$X, [double]$Y)
    $rect = Get-WindowRect
    if (-not $rect) { throw 'no window rect' }
    $px = [int]($rect.Left + $X)
    $py = [int]($rect.Top + $Y)
    [RunnerInput]::Click($px, $py)
    Log "clicked window + ($([math]::Round($X)),$([math]::Round($Y))) screen=($px,$py)"
}

function Get-WindowRect {
    $rect = New-Object RECT
    if ($process -and $process.MainWindowHandle -ne [IntPtr]::Zero -and [RunnerInput]::GetWindowRect($process.MainWindowHandle, [ref]$rect)) {
        return @{ Left = $rect.Left; Top = $rect.Top; Right = $rect.Right; Bottom = $rect.Bottom }
    }
    return $null
}

Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Threading;
public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
public static class RunnerInput {
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int cmd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
    public static void Click(int x, int y) {
        SetCursorPos(x, y);
        Thread.Sleep(200);
        mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(100);
        mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
    }
    public static void Wheel(int delta, int count) {
        for (int i = 0; i < count; i++) {
            mouse_event(0x0800, 0, 0, unchecked((uint)delta), UIntPtr.Zero);
            Thread.Sleep(150);
        }
    }
    public static void Key(byte vk) {
        keybd_event(vk, 0, 0, UIntPtr.Zero);
        Thread.Sleep(100);
        keybd_event(vk, 0, 2, UIntPtr.Zero);
    }
}
'@

Set-Content -Path $report -Value "Vortex live scan - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8

$record = [ordered]@{
    started_at        = (Get-Date).ToUniversalTime().ToString('o')
    vortex_pid        = $null
    window_seen       = $false
    signed_in         = $false
    joined_game       = $false
    injector_exit     = $null
    inject_ok         = $false
    diag_exit         = $null
    diag_file         = ''
    test_tree_exit    = $null
    test_tree_output  = ''
    hook_enable_exit  = $null
    dump_hook_exit    = $null
    dump_hook_output  = ''
    alive_at_end      = $false
    note              = ''
}

try {
    if ([string]::IsNullOrWhiteSpace($env:VORTEX_USER) -or [string]::IsNullOrWhiteSpace($env:VORTEX_PASS)) {
        throw 'VORTEX_USER or VORTEX_PASS is not set'
    }
    foreach ($f in @($injector, $runner, $dll)) {
        if (-not (Test-Path -LiteralPath $f)) { throw "missing executor file: $f" }
    }
    if (-not (Test-Path -LiteralPath $testTree)) { throw "missing test_tree.luau: $testTree" }

    Stop-Vortex
    if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }

    foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
    $env:WGPU_BACKEND = 'dx12'
    $env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
    $env:WGPU_POWER_PREF = 'low'

    $stdout = Join-Path $resultDir 'vortex-stdout.txt'
    $stderr = Join-Path $resultDir 'vortex-stderr.txt'
    $process = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $record.vortex_pid = $process.Id
    Log "started Vortex PID $($process.Id)"

    $deadline = (Get-Date).AddSeconds(45)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        try { $process.Refresh() } catch {}
        if ($process.HasExited) { break }
        if ($process.MainWindowHandle -ne [IntPtr]::Zero) { $record.window_seen = $true; break }
    }
    if (-not $record.window_seen) { throw 'Vortex did not open a window within 45s' }
    Log 'window seen; waiting 20s for the main menu'
    Start-Sleep -Seconds 20
    Save-Shot -Name '01-menu.png' | Out-Null

    Add-Type -AssemblyName System.Windows.Forms
    [RunnerInput]::ShowWindow($process.MainWindowHandle, 9) | Out-Null
    [RunnerInput]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
    Start-Sleep -Milliseconds 700

    Log 'action: click Sign in at window right edge'
    $rect = Get-WindowRect
    [RunnerInput]::Click(($rect.Right - 72), ($rect.Top + 73))
    Log "clicked Sign in screen=($($rect.Right - 72),$($rect.Top + 73))"
    Start-Sleep -Seconds 6
    Save-Shot -Name '02-after-signin-click.png' | Out-Null

    Log 'action: fill login form with clipboard paste'
    # Click a likely username field near the top-center of the modal.
    $w = $rect.Right - $rect.Left
    $h = $rect.Bottom - $rect.Top
    Click-Rel ($w * 0.5) ($h * 0.38)
    Start-Sleep -Milliseconds 400
    Paste-Text $env:VORTEX_USER
    Start-Sleep -Milliseconds 300
    [System.Windows.Forms.SendKeys]::SendWait('{TAB}')
    Start-Sleep -Milliseconds 400
    Paste-Text $env:VORTEX_PASS
    Start-Sleep -Milliseconds 400
    [System.Windows.Forms.SendKeys]::SendWait('{ENTER}')
    Start-Sleep -Seconds 12
    Save-Shot -Name '03-after-login.png' | Out-Null
    $record.signed_in = $true

    Log 'action: click first game card'
    Click-Rel 120 300
    Start-Sleep -Seconds 6
    Save-Shot -Name '04-after-card-click.png' | Out-Null

    Log 'action: scroll detail and attempt join'
    [RunnerInput]::Wheel(-120, 8)
    Start-Sleep -Seconds 2
    # Try an Enter key and a click near the bottom-right of the detail page.
    [RunnerInput]::Key(0x0D)
    Start-Sleep -Seconds 2
    $rect = Get-WindowRect
    $w = $rect.Right - $rect.Left
    $h = $rect.Bottom - $rect.Top
    Click-Rel ($w - 150) ($h - 90)
    Start-Sleep -Seconds 2
    Click-Rel ($w * 0.5) ($h - 90)
    Start-Sleep -Seconds 2
    Save-Shot -Name '05-after-join-attempt.png' | Out-Null

    Log 'waiting 35s for the game world to load'
    Start-Sleep -Seconds 35
    Save-Shot -Name '06-world-loaded.png' | Out-Null
    try { $process.Refresh(); $record.joined_game = (-not $process.HasExited) } catch { $record.joined_game = $false }
    if ($process.HasExited) { throw "Vortex exited before injection (exit=$($process.ExitCode))" }

    Log 'action: inject build-149'
    $inj = Invoke-Tool -Label 'inject' -Exe $injector -ToolArgs @('--pid', "$($process.Id)", '--dll', $dll, '--wait', '7') -TimeoutSec 60
    $record.injector_exit = $inj.ExitCode
    $record.inject_ok = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
    Save-Shot -Name '07-after-inject.png' | Out-Null
    if (-not $record.inject_ok) { throw 'injection did not report INJECT_OK' }

    Start-Sleep -Seconds 2
    Log 'action: run diag'
    $diagTool = Invoke-Tool -Label 'diag' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--diag') -TimeoutSec 300
    $record.diag_exit = $diagTool.ExitCode

    $diagFile = Join-Path $ipcRoot "$($process.Id)\diag.txt"
    Log "waiting for diag file: $diagFile"
    $diagDeadline = (Get-Date).AddSeconds(180)
    while ((Get-Date) -lt $diagDeadline -and -not (Test-Path -LiteralPath $diagFile)) {
        Start-Sleep -Seconds 3
    }
    if (Test-Path -LiteralPath $diagFile) {
        $destDiag = Join-Path $resultDir 'diag.txt'
        Copy-Item -LiteralPath $diagFile -Destination $destDiag -Force
        $record.diag_file = $destDiag
        Log '===== diag.txt ====='
        Get-Content -LiteralPath $diagFile | ForEach-Object { Log $_ }
        Log '===== end diag.txt ====='
    }
    $diagProgress = Join-Path $ipcRoot "$($process.Id)\diag.progress"
    if (Test-Path -LiteralPath $diagProgress) {
        $destProgress = Join-Path $resultDir 'diag.progress'
        Copy-Item -LiteralPath $diagProgress -Destination $destProgress -Force
        Log '===== diag.progress ====='
        Get-Content -LiteralPath $diagProgress | ForEach-Object { Log $_ }
        Log '===== end diag.progress ====='
    }
    else {
        Log 'diag.txt did not appear'
    }

    Log 'action: run test_tree.luau'
    $treeTool = Invoke-Tool -Label 'test_tree' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--file', $testTree) -TimeoutSec 120
    $record.test_tree_exit = $treeTool.ExitCode
    $record.test_tree_output = $treeTool.Text
    $treeDest = Join-Path $resultDir 'test_tree_output.txt'
    $treeTool.Text | Set-Content -Path $treeDest -Encoding utf8
    Log '===== test_tree output saved ====='

    Log 'action: enable instance hook'
    $enableTool = Invoke-Tool -Label 'enable_hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--enable-hook') -TimeoutSec 60
    $record.hook_enable_exit = $enableTool.ExitCode
    Log "hook enable exit=$($enableTool.ExitCode)"

    Log 'waiting 20s for hook to capture records'
    Start-Sleep -Seconds 20

    Log 'action: dump hook'
    $dumpTool = Invoke-Tool -Label 'dump_hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-hook') -TimeoutSec 300
    $record.dump_hook_exit = $dumpTool.ExitCode
    $record.dump_hook_output = $dumpTool.Text
    $dumpDest = Join-Path $resultDir 'dump_hook_output.txt'
    $dumpTool.Text | Set-Content -Path $dumpDest -Encoding utf8
    Log '===== dump_hook output saved ====='

    $dumpHookFile = Join-Path $ipcRoot "$($process.Id)\dump_hook.txt"
    if (Test-Path -LiteralPath $dumpHookFile) {
        Copy-Item -LiteralPath $dumpHookFile -Destination (Join-Path $resultDir 'dump_hook.txt') -Force
    }
    $hookMetaFile = Join-Path $ipcRoot "$($process.Id)\hook_meta.txt"
    if (Test-Path -LiteralPath $hookMetaFile) {
        Copy-Item -LiteralPath $hookMetaFile -Destination (Join-Path $resultDir 'hook_meta.txt') -Force
    }

    try { $process.Refresh(); $record.alive_at_end = (-not $process.HasExited) } catch { $record.alive_at_end = $false }
}
catch {
    if (-not $record.note) { $record.note = $_.Exception.Message }
    Log "ERROR: $($_.Exception.Message)"
}
finally {
    try {
        $logsOut = Join-Path $resultDir 'vortex-logs'
        if (Test-Path -LiteralPath (Join-Path $appData 'logs')) { Copy-Item -LiteralPath (Join-Path $appData 'logs') -Destination $logsOut -Recurse -Force -ErrorAction SilentlyContinue }
        if ($process -and $process.Id) {
            $pidDir = Join-Path $ipcRoot "$($process.Id)"
            if (Test-Path -LiteralPath $pidDir) {
                $ipcOut = Join-Path $resultDir 'ipc'
                New-Item -ItemType Directory -Force -Path $ipcOut | Out-Null
                Copy-Item -Path (Join-Path $pidDir '*') -Destination $ipcOut -Force -ErrorAction SilentlyContinue
            }
        }
    } catch {}
    Stop-Vortex
    $record | ConvertTo-Json -Depth 6 | Set-Content -Path (Join-Path $resultDir 'summary.json') -Encoding utf8
    Log "LIVE_SCAN_SUMMARY pid=$($record.vortex_pid) window=$($record.window_seen) signed_in=$($record.signed_in) joined=$($record.joined_game) inject=$($record.injector_exit) inject_ok=$($record.inject_ok) diag=$($record.diag_exit) test_tree=$($record.test_tree_exit) hook_enable=$($record.hook_enable_exit) dump_hook=$($record.dump_hook_exit) alive=$($record.alive_at_end)"
    if ($record.note) { Log "NOTE: $($record.note)" }
}
