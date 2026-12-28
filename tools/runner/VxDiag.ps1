param()
$ErrorActionPreference='SilentlyContinue'
$h=Split-Path -Parent $MyInvocation.MyCommand.Path
cd $h
if(-not(Get-Process Vortex -ea 0)){
  $v=(gci -Path $env:ProgramFiles,$env:LOCALAPPDATA -Recurse -Filter Vortex.exe -ea 0|select -First 1).FullName
  if($v){Start-Process $v;sleep 20}
}
$p=(Get-Process Vortex|select -First 1).Id
Write-Host "PID $p"
&"$h\VxInjector.exe" --pid $p --dll "$h\VxDll.dll" --wait 15
sleep 5
&"$h\VxRun.exe" --pid $p --diag>"$h\diag.txt"
$w=Join-Path $env:TEMP "VortexExec\$p\diag.txt"
if(Test-Path $w){Copy-Item $w "$h\diag.txt" -Force}
Write-Host 'DONE send diag.txt back'
