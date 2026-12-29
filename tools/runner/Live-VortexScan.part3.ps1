 -and $inj.Text -match 'INJECT_OK')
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
