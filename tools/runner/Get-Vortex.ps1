param(
    [Parameter(Mandatory = $true)][string]$OutFile,
    [string]$ArchiveUrl = '',
    [string]$Token = '',
    [string]$PartsDir = ''
)

# Stages the exact Vortex 0.12.0 client used by the executor tests.
# Sources, in order:
#   1. Two Vortex.exe.partNN files in -PartsDir.
#   2. A zip archive at -ArchiveUrl that contains Vortex.exe or the parts.
#   3. The private v0.12.0 release asset, using -Token.

$ErrorActionPreference = 'Stop'
$expectedSize = 141386752
$expectedHash = 'e36e4da70963e03edee1caf4e5a478231f253a41062f5f7551240daa8165a932'

function Test-VortexFile {
    param([Parameter(Mandatory = $true)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path)) { return $false }
    $item = Get-Item -LiteralPath $Path
    $hash = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $ok = ($item.Length -eq $expectedSize -and $hash -eq $expectedHash)
    Write-Host "candidate: $Path size=$($item.Length) sha256=$hash ok=$ok"
    return $ok
}

function Join-VortexParts {
    param(
        [Parameter(Mandatory = $true)][string]$PartDirectory,
        [Parameter(Mandatory = $true)][string]$Destination
    )

    $parts = @(Get-ChildItem -LiteralPath $PartDirectory -Filter 'Vortex.exe.part*' -File | Sort-Object Name)
    if ($parts.Count -eq 0) { throw "No Vortex.exe.part* files in $PartDirectory" }

    $parent = Split-Path -Parent $Destination
    if ($parent) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    $out = [IO.File]::Create($Destination)
    try {
        foreach ($part in $parts) {
            $in = [IO.File]::OpenRead($part.FullName)
            try { $in.CopyTo($out) } finally { $in.Dispose() }
        }
    } finally {
        $out.Dispose()
    }
    Write-Host "joined $($parts.Count) part(s) from $PartDirectory"
}

$parent = Split-Path -Parent $OutFile
if ($parent) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }

if (Test-VortexFile -Path $OutFile) {
    Write-Host 'VORTEX_STAGE_OK source=existing'
    exit 0
}

if ($PartsDir -and (Test-Path -LiteralPath $PartsDir)) {
    Join-VortexParts -PartDirectory $PartsDir -Destination $OutFile
}
elseif ($ArchiveUrl) {
    $zip = Join-Path $env:RUNNER_TEMP 'vortex-release.zip'
    $extract = Join-Path $env:RUNNER_TEMP 'vortex-release'
    if (Test-Path -LiteralPath $extract) { Remove-Item -LiteralPath $extract -Recurse -Force }
    Write-Host 'downloading Vortex archive'
    Invoke-WebRequest -Uri $ArchiveUrl -OutFile $zip -MaximumRedirection 10
    Write-Host "downloaded $((Get-Item -LiteralPath $zip).Length) bytes"
    Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force

    $single = @(Get-ChildItem -LiteralPath $extract -Recurse -Filter 'Vortex.exe' -File)
    if ($single.Count -eq 1) {
        Copy-Item -LiteralPath $single[0].FullName -Destination $OutFile -Force
        Write-Host "copied Vortex.exe from $($single[0].FullName)"
    }
    else {
        $part01 = @(Get-ChildItem -LiteralPath $extract -Recurse -Filter 'Vortex.exe.part01' -File)
        if ($part01.Count -ne 1) { throw 'The archive contains neither one Vortex.exe nor Vortex.exe.part01' }
        Join-VortexParts -PartDirectory $part01[0].DirectoryName -Destination $OutFile
    }
}
elseif ($Token) {
    $headers = @{
        Authorization          = "Bearer $Token"
        Accept                 = 'application/octet-stream'
        'X-GitHub-Api-Version' = '2022-11-28'
    }
    Write-Host 'downloading Vortex.exe release asset 954769872 from TenScripts/vortex-win'
    Invoke-WebRequest -Uri 'https://api.github.com/repos/TenScripts/vortex-win/releases/assets/954769872' `
        -Headers $headers -OutFile $OutFile -MaximumRedirection 10
}
else {
    throw 'No Vortex source was provided.'
}

if (-not (Test-VortexFile -Path $OutFile)) {
    throw 'Vortex.exe did not match the expected size and SHA-256.'
}

Write-Host 'VORTEX_STAGE_OK source=downloaded'
