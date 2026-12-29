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

function Paste-Text {
    param([string]$Text)
    $h = Get-VortexWin
    [RunnerInput]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 300
    $ok = $false
    for ($t = 0; $t -lt 5 -and -not $ok; $t++) {
        try { Set-Clipboard -Value $Text; $ok = $true } catch { Start-Sleep -Milliseconds 200 }
    }
    Start-Sleep -Milliseconds 500
    for ($t = 0; $t -lt 5; $t++) {
        try { if ((Get-Clipboard -Raw) -eq $Text) { break } } catch {}
        try { Set-Clipboard -Value $Text } catch {}
        Start-Sleep -Milliseconds 200
    }
    [RunnerInput]::Paste()
    Start-Sleep -Milliseconds 900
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
$ci = Get-ClientInfo
Log "signin attempt $Attempt rect client_screen=($($ci.Left),$($ci.Top))-($($ci.Right),$($ci.Bottom)) client_size=$($ci.Width)x$($ci.Height)"
[RunnerInput]::SetForegroundWindow((Get-VortexWin)) | Out-Null
Start-Sleep -Milliseconds 300
Click-Rel 957 65 "sign-in button attempt $Attempt"
Start-Sleep -Seconds 6
Save-Shot "signin-$Attempt-0-form.png"
Click-Rel 511 354 "username box attempt $Attempt"
Start-Sleep -Milliseconds 700
Save-Shot "signin-$Attempt-1-username-focus.png"
Paste-Text $env:VORTEX_USER
Start-Sleep -Milliseconds 1200
Save-Shot "signin-$Attempt-2-user-entered.png"
Click-Rel 511 410 "password box attempt $Attempt"
Start-Sleep -Milliseconds 700
Save-Shot "signin-$Attempt-2b-password-focus.png"
Paste-Text $env:VORTEX_PASS
Start-Sleep -Milliseconds 1200
Save-Shot "signin-$Attempt-3-pass-entered.png"
Click-Rel 511 470 "sign-in submit attempt $Attempt"
Start-Sleep -Seconds 12
if ($Attempt -eq 1) { Save-Shot '02-after-signin.png' } elseif ($Attempt -eq 2) { Save-Shot '02b-after-signin-retry.png' } else { Save-Shot '03a-after-relogin.png' }
}
. (Join-Path $PSScriptRoot 'Live-Util.ps1')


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
Stop-Vortex
if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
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
$signed = $false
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
Log 'SIGNED_IN_CONFIRMED signed-in menu visible'
foreach ($l in (Get-SettingsInfo).Lines) { Log "settings_after_signin $l" }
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
Click-Rel ($ci.Width * 0.11) ($ci.Height * 0.39) 'retry first game card'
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
$record.inject_ok = ($inj.ExitCode -eq 0