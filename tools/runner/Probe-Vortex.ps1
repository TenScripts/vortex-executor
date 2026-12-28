param(
    [Parameter(Mandatory = $true)][string]$VortexExe,
    [Parameter(Mandatory = $true)][string]$OutDir
)

# Launches the real Vortex client on a Windows runner under several renderer and
# command-line cases. Each case records the process state, a screenshot, and the
# new Vortex log lines. The script never fails just because a case fails to
# start; the evidence is uploaded for review.

$ErrorActionPreference = 'Stop'
$appData = Join-Path $env:LOCALAPPDATA 'Vortex'
$logDir = Join-Path $appData 'logs'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$caseRoot = Join-Path $OutDir 'cases'
New-Item -ItemType Directory -Force -Path $caseRoot | Out-Null

function Write-Section {
    param([string]$Path, [string]$Title, [scriptblock]$Body)
    "===== $Title =====" | Out-File -FilePath $Path -Append -Encoding utf8
    try {
        (& $Body 2>&1 | Out-String).TrimEnd() | Out-File -FilePath $Path -Append -Encoding utf8
    }
    catch {
        "ERROR: $($_.Exception.Message)" | Out-File -FilePath $Path -Append -Encoding utf8
    }
    '' | Out-File -FilePath $Path -Append -Encoding utf8
}

function Get-LogSnapshot {
    $map = @{}
    if (Test-Path -LiteralPath $logDir) {
        foreach ($file in Get-ChildItem -LiteralPath $logDir -File -ErrorAction SilentlyContinue) {
            try { $map[$file.FullName] = @(Get-Content -LiteralPath $file.FullName -ErrorAction Stop) } catch {}
        }
    }
    return $map
}

function Get-LogDelta {
    param([hashtable]$Before, [hashtable]$After)
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($file in ($After.Keys | Sort-Object)) {
        if (-not $Before.ContainsKey($file)) {
            $lines.Add("----- NEW FILE: $file -----")
            foreach ($line in $After[$file]) { $lines.Add($line) }
            continue
        }
        $old = @($Before[$file])
        $new = @($After[$file])
        if ($new.Count -ge $old.Count) {
            $start = $old.Count
        }
        else {
            $lines.Add("----- ROTATED/TRUNCATED: $file -----")
            $start = 0
        }
        if ($new.Count -gt $start) {
            $lines.Add("----- $file -----")
            for ($i = $start; $i -lt $new.Count; $i++) { $lines.Add($new[$i]) }
        }
    }
    foreach ($file in ($Before.Keys | Sort-Object)) {
        if (-not $After.ContainsKey($file)) { $lines.Add("----- REMOVED: $file -----") }
    }
    return $lines.ToArray()
}

function Copy-VortexEvidence {
    $dest = Join-Path $OutDir 'appdata'
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    if (Test-Path -LiteralPath $appData) {
        foreach ($file in Get-ChildItem -LiteralPath $appData -Recurse -File -ErrorAction SilentlyContinue) {
            if ($file.Length -gt 4MB) { continue }
            $rel = $file.FullName.Substring($appData.Length).TrimStart('\', '/')
            $target = Join-Path $dest $rel
            $targetDir = Split-Path -Parent $target
            New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
            Copy-Item -LiteralPath $file.FullName -Destination $target -Force -ErrorAction SilentlyContinue
        }
    }
}

function Save-Screenshot {
    param([string]$Path)
    try {
        Add-Type -AssemblyName System.Windows.Forms
        Add-Type -AssemblyName System.Drawing
        $bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $bitmap = New-Object System.Drawing.Bitmap $bounds.Width, $bounds.Height
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        try {
            $graphics.CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
            $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
        }
        finally {
            $graphics.Dispose()
            $bitmap.Dispose()
        }
        return $true
    }
    catch {
        "screenshot failed: $($_.Exception.Message)" | Out-File -FilePath (Join-Path $OutDir 'screenshot-errors.txt') -Append -Encoding utf8
        return $false
    }
}

function Stop-AllVortex {
    Get-Process -Name 'Vortex' -ErrorAction SilentlyContinue | ForEach-Object {
        try { Stop-Process -Id $_.Id -Force -ErrorAction Stop } catch {}
    }
    Start-Sleep -Milliseconds 800
}

function Invoke-VortexCase {
    param(
        [string]$Name,
        [string[]]$VortexArgs = @(),
        [hashtable]$EnvVars = @{},
        [int]$NoWindowSeconds = 22,
        [int]$SettleSeconds = 8
    )

    $caseDir = Join-Path $caseRoot $Name
    New-Item -ItemType Directory -Force -Path $caseDir | Out-Null
    $summaryPath = Join-Path $OutDir 'cases.txt'

    Stop-AllVortex
    foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME', 'WGPU_DX12_COMPILER', 'WGPU_DEVICE_LOST_ON_ERROR')) {
        Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue
    }
    foreach ($key in $EnvVars.Keys) { Set-Item -Path "Env:$key" -Value ([string]$EnvVars[$key]) }

    Write-Host ''
    Write-Host "=== CASE $Name ==="
    Write-Host ("args: " + ($VortexArgs -join ' '))
    Write-Host ("env: " + (($EnvVars.Keys | Sort-Object | ForEach-Object { "$_=$($EnvVars[$_])" }) -join ' '))

    $before = Get-LogSnapshot
    $stdout = Join-Path $caseDir 'stdout.txt'
    $stderr = Join-Path $caseDir 'stderr.txt'
    $started = Get-Date
    $windowSeen = $false
    $windowAt = $null
    $windowTitle = ''
    $windowHandle = 0L
    $screenshot = $false

    $startParams = @{
        FilePath               = $VortexExe
        WorkingDirectory       = (Split-Path -Parent $VortexExe)
        PassThru               = $true
        RedirectStandardOutput = $stdout
        RedirectStandardError  = $stderr
    }
    if ($VortexArgs.Count -gt 0) { $startParams.ArgumentList = $VortexArgs }
    $process = Start-Process @startParams
    Write-Host "started PID $($process.Id)"

    $deadline = $started.AddSeconds($NoWindowSeconds)
    $settleUntil = $null
    while ($true) {
        Start-Sleep -Milliseconds 500
        try { $process.Refresh() } catch {}
        if ($process.HasExited) { break }

        if (-not $windowSeen) {
            try {
                if ($process.MainWindowHandle -ne [IntPtr]::Zero) {
                    $windowSeen = $true
                    $windowHandle = $process.MainWindowHandle.ToInt64()
                    $windowTitle = $process.MainWindowTitle
                    $windowAt = ((Get-Date) - $started).TotalSeconds
                    $settleUntil = (Get-Date).AddSeconds($SettleSeconds)
                    Write-Host ("window seen after {0:N1}s: {1}" -f $windowAt, $windowTitle)
                }
            } catch {}
            if (-not $windowSeen -and (Get-Date) -ge $deadline) { break }
        }
        else {
            try { $windowTitle = $process.MainWindowTitle } catch {}
            if ($windowAt -ne $null -and -not $screenshot -and ((Get-Date) -ge $started.AddSeconds($windowAt + 3))) {
                $screenshot = Save-Screenshot -Path (Join-Path $caseDir 'window.png')
            }
            if ((Get-Date) -ge $settleUntil) { break }
        }
    }

    $exitedOnItsOwn = $false
    $exitCode = $null
    try {
        if ($process.HasExited) {
            $exitedOnItsOwn = $true
            $exitCode = $process.ExitCode
        }
    } catch {}

    if (-not $exitedOnItsOwn) {
        if (-not $windowSeen -and -not $screenshot) {
            $screenshot = Save-Screenshot -Path (Join-Path $caseDir 'final-screen.png')
        }
        try { Stop-Process -Id $process.Id -Force -ErrorAction Stop } catch {}
        try { $process.WaitForExit(5000) | Out-Null } catch {}
    }
    Stop-AllVortex

    $after = Get-LogSnapshot
    $delta = Get-LogDelta -Before $before -After $after
    $delta | Set-Content -Path (Join-Path $caseDir 'log-new.txt') -Encoding utf8
    $stdoutText = if (Test-Path -LiteralPath $stdout) { (Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue) } else { '' }
    $stderrText = if (Test-Path -LiteralPath $stderr) { (Get-Content -LiteralPath $stderr -Raw -ErrorAction SilentlyContinue) } else { '' }
    if ([string]::IsNullOrWhiteSpace($stdoutText)) { Remove-Item -LiteralPath $stdout -Force -ErrorAction SilentlyContinue }
    if ([string]::IsNullOrWhiteSpace($stderrText)) { Remove-Item -LiteralPath $stderr -Force -ErrorAction SilentlyContinue }

    if ($exitedOnItsOwn) {
        $result = "exited(exit=$exitCode)"
    }
    elseif ($windowSeen) {
        $result = 'window'
    }
    else {
        $result = "running(no-window after ${NoWindowSeconds}s)"
    }

    $record = [ordered]@{
        case            = $Name
        result          = $result
        pid             = $process.Id
        exit_code       = $exitCode
        window_seen     = $windowSeen
        window_title    = $windowTitle
        window_handle   = if ($windowHandle) { ('0x{0:x}' -f $windowHandle) } else { '' }
        window_after_s  = if ($windowAt -ne $null) { [math]::Round($windowAt, 1) } else { $null }
        screenshot      = $screenshot
        args            = ($VortexArgs -join ' ')
        env             = ($EnvVars.Keys | Sort-Object | ForEach-Object { "$_=$($EnvVars[$_])" }) -join ' '
        new_log_lines   = @($delta).Count
        stdout_bytes    = if ($stdoutText) { $stdoutText.Length } else { 0 }
        stderr_bytes    = if ($stderrText) { $stderrText.Length } else { 0 }
    }
    ($record | ConvertTo-Json -Compress) | Tee-Object -FilePath $summaryPath -Append | Out-Host
    foreach ($line in @($delta)) { Write-Host "  LOG  $line" }
    if ($stderrText) { Write-Host "  STDERR  $($stderrText.Trim())" }
    if ($stdoutText) { Write-Host "  STDOUT  $($stdoutText.Trim())" }

    return [pscustomobject]$record
}

function Invoke-LongVortexCase {
    param(
        [string]$Name,
        [string[]]$VortexArgs = @(),
        [hashtable]$EnvVars = @{},
        [int]$RunSeconds = 60,
        [int[]]$ShotSeconds = @(3, 10, 20, 35, 50)
    )

    $caseDir = Join-Path $caseRoot $Name
    New-Item -ItemType Directory -Force -Path $caseDir | Out-Null
    $timelinePath = Join-Path $caseDir 'timeline.txt'
    $networkPath = Join-Path $caseDir 'network.txt'

    Stop-AllVortex
    foreach ($key in @('WGPU_BACKEND', 'WGPU_POWER_PREF', 'WGPU_FORCE_FALLBACK_ADAPTER', 'WGPU_ADAPTER_NAME', 'WGPU_DX12_COMPILER', 'WGPU_DEVICE_LOST_ON_ERROR')) {
        Remove-Item -Path "Env:$key" -ErrorAction SilentlyContinue
    }
    foreach ($key in $EnvVars.Keys) { Set-Item -Path "Env:$key" -Value ([string]$EnvVars[$key]) }

    Write-Host ''
    Write-Host "=== LONG CASE $Name (${RunSeconds}s) ==="
    Write-Host ("args: " + ($VortexArgs -join ' '))
    Write-Host ("env: " + (($EnvVars.Keys | Sort-Object | ForEach-Object { "$_=$($EnvVars[$_])" }) -join ' '))

    $before = Get-LogSnapshot
    $stdout = Join-Path $caseDir 'stdout.txt'
    $stderr = Join-Path $caseDir 'stderr.txt'
    $started = Get-Date
    $windowSeen = $false
    $windowAt = $null
    $windowTitle = ''
    $windowHandle = 0L

    $startParams = @{
        FilePath               = $VortexExe
        WorkingDirectory       = (Split-Path -Parent $VortexExe)
        PassThru               = $true
        RedirectStandardOutput = $stdout
        RedirectStandardError  = $stderr
    }
    if ($VortexArgs.Count -gt 0) { $startParams.ArgumentList = $VortexArgs }
    $process = Start-Process @startParams
    Write-Host "started PID $($process.Id)"

    $nextShot = 0
    $shots = @($ShotSeconds | Sort-Object)
    $exitedOnItsOwn = $false
    while ($true) {
        Start-Sleep -Milliseconds 500
        try { $process.Refresh() } catch {}
        if ($process.HasExited) { $exitedOnItsOwn = $true; break }
        $elapsed = ((Get-Date) - $started).TotalSeconds
        if (-not $windowSeen) {
            try {
                if ($process.MainWindowHandle -ne [IntPtr]::Zero) {
                    $windowSeen = $true
                    $windowHandle = $process.MainWindowHandle.ToInt64()
                    $windowAt = $elapsed
                    Write-Host ("window seen after {0:N1}s" -f $windowAt)
                }
            } catch {}
        }
        if ($nextShot -lt $shots.Count -and $elapsed -ge $shots[$nextShot]) {
            $label = ('{0:000}' -f $shots[$nextShot])
            $png = Join-Path $caseDir "t$label.png"
            $ok = Save-Screenshot -Path $png
            try { $windowTitle = $process.MainWindowTitle } catch {}
            $cpu = ''
            $ws = ''
            $responding = ''
            try { $cpu = [math]::Round($process.TotalProcessorTime.TotalSeconds, 2); $ws = [math]::Round($process.WorkingSet64 / 1MB, 1); $responding = $process.Responding } catch {}
            $line = "t=$([math]::Round($elapsed,1))s window=True title='$windowTitle' responding=$responding cpu_s=$cpu mem_mb=$ws screenshot=$ok"
            if (-not $windowSeen) { $line = "t=$([math]::Round($elapsed,1))s window=False title='' responding=$responding cpu_s=$cpu mem_mb=$ws screenshot=$ok" }
            $line | Tee-Object -FilePath $timelinePath -Append | Out-Host
            try {
                $conns = @(Get-NetTCPConnection -OwningProcess $process.Id -ErrorAction Stop | Sort-Object RemoteAddress, RemotePort, State -Unique | ForEach-Object { "t=$label $($_.State) $($_.RemoteAddress):$($_.RemotePort) local=$($_.LocalPort)" })
                if ($conns.Count -gt 0) { $conns | Tee-Object -FilePath $networkPath -Append | Out-Host }
            } catch {}
            $nextShot++
        }
        if ($elapsed -ge $RunSeconds) { break }
    }

    $exitCode = $null
    try { if ($process.HasExited) { $exitCode = $process.ExitCode } } catch {}
    if (-not $exitedOnItsOwn) {
        try { Stop-Process -Id $process.Id -Force -ErrorAction Stop } catch {}
        try { $process.WaitForExit(5000) | Out-Null } catch {}
    }
    Stop-AllVortex

    $after = Get-LogSnapshot
    $delta = Get-LogDelta -Before $before -After $after
    $delta | Set-Content -Path (Join-Path $caseDir 'log-new.txt') -Encoding utf8
    $stderrText = if (Test-Path -LiteralPath $stderr) { (Get-Content -LiteralPath $stderr -Raw -ErrorAction SilentlyContinue) } else { '' }
    if ([string]::IsNullOrWhiteSpace($stderrText)) { Remove-Item -LiteralPath $stderr -Force -ErrorAction SilentlyContinue }

    $record = [ordered]@{
        case           = $Name
        seconds        = $RunSeconds
        exited_on_own  = $exitedOnItsOwn
        exit_code      = $exitCode
        window_seen    = $windowSeen
        window_at_s    = if ($windowAt -ne $null) { [math]::Round($windowAt, 1) } else { $null }
        final_title    = $windowTitle
        args           = ($VortexArgs -join ' ')
        env            = ($EnvVars.Keys | Sort-Object | ForEach-Object { "$_=$($EnvVars[$_])" }) -join ' '
        screenshots    = @($shots | Where-Object { Test-Path -LiteralPath (Join-Path $caseDir ('t' + ('{0:000}' -f $_) + '.png')) })
    }
    ($record | ConvertTo-Json -Compress) | Tee-Object -FilePath (Join-Path $OutDir 'long-cases.txt') -Append | Out-Host
    foreach ($line in @($delta)) { Write-Host "  LOG  $line" }
    return [pscustomobject]$record
}

# ---------------------------------------------------------------------------
# Environment evidence
# ---------------------------------------------------------------------------
$envReport = Join-Path $OutDir 'environment.txt'
Write-Section $envReport 'Runner and session' {
    "time_utc: $((Get-Date).ToUniversalTime().ToString('o'))"
    "computer: $env:COMPUTERNAME  user: $env:USERNAME"
    "interactive: $([Environment]::UserInteractive)  session: $((Get-Process -Id $PID).SessionId)"
    "os: $([Environment]::OSVersion.VersionString)"
    "vortex_exe: $VortexExe"
    "vortex_sha256: $((Get-FileHash -LiteralPath $VortexExe -Algorithm SHA256).Hash.ToLowerInvariant())"
    "vortex_size: $((Get-Item -LiteralPath $VortexExe).Length)"
}
Write-Section $envReport 'Display adapters' {
    Get-CimInstance Win32_VideoController | Select-Object Name, AdapterCompatibility, DriverVersion, VideoProcessor, Status, PNPDeviceID | Format-List
}
Write-Section $envReport 'Screens' {
    Add-Type -AssemblyName System.Windows.Forms
    [System.Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName) primary=$($_.Primary) bounds=$($_.Bounds) working=$($_.WorkingArea)" }
}
Write-Section $envReport 'Relevant environment variables' {
    Get-ChildItem Env: | Where-Object { $_.Name -match '^(WGPU|VORTEX|DISPLAY|SESSION|CI)' } | Sort-Object Name | Format-Table -AutoSize
}
Write-Section $envReport 'CPU and memory' {
    Get-CimInstance Win32_Processor | Select-Object Name, NumberOfCores, NumberOfLogicalProcessors | Format-List
    "memory_gb: $([math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB, 2))"
}
Write-Section $envReport 'Vortex registry keys' {
    foreach ($key in @('HKCU:\Software\Vortex', 'HKCU:\Software\Classes\vortex', 'HKLM:\Software\Vortex')) {
        if (Test-Path $key) { "FOUND $key"; Get-ItemProperty $key | Format-List } else { "missing $key" }
    }
}

if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
Stop-AllVortex

$warpEnv = @{
    WGPU_BACKEND                = 'dx12'
    WGPU_FORCE_FALLBACK_ADAPTER = '1'
    WGPU_POWER_PREF             = 'low'
}
$adapterEnv = @{
    WGPU_BACKEND      = 'dx12'
    WGPU_ADAPTER_NAME = 'Microsoft Basic Render Driver'
    WGPU_POWER_PREF   = 'low'
}

$cases = @(
    @{ Name = '01-no-env';                  Args = @();            Env = @{};                       Timeout = 32 }
    @{ Name = '02-dx12-force-fallback';     Args = @();            Env = $warpEnv;                  Timeout = 32 }
    @{ Name = '03-dx12-adapter-name';       Args = @();            Env = $adapterEnv;               Timeout = 28 }
    @{ Name = '04-arg-game';                Args = @('--game');    Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '05-arg-rejoin';              Args = @('--rejoin');  Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '06-arg-help';                Args = @('--help');    Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '07-arg-version';             Args = @('--version'); Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '08-arg-headless';            Args = @('--headless'); Env = $warpEnv;                 Timeout = 22 }
    @{ Name = '09-arg-no-gpu';              Args = @('--no-gpu');  Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '10-arg-warp';                Args = @('--warp');    Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '11-arg-offline';             Args = @('--offline'); Env = $warpEnv;                  Timeout = 22 }
    @{ Name = '12-arg-local';               Args = @('--local');   Env = $warpEnv;                  Timeout = 22 }
)

$results = New-Object System.Collections.Generic.List[object]
foreach ($case in $cases) {
    $record = Invoke-VortexCase -Name $case.Name -VortexArgs $case.Args -EnvVars $case.Env -NoWindowSeconds $case.Timeout
    $results.Add($record)
}
$results | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $OutDir 'summary.json') -Encoding utf8

# Long sessions: watch whether "Loading games..." advances to a menu, sign-in,
# or a game world. Start from a clean Vortex profile for the first one.
if (Test-Path -LiteralPath $appData) { Remove-Item -LiteralPath $appData -Recurse -Force -ErrorAction SilentlyContinue }
Stop-AllVortex
$longResults = New-Object System.Collections.Generic.List[object]
$longResults.Add((Invoke-LongVortexCase -Name '20-long-baseline' -EnvVars $warpEnv -RunSeconds 130 -ShotSeconds @(3, 8, 15, 25, 40, 60, 80, 100, 125)))
$longResults.Add((Invoke-LongVortexCase -Name '21-long-game' -VortexArgs @('--game') -EnvVars $warpEnv -RunSeconds 45 -ShotSeconds @(3, 10, 20, 35)))
$longResults.Add((Invoke-LongVortexCase -Name '22-long-rejoin' -VortexArgs @('--rejoin') -EnvVars $warpEnv -RunSeconds 45 -ShotSeconds @(3, 10, 20, 35)))
$longResults | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $OutDir 'long-summary.json') -Encoding utf8
Copy-VortexEvidence

Write-Host ''
Write-Host '===== SUMMARY ====='
$results | Select-Object case, result, window_after_s, window_title, new_log_lines, stderr_bytes | Format-Table -AutoSize
Write-Host '===== LONG SUMMARY ====='
$longResults | Select-Object case, seconds, window_seen, window_at_s, final_title, exited_on_own, exit_code | Format-Table -AutoSize
