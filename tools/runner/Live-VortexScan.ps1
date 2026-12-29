param(
[Parameter(Mandatory = $true)][string]$VortexExe,
[Parameter(Mandatory = $true)][string]$BinDir,
[Parameter(Mandatory = $true)][string]$OutDir
)
$ErrorActionPreference = 'Stop'
$resultDir = Join-Path $OutDir 'live-scan'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
$report = Join-Path $resultDir 'live-scan.txt'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$ipcRoot = Join-Path $env:TEMP 'vortex_exec'
$injector = Join-Path $BinDir 'VxInjector.exe'
$runner = Join-Path $BinDir 'VxRun.exe'
$dll = Join-Path $BinDir 'VxDll.dll'
$activity = Join-Path $PSScriptRoot 'activity.luau'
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
function Invoke-Tool {
param([string]$Label,[string]$Exe,[string[]]$ToolArgs)
Log "`n$ $Exe $($ToolArgs -join ' ')"
$o=@(& $Exe @ToolArgs 2>&1 | ForEach-Object { "$_" })
$c=$LASTEXITCODE
foreach($l in $o){ if($l -ne ''){ Log $l } }
Log "[$Label exit=$c]"
return [pscustomobject]@{Lines=$o;Text=($o -join "`n");ExitCode=$c}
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
public static void KeyDown(byte vk) { keybd_event(vk, 0, 0, UIntPtr.Zero); }
public static void KeyUp(byte vk) { keybd_event(vk, 0, 2, UIntPtr.Zero); }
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
sample_exit       = $null
hook_meta         = ''
hook_enable_exit  = $null
activity_exit     = $null
activity_output   = ''
dump_hook_exit    = $null
dump_hook_output  = ''
alive_at_end      = $false
note              = ''
}
try {
if (-not (Test-Path -LiteralPath $VortexExe)) { throw "Vortex.exe not found: $VortexExe" }
if (-not (Test-Path -LiteralPath $activity)) { throw "activity.luau not found: $activity" }
Stop-Vortex
if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }
foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
$env:WGPU_BACKEND = 'dx12'
$env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
$env:WGPU_POWER_PREF = 'low'
$stdout = Join-Path $resultDir 'vortex-stdout.txt'
$stderr = Join-Path $resultDir 'vortex-stderr.txt'
$process = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru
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
Add-Type -AssemblyName System.Windows.Forms
[RunnerInput]::ShowWindow($process.MainWindowHandle, 9) | Out-Null
[RunnerInput]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
Start-Sleep -Milliseconds 700
Log 'action: click Sign in at window right edge'
$rect = Get-WindowRect
[RunnerInput]::Click(($rect.Right - 72), ($rect.Top + 73))
Start-Sleep -Seconds 6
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
$record.signed_in = $true
Log 'action: click first game card'
Click-Rel 120 300
Start-Sleep -Seconds 6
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
try { $process.Refresh(); $record.joined_game = (-not $process.HasExited) } catch { $record.joined_game = $false }
if ($process.HasExited) { throw "Vortex exited before injection (exit=$($process.ExitCode))" }
Log 'action: inject executor'
$inj = Invoke-Tool -Label 'inject' -Exe $injector -ToolArgs @('--pid', "$($process.Id)", '--dll', $dll, '--wait', '7')
$record.injector_exit = $inj.ExitCode
$record.inject_ok = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
if (-not $record.inject_ok) { throw 'injection did not report INJECT_OK' }
Log 'action: wait 20s after inject for the test world'
Start-Sleep -Seconds 20
Log 'action: run RIP sampler (40 samples at 0.5s)'
$sample = Invoke-Tool -Label 'sample_rip' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--sample-rip')
$record.sample_exit = $sample.ExitCode
$sample.FileDest = Join-Path $resultDir 'rip_histogram.txt'
$sample.Text | Set-Content -Path $sample.FileDest -Encoding utf8
$sampleIpc = Join-Path $ipcRoot "$($process.Id)\rip_histogram.txt"
if (Test-Path -LiteralPath $sampleIpc) { Copy-Item -LiteralPath $sampleIpc -Destination (Join-Path $resultDir 'rip_histogram_ipc.txt') -Force }
Log '===== rip_histogram saved ====='
Log 'action: enable instance and property hooks'
$enableTool = Invoke-Tool -Label 'enable_hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--enable-hook')
$record.hook_enable_exit = $enableTool.ExitCode
Log 'waiting 5s for hook_meta'
Start-Sleep -Seconds 5
$hookMetaFile = Join-Path $ipcRoot "$($process.Id)\hook_meta.txt"
if (Test-Path -LiteralPath $hookMetaFile) {
Copy-Item -LiteralPath $hookMetaFile -Destination (Join-Path $resultDir 'hook_meta.txt') -Force
$metaText = (Get-Content -LiteralPath $hookMetaFile -Raw).Trim()
$record.hook_meta = $metaText
Log "hook_meta: $metaText"
} else {
Log 'hook_meta.txt did not appear'
}
$patchFile = Join-Path $ipcRoot "$($process.Id)\hook_patch.txt"
if (Test-Path -LiteralPath $patchFile) { Copy-Item -LiteralPath $patchFile -Destination (Join-Path $resultDir 'hook_patch.txt') -Force }
Log 'action: 60s of activity (walk keys + Luau instance script)'
$actOut = Join-Path $resultDir 'activity_output.txt'
$actProc = Start-Process -FilePath $runner -ArgumentList @('--pid', "$($process.Id)", '--file', "`"$activity`"", '--timeout', '100') -PassThru -RedirectStandardOutput $actOut
[RunnerInput]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
$walkEnd = (Get-Date).AddSeconds(58)
while ((Get-Date) -lt $walkEnd -and -not $actProc.HasExited) {
[RunnerInput]::KeyDown(0x57)
Start-Sleep -Milliseconds 400
Click-Rel (($w * 0.5) + 80) ($h * 0.5)
Start-Sleep -Milliseconds 200
}
[RunnerInput]::KeyUp(0x57)
if (-not $actProc.WaitForExit(15000)) { try { $actProc.Kill() } catch {} }
$aout = (Get-Content -LiteralPath $actOut -Raw -ErrorAction SilentlyContinue)
if (-not $aout) { $aout = '' }
$record.activity_exit = $actProc.ExitCode
$record.activity_output = $aout.Trim()
Log "activity output: $($aout.Trim())"
Log "activity exit: $($actProc.ExitCode)"
Log 'action: dump hook'
$dumpTool = Invoke-Tool -Label 'dump_hook' -Exe $runner -ToolArgs @('--pid', "$($process.Id)", '--dump-hook')
$record.dump_hook_exit = $dumpTool.ExitCode
$record.dump_hook_output = $dumpTool.Text
$dumpTool.Text | Set-Content -Path (Join-Path $resultDir 'dump_hook_output.txt') -Encoding utf8
$dumpHookFile = Join-Path $ipcRoot "$($process.Id)\dump_hook.txt"
if (Test-Path -LiteralPath $dumpHookFile) {
Copy-Item -LiteralPath $dumpHookFile -Destination (Join-Path $resultDir 'dump_hook.txt') -Force
}
$hookMetaFile2 = Join-Path $ipcRoot "$($process.Id)\hook_meta.txt"
if (Test-Path -LiteralPath $hookMetaFile2) {
Copy-Item -LiteralPath $hookMetaFile2 -Destination (Join-Path $resultDir 'hook_meta_end.txt') -Force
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
Log "LIVE_SCAN_SUMMARY pid=$($record.vortex_pid) window=$($record.window_seen) signed_in=$($record.signed_in) joined=$($record.joined_game) inject=$($record.injector_exit) inject_ok=$($record.inject_ok) sample=$($record.sample_exit) hook_enable=$($record.hook_enable_exit) activity=$($record.activity_exit) dump_hook=$($record.dump_hook_exit) alive=$($record.alive_at_end)"
if ($record.note) { Log "NOTE: $($record.note)" }
}
