param()
$ErrorActionPreference = 'SilentlyContinue'
$h = Split-Path -Parent $MyInvocation.MyCommand.Path
cd $h

# 1. Make sure Vortex runs.
if (-not (Get-Process Vortex -ea 0)) {
  $v = (gci -Path $env:ProgramFiles, $env:LOCALAPPDATA -Recurse -Filter Vortex.exe -ea 0 | select -First 1).FullName
  if ($v) { Start-Process $v; Write-Host "Started Vortex, waiting 20 s..."; Start-Sleep 20 }
}
$p = (Get-Process Vortex | select -First 1).Id
Write-Host "PID $p"

$tmp = Join-Path $env:TEMP "VortexExec\$p"
$tmpDiag = Join-Path $tmp 'diag.txt'
$tmpProg = Join-Path $tmp 'diag.progress'
Remove-Item $tmpDiag -Force -ea 0
Remove-Item $tmpProg -Force -ea 0

# 2. Inject.
& "$h\VxInjector.exe" --pid $p --dll "$h\VxDll.dll" --wait 15
Write-Host "Injected. The scan runs inside Vortex and takes up to 45 s."

# 3. Trigger an on-demand scan and poll for the result file (90 s max).
#    The old script waited a fixed 10 s, but the scan needs longer, so
#    diag.txt looked empty.
$runOut = Join-Path $h 'diag_run.txt'
Remove-Item $runOut -Force -ea 0
$rx = Start-Process -FilePath "$h\VxRun.exe" -ArgumentList @('--pid', $p, '--diag') `
      -RedirectStandardOutput $runOut -RedirectStandardError "$h\diag_run.err" -PassThru -NoNewWindow

$startAt = Get-Date
$deadline = $startAt.AddSeconds(120)
$lastProg = ''
$found = $false
while ((Get-Date) -lt $deadline) {
  if (Test-Path $tmpProg) {
    $t = (Get-Content $tmpProg -Raw -ea 0)
    if ($t) { $t = $t.Trim() }
    if ($t -and $t -ne $lastProg) {
      $el = [int]((Get-Date) - $startAt).TotalSeconds
      Write-Host ("  [{0,2}s] {1}" -f $el, $t)
      $lastProg = $t
    }
  }
  if (Test-Path $tmpDiag) {
    # Wait for the file to be stable for one poll before copying it.
    Start-Sleep -Milliseconds 600
    if (Test-Path $tmpDiag) { $found = $true; break }
  }
  Start-Sleep -Milliseconds 700
}

if (-not $found) {
  Write-Host "No diag.txt after 90 s. Still copying anything that exists."
}

# 4. Copy every evidence file next to this script.
$copied = @()
foreach ($f in @('diag.txt', 'diag.progress', 'status.txt', 'real_tree.txt', 'scan.started', 'scan.done', 'diag.written', 'dump_lua.txt', 'dump_hook.txt')) {
  $src = Join-Path $tmp $f
  if (Test-Path $src) { Copy-Item $src (Join-Path $h $f) -Force; $copied += $f }
}
if (Test-Path $runOut) { Copy-Item $runOut (Join-Path $h 'diag_run.txt') -Force }

if (Test-Path (Join-Path $h 'diag.txt')) {
  Write-Host ""
  Write-Host "diag.txt copied. Reason line:"
  (Select-String -Path (Join-Path $h 'diag.txt') -Pattern '^reason=' | Select-Object -First 1).Line
  Write-Host "Evidence summary:"
  Select-String -Path (Join-Path $h 'diag.txt') -Pattern '^(lua_state_candidates|instance_name_hits|string_cluster_refs|guard_string_refs|candidate_pointers)=' | ForEach-Object { $_.Line }
} else {
  Write-Host "diag.txt is still missing. Is Vortex inside a game world (not the menu)?"
}

# 4b. Trigger an on-demand Lua structure dump and poll for it (120 s max).
$dumpOut = Join-Path $h 'dump_lua_run.txt'
Remove-Item $dumpOut -Force -ea 0
$rx2 = Start-Process -FilePath "$h\VxRun.exe" -ArgumentList @('--pid', $p, '--dump-lua') `
      -RedirectStandardOutput $dumpOut -RedirectStandardError "$h\dump_lua_run.err" -PassThru -NoNewWindow

$startAt2 = Get-Date
$deadline2 = $startAt2.AddSeconds(120)
$found2 = $false
while ((Get-Date) -lt $deadline2) {
  if (Test-Path (Join-Path $tmp 'dump_lua.txt')) { $found2 = $true; break }
  Start-Sleep -Milliseconds 700
}
if (Test-Path (Join-Path $tmp 'dump_lua.txt')) { Copy-Item (Join-Path $tmp 'dump_lua.txt') (Join-Path $h 'dump_lua.txt') -Force }
if (Test-Path $dumpOut) { Copy-Item $dumpOut (Join-Path $h 'dump_lua_run.txt') -Force }
if (-not $rx2.HasExited) { Stop-Process -Id $rx2.Id -Force -ea 0 }
Write-Host "dump_lua.txt found=$found2"

# 4b2. Enable the instance-access hook (opt-in) before dumping.
$enableTrigger = Join-Path $tmp 'hook.enable'
New-Item -ItemType File -Path $enableTrigger -Force | Out-Null
Start-Sleep -Seconds 2

# 4c. Trigger an on-demand instance-access hook dump and poll for it.
$hookOut = Join-Path $h 'dump_hook_run.txt'
Remove-Item $hookOut -Force -ea 0
$rx3 = Start-Process -FilePath "$h\VxRun.exe" -ArgumentList @('--pid', $p, '--dump-hook') `
    -RedirectStandardOutput $hookOut -RedirectStandardError "$h\dump_hook_run.err" -PassThru -NoNewWindow
$startAt3 = Get-Date
$deadline3 = $startAt3.AddSeconds(120)
$found3 = $false
while ((Get-Date) -lt $deadline3) {
  if (Test-Path (Join-Path $tmp 'dump_hook.txt')) { $found3 = $true; break }
  Start-Sleep -Seconds 1
}
if (Test-Path (Join-Path $tmp 'dump_hook.txt')) { Copy-Item (Join-Path $tmp 'dump_hook.txt') (Join-Path $h 'dump_hook.txt') -Force }
if (-not $rx3.HasExited) { Stop-Process -Id $rx3.Id -Force -ea 0 }
Write-Host "dump_hook.txt found=$found3"

# 5. Copy the Vortex log too; it helps with attach problems.
$lg = Join-Path $env:LOCALAPPDATA 'Vortex\logs\vortex.log'
if (Test-Path $lg) { Copy-Item $lg (Join-Path $h 'vortex.log') -Force }

if (-not $rx.HasExited) { Stop-Process -Id $rx.Id -Force -ea 0 }
Write-Host ""
Write-Host "Files in this folder: $($copied -join ', ')"
