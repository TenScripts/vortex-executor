import pathlib
p = pathlib.Path('tools/runner/Live-VortexScan.ps1')
s = p.read_text(encoding='utf-8')

# 1. Add session restore detection before Stop-Vortex in main try block
old1 = """Stop-Vortex
if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }"""
new1 = """$sessionFile = Join-Path $appData 'session.json'
$restored = (Test-Path -LiteralPath $sessionFile) -and ((Get-Item -LiteralPath $sessionFile -ErrorAction SilentlyContinue).Length -gt 0)
Log "session_restore_check restored=$restored path=$sessionFile"
Stop-Vortex
if (-not $restored) {
  if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
} else {
  Log 'restored session.json present; keeping appData for session reuse'
}
if (Test-Path -LiteralPath $ipcRoot) { Remove-Item -LiteralPath $ipcRoot -Recurse -Force -ErrorAction SilentlyContinue }"""
assert old1 in s, 'stop-vortex block not found'
s = s.replace(old1, new1, 1)

# 2. Replace sign-in block with restored-aware version
old2 = """$signed = $false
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
if (-not $signed) { throw 'sign-in not confirmed: signed-in menu not shown after 2 attempts; stopping before game path' }"""
new2 = """$signed = $restored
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
}"""
assert old2 in s, 'signin block not found'
s = s.replace(old2, new2, 1)

# 3. After SIGNED_IN_CONFIRMED log, copy session.json to resultDir
old3 = "Log 'SIGNED_IN_CONFIRMED signed-in menu visible'\nforeach ($l in (Get-SettingsInfo).Lines) { Log \"settings_after_signin $l\" }"
new3 = """Log 'SIGNED_IN_CONFIRMED signed-in menu visible'
foreach ($l in (Get-SettingsInfo).Lines) { Log "settings_after_signin $l" }
$sessionSrc = Join-Path $appData 'session.json'
if (Test-Path -LiteralPath $sessionSrc) {
  Copy-Item -LiteralPath $sessionSrc -Destination (Join-Path $script:resultDir 'session.json') -Force
  Log "session_copied size=$((Get-Item -LiteralPath $sessionSrc).Length) path=$sessionSrc"
} else {
  Log 'session.json not found after sign-in'
}"""
assert old3 in s, 'signed-in log not found'
s = s.replace(old3, new3, 1)

# 4. Harden Send-SigninAttempt: guard empty password + fallback typing
old4 = """function Send-SigninAttempt {
param([int]$Attempt)
$ci = Get-ClientInfo"""
new4 = """function Send-SigninAttempt {
param([int]$Attempt)
if ([string]::IsNullOrWhiteSpace($env:VORTEX_USER)) { throw 'VORTEX_USER empty; refusing sign-in' }
if ([string]::IsNullOrWhiteSpace($env:VORTEX_PASS)) { throw 'VORTEX_PASS empty; refusing sign-in (never ENTER on empty password)' }
$ci = Get-ClientInfo"""
assert old4 in s, 'Send-SigninAttempt not found'
s = s.replace(old4, new4, 1)

# 5. Replace Paste-Text username with field-change checked fallback using UniTyper
old5 = """Paste-Text $env:VORTEX_USER
Start-Sleep -Milliseconds 1200
Save-Shot "signin-$Attempt-2-user-entered.png""""
new5 = """$ux = 511; $uy = 332
$beforeU = Get-Pixel $ux $uy
Paste-Text $env:VORTEX_USER
Start-Sleep -Milliseconds 1200
$afterU = Get-Pixel $ux $uy
if ($beforeU.R -eq $afterU.R -and $beforeU.G -eq $afterU.G -and $beforeU.B -eq $afterU.B) {
  Log "username field unchanged after paste; falling back to UniTyper"
  Click-Rel $ux $uy "username box fallback $Attempt"
  Start-Sleep -Milliseconds 400
  Type-Text $env:VORTEX_USER
  Start-Sleep -Milliseconds 800
}
Save-Shot "signin-$Attempt-2-user-entered.png""""
assert old5 in s, 'username paste block not found'
s = s.replace(old5, new5, 1)

old6 = """Paste-Text $env:VORTEX_PASS
Start-Sleep -Milliseconds 1200
Save-Shot "signin-$Attempt-3-pass-entered.png""""
new6 = """$px = 511; $py = 410
$beforeP = Get-Pixel $px $py
Paste-Text $env:VORTEX_PASS
Start-Sleep -Milliseconds 1200
$afterP = Get-Pixel $px $py
if ($beforeP.R -eq $afterP.R -and $beforeP.G -eq $afterP.G -and $beforeP.B -eq $afterP.B) {
  Log "password field unchanged after paste; falling back to UniTyper"
  Click-Rel $px $py "password box fallback $Attempt"
  Start-Sleep -Milliseconds 400
  Type-Text $env:VORTEX_PASS
  Start-Sleep -Milliseconds 800
}
Save-Shot "signin-$Attempt-3-pass-entered.png""""
assert old6 in s, 'password paste block not found'
s = s.replace(old6, new6, 1)

p.write_text(s, encoding='utf-8', newline='')
print('session restore patch applied')
