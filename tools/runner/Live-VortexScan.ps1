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
Set-Content -Path $script:report -Value "Vortex live scan - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8
$record = [ordered]@{
started_at = (Get-Date).ToUniversalTime().ToString('o')
vortex_pid = $null
injector_exit = $null
inject_ok = $false
sample_exit = $null
hook_enable_exit = $null
hook_meta = ''
hook_meta_end = ''
act_name_size_exit = $null
act_color_exit = $null
act_children_exit = $null
act_walk_exit = $null
dump_hook_exit = $null
dump_hook_output = ''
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
Start-Vortex
$record.vortex_pid = $script:proc.Id
Log 'waiting 20s for the main menu'
Start-Sleep -Seconds 20
$h = Get-VortexWin
[RunnerInput]::Activate($h)
Start-Sleep -Milliseconds 700
Log "activated $((Describe-Window))"
Save-Shot '01-menu.png'
$st0 = Menu-State
Log "menu state before sign-in: $st0"
$ci = Get-ClientInfo
Click-Rel ($ci.Width * 0.935) ($ci.Height * 0.06) 'sign-in button'
Start-Sleep -Seconds 4
$ci = Get-ClientInfo
Click-Rel ($ci.Width * 0.5) ($ci.Height * 0.38) 'login name field'
Start-Sleep -Milliseconds 400
Paste-Text $env:VORTEX_USER
Start-Sleep -Milliseconds 300
[System.Windows.Forms.SendKeys]::SendWait('{TAB}')
Start-Sleep -Milliseconds 400
Paste-Text $env:VORTEX_PASS
Start-Sleep -Milliseconds 400
[System.Windows.Forms.SendKeys]::SendWait('{ENTER}')
Start-Sleep -Seconds 10
Save-Shot '02-after-signin.png'
foreach ($sdir in @((Join-Path $env:APPDATA 'Vortex'), (Join-Path $env:LOCALAPPDATA 'Vortex'))) {
$sf = Join-Path $sdir 'settings.json'
$ssz = 0
if (Test-Path -LiteralPath $sf) { $ssz = (Get-Item -LiteralPath $sf).Length }
Log "settings file $sf exists=$(Test-Path -LiteralPath $sf) size=$ssz"
}
$stAfterSignin = Menu-State
Log "menu state after sign-in attempt: $stAfterSignin"
Log 'stopping Vortex, then starting with --game using saved sign-in'
Stop-Vortex
$script:proc = $null
Start-Vortex @('--game')
$record.vortex_pid = $script:proc.Id
Start-Sleep -Seconds 25
Save-Shot '03-game-arg.png'
$stGame = Menu-State
Log "after --game $((Describe-Window)) state=$stGame"
if ($stGame -ne 'other') {
Log "start mode --game state=$stGame; using click fallback"
$ci = Get-ClientInfo
if ($stGame -eq 'menu') {
Click-Rel ($ci.Width * 0.11) ($ci.Height * 0.39) 'first game card'
Start-Sleep -Seconds 5
Save-Shot '03b-after-card.png'
$stGame = Menu-State
Log "menu state after card click: $stGame"
}
if ($stGame -eq 'detail') {
$ci = Get-ClientInfo
Click-Rel ($ci.Width * 0.88) ($ci.Height * 0.855) 'play button'
Start-Sleep -Seconds 35
Save-Shot '04-after-play.png'
$stGame = Menu-State
Log "menu state after play click: $stGame"
}
}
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
@{ N='walk'; F='act_walk.luau' }
)
foreach ($a in $acts) {
if ($a.N -eq 'walk') {
$hw = Get-VortexWin
[RunnerInput]::SetForegroundWindow($hw) | Out-Null
[RunnerInput]::KeyDown(0x57)
Start-Sleep -Milliseconds 1000
}
$af = Join-Path $PSScriptRoot $a.F
$r = Invoke-Tool -Label ("act_" + $a.N) -Exe $runner -ToolArgs @('--pid', "$($script:proc.Id)", '--file', $af, '--timeout', '10') -SaveName ("act_" + $a.N + ".txt")
$record[("act_" + $a.N + "_exit")] = $r.ExitCode
if ($a.N -eq 'walk') { [RunnerInput]::KeyUp(0x57) }
}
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
$phex = Read-Hex $script:proc.Id ($base + 0x2329030) 24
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
Log "LIVE_SCAN_SUMMARY pid=$($record.vortex_pid) inject=$($record.injector_exit) sample=$($record.sample_exit) hook_enable=$($record.hook_enable_exit) name_size=$($record.act_name_size_exit) color=$($record.act_color_exit) children=$($record.act_children_exit) walk=$($record.act_walk_exit) dump_hook=$($record.dump_hook_exit) alive=$($record.alive_at_end)"
if ($record.note) { Log "NOTE: $($record.note)" }
}
