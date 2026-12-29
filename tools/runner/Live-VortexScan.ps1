param(
[Parameter(Mandatory = $true)][string]$VortexExe,
[Parameter(Mandatory = $true)][string]$BinDir,
[Parameter(Mandatory = $true)][string]$OutDir
)
$here = $PSScriptRoot
$parts = @('Live-VortexScan.part1.ps1','Live-VortexScan.part2.ps1','Live-VortexScan.part3.ps1')
$code = ($parts | ForEach-Object { [System.IO.File]::ReadAllText((Join-Path $here $_)) }) -join ''
$impl = Join-Path $here 'Live-VortexScan.impl.ps1'
[System.IO.File]::WriteAllText($impl, $code, [System.Text.Encoding]::UTF8)
& $impl -VortexExe $VortexExe -BinDir $BinDir -OutDir $OutDir
