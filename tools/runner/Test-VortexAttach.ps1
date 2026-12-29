param([string]$VortexExe,[string]$BinDir,[string]$OutDir)
$ErrorActionPreference='Stop'
$resultDir=Join-Path $OutDir 'attach'
New-Item -ItemType Directory -Force -Path $resultDir | Out-Null
$report=Join-Path $resultDir 'attach.txt'
$appData=Join-Path $env:LOCALAPPDATA 'Vortex'
$ipcRoot=Join-Path $env:TEMP 'vortex_exec'
$injector=Join-Path $BinDir 'VxInjector.exe'
$runner=Join-Path $BinDir 'VxRun.exe'
$dll=Join-Path $BinDir 'VxDll.dll'
function Log([string]$t){ $t | Tee-Object -FilePath $report -Append | Out-Host }
function Stop-Vortex{ Get-Process -Name 'Vortex' -EA SilentlyContinue | ForEach-Object { try { Stop-Process -Id $_.Id -Force -EA Stop } catch {} }; Start-Sleep -Milliseconds 800 }
function Invoke-Tool([string]$Label,[string]$Exe,[string[]]$ToolArgs){
  Log "`n$ $Exe $($ToolArgs -join ' ')"
  $lines=@(& $Exe @ToolArgs 2>&1 | ForEach-Object { "$_" })
  $code=$LASTEXITCODE
  foreach($l in $lines){ Log $l }
  Log "[$Label exit=$code]"
  return [pscustomobject]@{ Text=($lines -join "`n"); ExitCode=$code }
}
Set-Content -Path $report -Value "Round A - $((Get-Date).ToUniversalTime().ToString('o'))" -Encoding utf8
$process=$null
try {
  Stop-Vortex
  if(Test-Path $appData){ Remove-Item $appData -Recurse -Force -EA SilentlyContinue }
  if(Test-Path $ipcRoot){ Remove-Item $ipcRoot -Recurse -Force -EA SilentlyContinue }
  foreach($k in @('WGPU_BACKEND','WGPU_POWER_PREF','WGPU_FORCE_FALLBACK_ADAPTER','WGPU_ADAPTER_NAME')){ Remove-Item "Env:$k" -EA SilentlyContinue }
  $env:WGPU_BACKEND='dx12'; $env:WGPU_FORCE_FALLBACK_ADAPTER='1'; $env:WGPU_POWER_PREF='low'
  $stdout=Join-Path $resultDir 'vortex-stdout.txt'
  $stderr=Join-Path $resultDir 'vortex-stderr.txt'
  $started=Get-Date
  $process=Start-Process -FilePath $VortexExe -WorkingDirectory (Split-Path -Parent $VortexExe) -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
  Log "started Vortex PID $($process.Id)"
  $deadline=$started.AddSeconds(40)
  $seen=$false
  while((Get-Date) -lt $deadline){
    Start-Sleep -Milliseconds 500
    try{ $process.Refresh() }catch{}
    if($process.HasExited){ break }
    if($process.MainWindowHandle -ne [IntPtr]::Zero){ $seen=$true; Log "window seen after $([math]::Round(((Get-Date)-$started).TotalSeconds,1))s: $($process.MainWindowTitle)"; break }
  }
  if(-not $seen){ throw 'no window within 40s' }
  Start-Sleep -Seconds 10
  try{ $process.Refresh() }catch{}
  if($process.HasExited){ throw "Vortex exited before inject (exit=$($process.ExitCode))" }
  Log "still running after settle"
  $inj=Invoke-Tool 'inject' $injector @('--pid',"$($process.Id)",'--dll',$dll,'--wait','7')
  $ipcPidDir=Join-Path $ipcRoot "$($process.Id)"
  New-Item -ItemType Directory -Force -Path $ipcPidDir | Out-Null
  # control 20s
  Start-Sleep -Seconds 20
  try{ $process.Refresh() }catch{}
  if($process.HasExited){ $n='Vortex died within 20s after inject (before hook enable)'; Log $n; throw $n }
  Log "control: alive 20s after inject"
  # enable hook, no self_test
  $en=Invoke-Tool 'enable-hook' $runner @('--pid',"$($process.Id)",'--enable-hook')
  Log $en.Text
  # poll 60s
  $aliveFile=Join-Path $resultDir 'alive.txt'
  Set-Content -Path $aliveFile -Value '' -Encoding utf8
  for($s=5;$s -le 60;$s+=5){
    Start-Sleep -Seconds 5
    $alive=0
    try{ $process.Refresh(); if(-not $process.HasExited){ $alive=1 } }catch{ $alive=0 }
    $line="$s alive=$alive"
    Add-Content -Path $aliveFile -Value $line -Encoding utf8
    Log $line
    if($s -eq 20 -and $alive -eq 1){
      $dh=Invoke-Tool 'dump-hook' $runner @('--pid',"$($process.Id)",'--dump-hook')
      Set-Content -Path (Join-Path $resultDir 'dump_hook.txt') -Value $dh.Text -Encoding utf8
    }
  }
  try{ $process.Refresh(); $aliveEnd=(-not $process.HasExited) }catch{ $aliveEnd=$false }
  Log "Vortex alive at end: $aliveEnd"
  # copy ipc + logs
  $ipcOut=Join-Path $resultDir 'ipc'
  New-Item -ItemType Directory -Force -Path $ipcOut | Out-Null
  if($process){
    $pd=Join-Path $ipcRoot "$($process.Id)"
    if(Test-Path $pd){ Copy-Item -Path (Join-Path $pd '*') -Destination $ipcOut -Force -EA SilentlyContinue }
  }
  $logsOut=Join-Path $resultDir 'vortex-logs'
  if(Test-Path (Join-Path $appData 'logs')){ Copy-Item -LiteralPath (Join-Path $appData 'logs') -Destination $logsOut -Recurse -Force -EA SilentlyContinue }
}
catch {
  if(-not $record){} 
  Log "ERROR: $($_.Exception.Message)"
}
finally {
  Stop-Vortex
  Log "`nROUND_A_DONE"
}
