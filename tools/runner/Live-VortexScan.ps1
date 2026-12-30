param(
[Parameter(Mandatory = $true)][string]$VortexExe,
[Parameter(Mandatory = $true)][string]$BinDir,
[Parameter(Mandatory = $true)][string]$OutDir
)
$ErrorActionPreference='Stop'
$script:resultDir = Join-Path $OutDir 'live-scan'
New-Item -ItemType Directory -Force -Path $script:resultDir | Out-Null
$script:report = Join-Path $script:resultDir 'live-scan.txt'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$ipcRoot = Join-Path $env:TEMP 'vortex_exec'
$injector = Join-Path $BinDir 'VxInjector.exe'
$runner = Join-Path $BinDir 'VxRun.exe'
$dll = Join-Path $BinDir 'VxDll.dll'
$script:proc = $null
. (Join-Path $PSScriptRoot 'Live-Util.ps1')

Add-Type @'
using System;
using System.Runtime.InteropServices;
public class UniTyper {
    [DllImport("user32.dll")] public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);
    [StructLayout(LayoutKind.Sequential)] public struct INPUT { public uint type; public KEYBDINPUT ki; }
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    public const uint INPUT_KEYBOARD = 1;
    public const uint KEYEVENTF_UNICODE = 4;
    public const uint KEYEVENTF_KEYUP = 2;
    public static void Type(string text) {
        foreach (char c in text) {
            INPUT[] inputs = new INPUT[2];
            inputs[0].type = INPUT_KEYBOARD;
            inputs[0].ki.wScan = (ushort)c;
            inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
            inputs[1].type = INPUT_KEYBOARD;
            inputs[1].ki.wScan = (ushort)c;
            inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            SendInput(2, inputs, Marshal.SizeOf(typeof(INPUT)));
            System.Threading.Thread.Sleep(30);
        }
    }
}
'@

function Paste-Text {
    param([string]$Text)
    try { Set-Clipboard -Value $Text } catch {}
    Start-Sleep -Milliseconds 200
    [RunnerInput]::Paste()
    Start-Sleep -Milliseconds 900
}
function Type-Text {
    param([string]$Text)
    [UniTyper]::Type($Text)
    Start-Sleep -Milliseconds 500
}
function Start-Vortex {
param([string[]]$VArgs=@())
$p = Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -ArgumentList $VArgs -PassThru
$script:proc = $p
$deadline = (Get-Date).AddSeconds(45)
$found = $false
while ((Get-Date) -lt $deadline) {
Start-Sleep -Milliseconds 500
try { $p.Refresh() } catch {}
if ($p.HasExited) { throw "Vortex exited during start (exit=$($p.ExitCode))" }
if ([WinFind]::Find($p.Id) -ne [IntPtr]::Zero) { $found = $true; break }
}
if (-not $found) { throw 'Vortex did not open a window within 45s' }
Start-Sleep -Seconds 1
Log "started PID $($p.Id) args='$($VArgs -join ' ')' $((Describe-Window))"
}
function Get-SettingsInfo {
$lines = @()
foreach ($sdir in @((Join-Path $env:APPDATA 'Vortex'), (Join-Path $env:LOCALAPPDATA 'Vortex'))) {
foreach ($fn in @('settings.json', 'session.json')) {
$sf = Join-Path $sdir $fn
if (Test-Path -LiteralPath $sf) { $lines += "exists=true size=$((Get-Item -LiteralPath $sf).Length) path=$sf" } else { $lines += "exists=false path=$sf" }
}
}
return @{ Lines = $lines }
}
function Send-SigninAttempt {
param([int]$Attempt)
if ([string]::IsNullOrWhiteSpace($env:VORTEX_USER)) { throw 'VORTEX_USER empty; refusing sign-in' }
if ([string]::IsNullOrWhiteSpace($env:VORTEX_PASS)) { throw 'VORTEX_PASS empty; refusing sign-in (never ENTER on empty password)' }
$ci = Get-ClientInfo
Log "signin attempt $Attempt rect client_screen=($($ci.Left),$($ci.Top))-($($ci.Right),$($ci.Bottom)) client_size=$($ci.Width)x$($ci.Height)"
[RunnerInput]::SetForegroundWindow((Get-VortexWin)) | Out-Null
Start-Sleep -Milliseconds 300
Click-Rel 957 65 "sign-in button attempt $Attempt"
Start-Sleep -Seconds 6
Save-Shot "signin-$Attempt-0-form.png"
Click-Rel 511 332 "username box attempt $Attempt"
Start-Sleep -Milliseconds 700
Save-Shot "signin-$Attempt-1-username-focus.png"
$beforeU = Get-Pixel 511 332
Paste-Text $env:VORTEX_USER
Start-Sleep -Milliseconds 1200
$afterU = Get-Pixel 511 332
if ($beforeU.R -eq $afterU.R -and $beforeU.G -eq $afterU.G -and $beforeU.B -eq $afterU.B) {
  Log "username field unchanged after paste; falling back to UniTyper"
  Click-Rel 511 332 "username box fallback $Attempt"
  Start-Sleep -Milliseconds 400
  Type-Text $env:VORTEX_USER
  Start-Sleep -Milliseconds 800
}
Save-Shot "signin-$Attempt-2-user-entered.png"
Click-Rel 511 410 "password box attempt $Attempt"
Start-Sleep -Milliseconds 700
Save-Shot "signin-$Attempt-2b-password-focus.png"
$beforeP = Get-Pixel 511 410
Paste-Text $env:VORTEX_PASS
Start-Sleep -Milliseconds 1200
$afterP = Get-Pixel 511 410
if ($beforeP.R -eq $afterP.R -and $beforeP.G -eq $afterP.G -and $beforeP.B -eq $afterP.B) {
  Log "password field unchanged after paste; falling back to UniTyper"
  Click-Rel 511 410 "password box fallback $Attempt"
  Start-Sleep -Milliseconds 400
  Type-Text $env:VORTEX_PASS
  Start-Sleep -Milliseconds 800
}
Save-Shot "signin-$Attempt-3-pass-entered.png"
Click-Rel 511 470 "sign-in submit attempt $Attempt"
Start-Sleep -Seconds 12
if ($Attempt -eq 1) { Save-Shot '02-after-signin.png' } elseif ($Attempt -eq 2) { Save-Shot '02b-after-signin-retry.png' } else { Save-Shot '03a-after-relogin.png' }
}

function Get-ScreenState {
$sign = Is-Purple 990 80
$play = Is-Purple 902 619
$logo = (Get-Pixel 45 68)
$isLogo = ($logo.R -gt 150 -and $logo.G -gt 150 -and $logo.B -gt 170)
$head = (Get-Pixel 35 149)
$isHead = ($head.R -gt 150 -and $head.G -gt 150 -and $head.B -gt 170)
$av = (Get-Pixel 859 68)
$isAv = ($av.R -gt 150 -and $av.G -gt 150 -and $av.B -gt 170)
Log "screen_pixels sign=$sign play=$play logo=$isLogo head=$isHead avatar=$isAv"
if ($sign) { return 'menu' }
if ($play) { return 'detail' }
if ($isLogo -and $isAv) { return 'menu-signedin' }
if ($isLogo -and $isHead) { return 'menu' }
return 'world'
}
Set-Content -Path $script:report -Value "Vortex live scan - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8
$record = [ordered]@{
started_at = (Get-Date).ToUniversalTime().ToString('o')
vortex_pid = $null
injector_exit = $null
inject_ok = $false
sample_exit = $null
alive_at_end = $false
note = ''
}
try {
if (-not (Test-Path -LiteralPath $VortexExe)) { throw "Vortex.exe not found: $VortexExe" }
if ([string]::IsNullOrWhiteSpace($env:VORTEX_USER)) { throw 'VORTEX_USER is not set' }
if ([string]::IsNullOrWhiteSpace($env:VORTEX_PASS)) { throw 'VORTEX_PASS is not set' }
Log "credential lengths user=$($env:VORTEX_USER.Length) pass=$($env:VORTEX_PASS.Length)"
$sessionFile = Join-Path $appData 'session.json'
$restored = (Test-Path -LiteralPath $sessionFile) -and ((Get-Item -LiteralPath $sessionFile -ErrorAction SilentlyContinue).Length -gt 0)
Log "session_restore_check restored=$restored path=$sessionFile"
Stop-Vortex
if (-not $restored) {
  if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
} else {
  Log 'restored session.json present; keeping appData for session reuse'
}
if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }
foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME')) { Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue }
$env:WGPU_BACKEND = 'dx12'
$env:WGPU_FORCE_FALLBACK_ADAPTER = '1'
$env:WGPU_POWER_PREF = 'low'
Start-Vortex
$record.vortex_pid = $script:proc.Id
Log 'waiting 20s for the main menu'
Start-Sleep -Seconds 20
$h = Get-VortexWin
[RunnerInput]::Activate($h)
Start-Sleep -Milliseconds 700
Log "activated $((Describe-Window))"
Save-Shot '01-menu.png'
$st0 = Get-ScreenState
Log "menu state before sign-in: $st0"
$signed = $restored
if ($restored) {
  Log 'SESSION_RESTORED skipping sign-in clicks'
  Start-Sleep -Seconds 5
  $st0 = Get-ScreenState
  Log "menu state with restored session: $st0"
  if ($st0 -eq 'menu-signedin' -or $st0 -eq 'menu' -or $st0 -eq 'world' -or $st0 -eq 'detail') { $signed = $true }
} else {
  for ($i = 1; $i -le 2; $i++) {
  if ($i -gt 1) {
  Log 'sign-in not confirmed; closing form and retrying once'
  [System.Windows.Forms.SendKeys]::SendWait('{ESC}')
  Start-Sleep -Seconds 1
  Save-Shot 'signin-retry-reset.png'
  }
  Send-SigninAttempt $i
  $stAfterSignin = Get-ScreenState
  Log "menu state after sign-in attempt $i : $stAfterSignin"
  if ($stAfterSignin -eq 'menu-signedin') { $signed = $true; break }
  }
  if (-not $signed) { throw 'sign-in not confirmed: signed-in menu not shown after 2 attempts; stopping before game path' }
}
Log 'SIGNED_IN_CONFIRMED signed-in menu visible'
foreach ($l in (Get-SettingsInfo).Lines) { Log "settings_after_signin $l" }
$sessionSrc = Join-Path $appData 'session.json'
if (Test-Path -LiteralPath $sessionSrc) {
  Copy-Item -LiteralPath $sessionSrc -Destination (Join-Path $script:resultDir 'session.json') -Force
  Log "session_copied size=$(((Get-Item -LiteralPath $sessionSrc).Length)) path=$sessionSrc"
} else {
  Log 'session.json not found after sign-in'
}
Log 'stopping Vortex, then starting with --game using saved sign-in'
Stop-Vortex
Start-Sleep -Milliseconds 1000
foreach ($l in (Get-SettingsInfo).Lines) { Log "settings_after_stop $l" }
$script:proc = $null
Start-Vortex @('--game')
$record.vortex_pid = $script:proc.Id
Start-Sleep -Seconds 35
Save-Shot '03-game-arg.png'
$stGame = Get-ScreenState
Log "after --game $((Describe-Window)) state=$stGame"
if ($stGame -eq 'menu') {
Log '--game started signed out; signing in on this process'
Send-SigninAttempt 3
$stGame = Get-ScreenState
Log "menu state after --game sign-in: $stGame"
}
if ($stGame -ne 'world') {
Log "start mode --game state=$stGame; using click fallback"
$ci = Get-ClientInfo
if ($stGame -eq 'menu' -or $stGame -eq 'menu-signedin') {
Click-Rel ($ci.Width * 0.11) ($ci.Height * 0.39) 'first game card'
Start-Sleep -Seconds 5
Save-Shot '03b-after-card.png'
$stGame = Get-ScreenState
Log "menu state after card click: $stGame"
}
if ($stGame -eq 'detail') {
$ci = Get-ClientInfo
Click-Rel ($ci.Width * 0.88) ($ci.Height * 0.855) 'play button'
Start-Sleep -Seconds 50
Save-Shot '04-after-play.png'
$stGame = Get-ScreenState
Log "menu state after play click: $stGame"
}
}
if ($stGame -ne 'world') {
Log "world not loaded after first attempt (state=$stGame); screenshot and retry card + Play once"
Save-Shot 'world-load-retry-before.png'
$ci = Get-ClientInfo
if ($stGame -eq 'menu' -or $stGame -eq 'menu-signedin') {
Click-Rel ($ci.Width * 0.11) ($ci.Height * 0.39) 'first game card'
Start-Sleep -Seconds 5
Save-Shot 'world-load-retry-card.png'
$stGame = Get-ScreenState
Log "menu state after retry card click: $stGame"
}
if ($stGame -eq 'detail') {
$ci = Get-ClientInfo
Click-Rel ($ci.Width * 0.88) ($ci.Height * 0.855) 'retry play button'
Start-Sleep -Seconds 50
Save-Shot 'world-load-retry-play.png'
$stGame = Get-ScreenState
Log "menu state after retry play click: $stGame"
}
}
if ($stGame -ne 'world') { throw "world not loaded: menu state=$stGame after game path (retry exhausted)" }
Start-Sleep -Seconds 3
Save-Shot '04-world-confirm.png'
$stConfirm = Get-ScreenState
Log "world confirm state=$stConfirm"
if ($stConfirm -ne 'world') { throw "world confirm failed: state=$stConfirm" }
Log 'world state checked; continuing'
Log 'injecting executor'
$inj = Invoke-Tool -Label 'inject' -Exe $injector -ToolArgs @('--pid', "$($script:proc.Id)", '--dll', $dll, '--wait', '7') -SaveName 'inject.txt'
$record.injector_exit = $inj.ExitCode
$record.inject_ok = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
if (-not $record.inject_ok) { throw 'injection did not report INJECT_OK' }
Log 'waiting 20s after inject'
Start-Sleep -Seconds 20
Save-Shot '04-after-inject.png'
$gp = Join-Path $PSScriptRoot 'game_probe.luau'
$r = Invoke-Tool -Label 'game-probe' -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--file', $gp, '--timeout', '20') -SaveName 'game_probe.txt'
Log 'running RIP sampler'
$r = Invoke-Tool -Label 'sample_rip' -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--sample-rip') -SaveName 'rip_histogram.txt'
$record.sample_exit = $r.ExitCode
Log 'enabling instance and property hooks'
$en = Invoke-Tool -Label 'enable_hook' -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--enable-hook') -SaveName 'enable_hook.txt'
$record.hook_enable_exit = $en.ExitCode
Start-Sleep -Seconds 5
$metaSrc = Join-Path $ipcRoot "$($script:proc.Id)\hook_meta.txt"
if (Test-Path -LiteralPath $metaSrc) {
Copy-Item -LiteralPath $metaSrc -Destination (Join-Path $script:resultDir 'hook_meta.txt') -Force
$record.hook_meta = (Get-Content -LiteralPath $metaSrc -Raw).Trim()
Log "hook_meta: $($record.hook_meta)"
}
$patchSrc = Join-Path $ipcRoot "$($script:proc.Id)\hook_patch.txt"
if (Test-Path -LiteralPath $patchSrc) { Copy-Item -LiteralPath $patchSrc -Destination (Join-Path $script:resultDir 'hook_patch.txt') -Force }
$acts = @(
@{ N='name_size'; F='act_name_size.luau' },
@{ N='color'; F='act_color.luau' },
@{ N='children'; F='act_children.luau' },
@{ N='walk'; F='act_walk.luau' },
@{ N='world_part'; F='act_world_part.luau' }
)
foreach ($a in $acts) {
if ($a.N -eq 'walk') {
$hw = Get-VortexWin
[RunnerInput]::SetForegroundWindow($hw) | Out-Null
[RunnerInput]::KeyDown(0x57)
Start-Sleep -Milliseconds 1000
}
$af = Join-Path $PSScriptRoot $a.F
$to = '10'
if ($a.N -eq 'world_part') { $to = '60' }
$r = Invoke-Tool -Label ("act_" + $a.N) -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--file', $af, '--timeout', $to) -SaveName ("act_" + $a.N + ".txt")
$record[("act_" + $a.N + "_exit")] = $r.ExitCode
if ($a.N -eq 'walk') { [RunnerInput]::KeyUp(0x57) }
}
$dp = Invoke-Tool -Label 'dump_parts' -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--dump-parts') -SaveName 'dump_parts.txt'
$record.dump_parts_exit = $dp.ExitCode
$d = Invoke-Tool -Label 'dump_hook' -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--dump-hook') -SaveName 'dump_hook.txt'
$record.dump_hook_exit = $d.ExitCode
$record.dump_hook_output = $d.Text
$metaEnd = Join-Path $ipcRoot "$($script:proc.Id)\hook_meta.txt"
if (Test-Path -LiteralPath $metaEnd) {
Copy-Item -LiteralPath $metaEnd -Destination (Join-Path $script:resultDir 'hook_meta_end.txt') -Force
$record.hook_meta_end = (Get-Content -LiteralPath $metaEnd -Raw).Trim()
}
try { $script:proc.Refresh() } catch {}
$base = $script:proc.MainModule.BaseAddress.ToInt64()
$ghex = Read-Hex $script:proc.Id ($base + 0x2321420) 24
$phex = Read-Hex $script:proc.Id ($base + 0x23ffd00) 24
$record.guard_end = $ghex
$record.prop_end = $phex
Save-Text 'hook_patch_end.txt' "module_base=0x$($base.ToString('x'))`nguard_end=$ghex`nprop_end=$phex"
Log "hook_patch_end: guard_end=$ghex"
Log "hook_patch_end: prop_end=$phex"
Save-Shot '05-end.png'
try { $script:proc.Refresh(); $record.alive_at_end = (-not $script:proc.HasExited) } catch { $record.alive_at_end = $false }
}
catch {
if (-not $record.note) { $record.note = $_.Exception.Message }
Log "ERROR: $($_.Exception.Message)"
}
finally {
try {
$logsOut = Join-Path $script:resultDir 'vortex-logs'
if (Test-Path -LiteralPath (Join-Path $appData 'logs')) { Copy-Item -LiteralPath (Join-Path $appData 'logs') -Destination $logsOut -Recurse -Force -ErrorAction SilentlyContinue }
if ($script:proc -and $script:proc.Id) {
$pidDir = Join-Path $ipcRoot "$($script:proc.Id)"
if (Test-Path -LiteralPath $pidDir) {
$ipcOut = Join-Path $script:resultDir 'ipc'
New-Item -ItemType Directory -Force -Path $ipcOut | Out-Null
Copy-Item -Path (Join-Path $pidDir '*') -Destination $ipcOut -Force -ErrorAction SilentlyContinue
}
}
} catch {}
Stop-Vortex
$record | ConvertTo-Json -Depth 6 | Set-Content -Path (Join-Path $script:resultDir 'summary.json') -Encoding utf8
Log "LIVE_SCAN_SUMMARY pid=$($record.vortex_pid) inject=$($record.injector_exit) sample=$($record.sample_exit) hook_enable=$($record.hook_enable_exit) name_size=$($record.act_name_size_exit) color=$($record.act_color_exit) children=$($record.act_children_exit) walk=$($record.act_walk_exit) world_part=$($record.act_world_part_exit) dump_hook=$($record.dump_hook_exit) alive=$($record.alive_at_end)"
if ($record.note) { Log "NOTE: $($record.note)" }
}
