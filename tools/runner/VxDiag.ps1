# VxDiag.ps1 - run on Hamza's PC to produce diag.txt for the executor team.
# Called by VxDiag.cmd. Do not edit unless you know what you are doing.
param()

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $here

function Find-VortexExe {
    $candidates = @()
