$here = $PSScriptRoot
$parts = @('Live-Util.part1.ps1','Live-Util.part2.ps1')
$code = ($parts | ForEach-Object { [System.IO.File]::ReadAllText((Join-Path $here $_)) }) -join ''
$impl = Join-Path $here 'Live-Util.impl.ps1'
[System.IO.File]::WriteAllText($impl, $code, [System.Text.Encoding]::UTF8)
. $impl
