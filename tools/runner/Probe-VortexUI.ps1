param(
    [Parameter(Mandatory = $true)][string]$VortexExe,
    [Parameter(Mandatory = $true)][string]$OutDir
)

# Drives the Vortex main menu with real mouse/keyboard input after WARP startup.
# It records what a signed-out user can reach by clicking a game card and Sign in.

$ErrorActionPreference = 'Stop'
$resultDir = Join-Path $OutDir 'ui'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
$report = Join-Path $resultDir 'ui.txt'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$process = $null

Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Threading;
public static class RunnerInput {
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
  public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
  [DllImport("user32.dll")] public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, UIntPtr dwExtraInfo);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int cmd);
    public static void Click(int x, int y) {
        SetCursorPos(x, y);
        Thread.Sleep(200);
        mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(100);
        mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
    }
    public static void Wheel(int x, int y, int delta) {
    SetCursorPos(x, y);
    Thread.Sleep(100);
    mouse_event(0x0800, 0, 0, (uint)delta, UIntPtr.Zero);
  }
  public static void Key(byte vk) {
        keybd_event(vk, 0, 2, UIntPtr.Zero);
    }
}
'@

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
    Start-Sleep -Milliseconds 800
}

function Show-State {
    param([string]$Label)
    try { $process.Refresh() } catch {}
    $title = ''
    $responding = ''
    $mem = ''
    try {
        $title = $process.MainWindowTitle
        $responding = $process.Responding
        $mem = [math]::Round($process.WorkingSet64 / 1MB, 1)
    } catch {}
    Log "[$Label] title='$title' responding=$responding mem_mb=$mem"
    try {
        $conns = @(Get-NetTCPConnection -OwningProcess $process.Id -ErrorAction Stop | Sort-Object RemoteAddress, RemotePort, State -Unique | ForEach-Object { "  tcp $($_.State) $($_.RemoteAddress):$($_.RemotePort) local=$($_.LocalPort)" })
        foreach ($c in $conns) { Log $c }
    } catch {}
}

function Get-LogText {
    $chunks = New-Object System.Collections.Generic.List[string]
    if (Test-Path -LiteralPath (Join-Path $appData 'logs')) {
        foreach ($file in Get-ChildItem -LiteralPath (Join-Path $appData 'logs') -File -ErrorAction SilentlyContinue | Sort-Object Name) {
            if ($file.Name -notmatch '\.log') { continue }
            $chunks.Add("----- $($file.Name) -----")
            try { foreach ($line in (Get-Content -LiteralPath $file.FullName -ErrorAction Stop)) { $chunks.Add($line) } } catch {}
        }
    }
    return $chunks
}

Set-Content -Path $report -Value "Vortex UI probe - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8
$record = [ordered]@{
    window_seen       = $false
    menu_ready        = $false
    after_card_shot   = $false
    after_scroll_shot = $false
    after_escape_shot = $false
    after_signin_shot = $false
    alive_at_end      = $false
    note              = ''
}

try {
    Stop-Vortex
    if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
    foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
    $env:WGPU_BACKEND = 'dx12'
    $env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
    $env:WGPU_POWER_PREF = 'low'

    $process = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru `
        -RedirectStandardOutput (Join-Path $resultDir 'vortex-stdout.txt') -RedirectStandardError (Join-Path $resultDir 'vortex-stderr.txt')
    Log "started Vortex PID $($process.Id)"

    $deadline = (Get-Date).AddSeconds(40)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        try { $process.Refresh() } catch {}
        if ($process.HasExited) { break }
        if ($process.MainWindowHandle -ne [IntPtr]::Zero) { $record.window_seen = $true; break }
    }
    if (-not $record.window_seen) { throw 'Vortex did not open a window within 40s' }
    Log 'window seen; waiting 20s for the games list and main menu'
    Start-Sleep -Seconds 20
    Show-State 'menu-before-click'
    Log "menu screenshot: $(Save-Shot -Name '01-menu.png')"
    $record.menu_ready = $true

    [RunnerInput]::ShowWindow($process.MainWindowHandle, 9) | Out-Null
    [RunnerInput]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
    Start-Sleep -Milliseconds 500

    Log 'action: click first game card at (120,300)'
    [RunnerInput]::Click(120, 300)
    Start-Sleep -Seconds 5
    Show-State 'after-card-click'
    $record.after_card_shot = Save-Shot -Name '02-after-card-click.png'
    Log "screenshot after card click: $($record.after_card_shot)"

    $rect = New-Object RunnerInput+RECT
    [RunnerInput]::GetWindowRect($process.MainWindowHandle, [ref]$rect) | Out-Null
    $cx = [int](($rect.Left + $rect.Right) / 2)
    $cy = [int](($rect.Top + $rect.Bottom) / 2)
    for ($i = 0; $i -lt 4; $i++) {
        Log "action: mouse wheel down step $($i+1)"
        [RunnerInput]::Wheel($cx, $cy, -480)
        Start-Sleep -Milliseconds 500
    }
    $record.after_scroll_shot = Save-Shot -Name '02b-after-scroll.png'
    Log "screenshot after scroll: $($record.after_scroll_shot)"

    Log 'action: press Escape'
    [RunnerInput]::Key(0x1B)
    Start-Sleep -Seconds 3
    Show-State 'after-escape'
    $record.after_escape_shot = Save-Shot -Name '03-after-escape.png'
    Log "screenshot after escape: $($record.after_escape_shot)"

    $rect = New-Object RunnerInput+RECT
    [RunnerInput]::GetWindowRect($process.MainWindowHandle, [ref]$rect) | Out-Null
    $signInX = $rect.Right - 72
    $signInY = $rect.Top + 73
    Log "action: click Sign in at ($signInX,$signInY) (window-relative)"
    [RunnerInput]::Click($signInX, $signInY)
    Start-Sleep -Seconds 5
    Show-State 'after-signin-click'
    $record.after_signin_shot = Save-Shot -Name '04-after-signin-click.png'
    Log "screenshot after Sign in click: $($record.after_signin_shot)"

    Log 'action: press Escape'
    [RunnerInput]::Key(0x1B)
    Start-Sleep -Seconds 3
    Show-State 'after-second-escape'
    Save-Shot -Name '05-after-second-escape.png' | Out-Null
}
catch {
    if (-not $record.note) { $record.note = $_.Exception.Message }
    Log "ERROR: $($_.Exception.Message)"
}
finally {
    $logs = Get-LogText
    $logs | Set-Content -Path (Join-Path $resultDir 'vortex-logs-tail.txt') -Encoding utf8
    foreach ($line in $logs) { Log "  LOG  $line" }
    try { $process.Refresh(); $record.alive_at_end = (-not $process.HasExited) } catch { $record.alive_at_end = $false }
    Stop-Vortex
    $record | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $resultDir 'summary.json') -Encoding utf8
    Log "UI_SUMMARY window=$($record.window_seen) menu=$($record.menu_ready) alive=$($record.alive_at_end)"
}
