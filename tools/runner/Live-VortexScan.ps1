param(
[Parameter(Mandatory = $true)][string]$VortexExe,
[Parameter(Mandatory = $true)][string]$BinDir,
[Parameter(Mandatory = $true)][string]$OutDir
)
$ErrorActionPreference='Stop'
$resultDir = Join-Path $OutDir 'live-scan'
New-Item -ItemType Directory -Force -Path $resultDir|Out-Null
$report = Join-Path $resultDir 'live-scan.txt'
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
function Stop-Vortex {
Get-Process -Name 'Vortex' -ErrorAction SilentlyContinue | ForEach-Object {
try { Stop-Process -Id $_.Id -Force -ErrorAction Stop } catch {}
}
Start-Sleep -Milliseconds 1000
}
function Save-Text {
param([string]$Name, [string]$Text)
$Text | Set-Content -Path (Join-Path $resultDir $Name) -Encoding utf8
}
function Invoke-Tool {
param([string]$Label,[string]$Exe,[string[]]$ToolArgs,[string]$SaveName)
Log "`n$ $Exe $($ToolArgs -join ' ')"
$o=@(& $Exe @ToolArgs 2>&1 | ForEach-Object { "$_" })
$c=$LASTEXITCODE
foreach($l in $o){ if($l -ne ''){ Log $l } }
Log "[$Label exit=$c]"
$t=($o -join "`n")
if ($SaveName) { Save-Text $SaveName $t }
return [pscustomobject]@{Lines=$o;Text=$t;ExitCode=$c}
}
function Paste-Text {
param([string]$Text)
try { Set-Clipboard -Value $Text } catch {}
Start-Sleep -Milliseconds 300
[System.Windows.Forms.SendKeys]::SendWait('^v')
Start-Sleep -Milliseconds 300
}
function Get-WindowRect {
$rect = New-Object RECT
if ($process -and $process.MainWindowHandle -ne [IntPtr]::Zero -and [RunnerInput]::GetWindowRect($process.MainWindowHandle, [ref]$rect)) {
return @{ Left = $rect.Left; Top = $rect.Top; Right = $rect.Right; Bottom = $rect.Bottom }
}
return $null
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
function Save-Shot {
param([string]$Name)
try {
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
$g = [System.Drawing.Graphics]::FromImage($bmp)
try { $g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size); $bmp.Save((Join-Path $resultDir $Name), [System.Drawing.Imaging.ImageFormat]::Png) }
finally { $g.Dispose(); $bmp.Dispose() }
Log "screenshot saved: $Name"
} catch { Log "screenshot $Name failed: $($_.Exception.Message)" }
}
function Read-Hex {
param([int]$ProcId,[long]$Addr,[int]$Len)
$h = [MemRead]::OpenProcess(0x0410, $false, $ProcId)
if ($h -eq [IntPtr]::Zero) { return 'open_failed' }
$buf = New-Object byte[] $Len
$read = [IntPtr]::Zero
try {
$ok = [MemRead]::ReadProcessMemory($h, [IntPtr]$Addr, $buf, $Len, [ref]$read)
if (-not $ok) { return 'read_failed' }
return (($buf | ForEach-Object { $_.ToString('x2') }) -join ' ')
} finally { [MemRead]::CloseHandle($h) | Out-Null }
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
SetCursorPos(x, y); Thread.Sleep(200);
mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero); Thread.Sleep(100);
mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
}
public static void Wheel(int delta, int count) {
for (int i = 0; i < count; i++) { mouse_event(0x0800, 0, 0, unchecked((uint)delta), UIntPtr.Zero); Thread.Sleep(150); }
}
public static void Key(byte vk) { keybd_event(vk, 0, 0, UIntPtr.Zero); Thread.Sleep(100); keybd_event(vk, 0, 2, UIntPtr.Zero); }
}
public static class MemRead {
[DllImport("kernel32.dll", SetLastError=true)] public static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool ReadProcessMemory(IntPtr h, IntPtr addr, byte[] buf, int size, out IntPtr read);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
}
'@
Set-Content -Path $report -Value "Vortex live diag - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8
$record = [ordered]@{
started_at = (Get-Date).ToUniversalTime().ToString('o')
vortex_pid = $null
window_seen = $false
window_title = ''
injector_exit = $null
inject_ok = $false
help_exit = $null
hello_exit = $null
game_probe_exit = $null
diag_exit = $null
dump_lua_exit = $null
hook_enable_exit = $null
hook_meta = ''
guard_end = ''
prop_end = ''
alive_at_end = $false
note = ''
}
try {
if (-not (Test-Path -LiteralPath $VortexExe)) { throw "Vortex.exe not found: $VortexExe" }
Stop-Vortex
if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }
foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
$env:WGPU_BACKEND = 'dx12'
$env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
$env:WGPU_POWER_PREF = 'low'
$process = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru
$record.vortex_pid = $process.Id
Log "started Vortex PID $($process.Id)"
$deadline = (Get-Date).AddSeconds(45)
while ((Get-Date) -lt $deadline) {
Start-Sleep -Milliseconds 500
try { $process.Refresh() } catch {}
if ($process.HasExited) { break }
if ($process.MainWindowHandle -ne [IntPtr]::Zero) { $record.window_seen = $true; $record.window_title = $process.MainWindowTitle; break }
}
if (-not $record.window_seen) { throw 'Vortex did not open a window within 45s' }
Log "window seen title='$($record.window_title)'; waiting 20s for the main menu"
Start-Sleep -Seconds 20
Add-Type -AssemblyName System.Windows.Forms
[RunnerInput]::ShowWindow($process.MainWindowHandle, 9) | Out-Null
[RunnerInput]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
Start-Sleep -Milliseconds 700
Save-Shot '01-menu.png'
$rect = Get-WindowRect
Log 'action: click Sign in at window right edge'
[RunnerInput]::Click(($rect.Right - 72), ($rect.Top + 73))
Start-Sleep -Seconds 6
Save-Shot '02-after-signin-click.png'
Log 'action: fill login form with clipboard paste'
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
Save-Shot '03-after-signin.png'
Log 'action: click first game card'
Click-Rel 120 300
Start-Sleep -Seconds 6
Save-Shot '04-after-card.png'
Log 'action: scroll detail and attempt join'
[RunnerInput]::Wheel(-120, 8)
Start-Sleep -Seconds 2
[RunnerInput]::Key(0x0D)
Start-Sleep -Seconds 2
$rect = Get-WindowRect
$w = $rect.Right - $rect.Left
$h = $rect.Bottom - $rect.Top
Click-Rel ($w - 150) ($h - 90)
Start-Sleep -Seconds 2
Click-Rel ($w * 0.5) ($h - 90)
Start-Sleep -Seconds 2
Log 'waiting 35s for the game world to load'
Start-Sleep -Seconds 35
try { $process.Refresh(); Log "after join title='$($process.MainWindowTitle)' alive=$(-not $process.HasExited)" } catch {}
Save-Shot '05-after-join.png'
if ($process.HasExited) { throw "Vortex exited before injection (exit=$($process.ExitCode))" }
Log 'action: inject executor'
$inj = Invoke-Tool -Label 'inject' -Exe $injector -ToolArgs @('--pid', "$($process.Id)", '--dll', $dll, '--wait', '7') -SaveName 'inject.txt'
$record.injector_exit = $inj.ExitCode
$record.inject_ok = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
if (-not $record.inject_ok) { throw 'injection did not report INJECT_OK' }
Start-Sleep -Seconds 20
$r = Invoke-Tool -Label 'help' -Exe $runner -ToolArgs @('--help') -SaveName 'help.txt'
$record.help_exit = $r.ExitCode
$r = Invoke-Tool -Label 'hello' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--script', 'print("hello")') -SaveName 'hello.txt'
$record.hello_exit = $r.ExitCode
$gp = Join-Path $PSScriptRoot 'game_probe.luau'
$r = Invoke-Tool -Label 'game-probe' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--file', $gp, '--timeout', '30') -SaveName 'game_probe.txt'
$record.game_probe_exit = $r.ExitCode
$r = Invoke-Tool -Label 'diag' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--diag') -SaveName 'diag_probe.txt'
$record.diag_exit = $r.ExitCode
$ipcDiag = Join-Path $ipcRoot "$($process.Id)\diag.txt"
if (Test-Path -LiteralPath $ipcDiag) { Copy-Item -LiteralPath $ipcDiag -Destination (Join-Path $resultDir 'diag_ipc.txt') -Force }
$r = Invoke-Tool -Label 'dump-lua' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-lua') -SaveName 'dump_lua.txt'
$record.dump_lua_exit = $r.ExitCode
$en = Invoke-Tool -Label 'enable_hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--enable-hook') -SaveName 'enable_hook.txt'
$record.hook_enable_exit = $en.ExitCode
Start-Sleep -Seconds 5
$metaSrc = Join-Path $ipcRoot "$($process.Id)\hook_meta.txt"
if (Test-Path -LiteralPath $metaSrc) {
Copy-Item -LiteralPath $metaSrc -Destination (Join-Path $resultDir 'hook_meta.txt') -Force
$metaText = (Get-Content -LiteralPath $metaSrc -Raw).Trim()
$record.hook_meta = $metaText
Log "hook_meta: $metaText"
}
$patchSrc = Join-Path $ipcRoot "$($process.Id)\hook_patch.txt"
if (Test-Path -LiteralPath $patchSrc) { Copy-Item -LiteralPath $patchSrc -Destination (Join-Path $resultDir 'hook_patch.txt') -Force }
Start-Sleep -Seconds 3
try { $process.Refresh() } catch {}
$base = $process.MainModule.BaseAddress.ToInt64()
$ghex = Read-Hex $process.Id ($base + 0x2321420) 24
$phex = Read-Hex $process.Id ($base + 0x2329030) 24
$record.guard_end = $ghex
$record.prop_end = $phex
$endText = "module_base=0x$($base.ToString('x'))`nguard_end=$ghex`nprop_end=$phex"
Save-Text 'hook_patch_end.txt' $endText
Log "hook_patch_end: guard_end=$ghex"
Log "hook_patch_end: prop_end=$phex"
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
Log "LIVE_DIAG_SUMMARY pid=$($record.vortex_pid) window=$($record.window_seen) inject=$($record.injector_exit) inject_ok=$($record.inject_ok) help=$($record.help_exit) hello=$($record.hello_exit) game_probe=$($record.game_probe_exit) diag=$($record.diag_exit) dump_lua=$($record.dump_lua_exit) hook_enable=$($record.hook_enable_exit) alive=$($record.alive_at_end)"
if ($record.note) { Log "NOTE: $($record.note)" }
}
