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
    [RunnerInput]::Activate($h)
    Start-Sleep -Milliseconds 150
    [RunnerInput]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 150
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
[RunnerInput]::Activate((Get-VortexWin))
Start-Sleep -Milliseconds 700
[RunnerInput]::SetForegroundWindow((Get-VortexWin)) | Out-Null
Start-Sleep -Milliseconds 200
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
started_at = (Get-Date).ToUniversalTime().ToString