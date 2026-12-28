param()
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $here
function Find-VortexExe {
    $candidates = @()
    $roots = @($env:ProgramFiles, $env:LOCALAPPDATA)
    foreach ($r in $roots) {
        if ($r -and (Test-Path $r)) {
            Get-ChildItem -Path $r -Recurse -Filter 'Vortex.exe' -ErrorAction SilentlyContinue | ForEach-Object { $candidates += $_.FullName }
        }
    }
    return $candidates
}
