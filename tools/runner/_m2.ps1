param()
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $here
function F {
    $c = @()
    return $c
}
Write-Host 'hi'
