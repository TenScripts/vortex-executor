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
$record.inject_ok = ($inj.ExitCode -eq 0 -and $inj.Text -match 'INJECT_OK')
if (-not $record.inject_ok) { throw 'injection did not report INJECT_OK' }
