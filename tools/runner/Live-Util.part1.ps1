$script:clickN = 0
function Log {
param([string]$Text)
$Text | Tee-Object -FilePath $script:report -Append | Out-Host
}
function Stop-Vortex {
Get-Process -Name 'Vortex' -ErrorAction SilentlyContinue | ForEach-Object {
try { Stop-Process -Id $_.Id -Force -ErrorAction Stop } catch {}
}
Start-Sleep -Milliseconds 1000
}
function Save-Text {
param([string]$Name,[string]$Text)
$Text | Set-Content -Path (Join-Path $script:resultDir $Name) -Encoding utf8
}
function Invoke-Tool {
param([string]$Label,[string]$Exe,[string[]]$ToolArgs,[string]$SaveName)
Log "`n$ $Exe $($ToolArgs -join ' ')"
$o=@(& $Exe @ToolArgs 2>&1 | ForEach-Object { "$_" })
$c=$LASTEXITCODE
foreach($l in $o){ if($l -ne ''){ Log $l } }
Log "[$Label exit=$c]"
$t=($o -join "`n")
if ($SaveName) { Save-Text $SaveName $t }
return [pscustomobject]@{Lines=$o;Text=$t;ExitCode=$c}
}
function Paste-Text {
param([string]$Text)
Set-Clipboard -Value $Text
Start-Sleep -Milliseconds 350
if ((Get-Clipboard -Raw) -ne $Text) { Log 'WARN clipboard readback mismatch' }
$h = Get-VortexWin
[RunnerInput]::SetForegroundWindow($h) | Out-Null
Start-Sleep -Milliseconds 200
Log "Paste-Text foreground=$([RunnerInput]::SetForegroundWindow($h)) len=$($Text.Length)"
[System.Windows.Forms.SendKeys]::SendWait("^v")
Start-Sleep -Milliseconds 500
}
function Save-Shot {
param([string]$Name)
try {
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
$g = [System.Drawing.Graphics]::FromImage($bmp)
try { $g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size); $bmp.Save((Join-Path $script:resultDir $Name), [System.Drawing.Imaging.ImageFormat]::Png) }
finally { $g.Dispose(); $bmp.Dispose() }
Log "screenshot saved: $Name"
} catch { Log "screenshot $Name failed: $($_.Exception.Message)" }
}
function Get-VortexWin {
$h = [WinFind]::Find($script:proc.Id)
if ($h -eq [IntPtr]::Zero) { throw "no visible top-level Vortex window for pid $($script:proc.Id)" }
return $h
}
function Get-ClientInfo {
$h = Get-VortexWin
$c = [WinFind]::ClientRect($h)
if (-not $c) { throw 'GetClientRect/ClientToScreen failed' }
return @{ Hwnd=$h; Left=$c[0]; Top=$c[1]; Right=$c[2]; Bottom=$c[3]; Width=$c[4]; Height=$c[5] }
}
function Describe-Window {
$h = Get-VortexWin
$w = [WinFind]::WndRect($h)
$c = [WinFind]::ClientRect($h)
return "title='$([WinFind]::Title($h))' class='$([WinFind]::Class($h))' window_screen=($($w[0]),$($w[1]))-($($w[2]),$($w[3])) window_size=$($w[4])x$($w[5]) client_screen=($($c[0]),$($c[1]))-($($c[2]),$($c[3])) client_size=$($c[4])x$($c[5])"
}
function Click-Screen {
param([int]$X,[int]$Y,[string]$Tag)
$script:clickN++
$n = $script:clickN
Save-Shot "click-$n-before.png"
[RunnerInput]::Click($X,$Y)
Start-Sleep -Milliseconds 500
Save-Shot "click-$n-after.png"
Log "click #$n $Tag screen=($X,$Y)"
}
function Click-Rel {
param([double]$X,[double]$Y,[string]$Tag)
$ci = Get-ClientInfo
Log "rect before click: client_screen=($($ci.Left),$($ci.Top))-($($ci.Right),$($ci.Bottom)) client_size=$($ci.Width)x$($ci.Height)"
if ($ci.Width -lt 400 -or $ci.Height -lt 300) { throw "client rect too small: $($ci.Width)x$($ci.Height)" }
$px = [int]($ci.Left + $X)
$py = [int]($ci.Top + $Y)
Click-Screen $px $py $Tag
}
function Read-Hex {
param([int]$ProcId,[long]$Addr,[int]$Len)
$h = [MemRead]::OpenProcess(0x0410, $false, $ProcId)
if ($h -eq [IntPtr]::Zero) { return 'open_failed' }
$buf = New-Object byte[] $Len
$read = [IntPtr]::Zero
try {
$ok = [MemRead]::ReadProcessMemory($h, [IntPtr]$Addr, $buf, $Len, [ref]$read)
if (-not $ok) { return 'read_failed' }
return (($buf | ForEach-Object { $_.ToString('x2') }) -join ' ')
} finally { [MemRead]::CloseHandle($h) | Out-Null }
}
function Get-Pixel {
param([int]$X,[int]$Y)
Add-Type -AssemblyName System.Drawing
$bmp = New-Object System.Drawing.Bitmap 1,1
$g = [System.Drawing.Graphics]::FromImage($bmp)
try { $g.CopyFromScreen($X,$Y,0,0,(New-Object System.Drawing.Size 1,1)) } finally { $g.Dispose() }
$c = $bmp.GetPixel(0,0)
$bmp.Dispose()
return @{ R=$c.R; G=$c.G; B=$c.B }
}
function Is-Purple {
param([int]$X,[int]$Y)
$c = Get-Pixel $X $Y
return ($c.B -gt 180 -and $c.R -gt 80 -and $c.R -lt 200 -and $c.G -gt 30 -and $c.G -lt 170 -and $c.B -gt $c.R -and $c.B -gt $c.G)
}
function Menu-State {
$sign = Is-Purple 990 80
$play = Is-Purple 902 619
$c1 = Get-Pixel 990 80
$c2 = Get-Pixel 902 619
Log "pixel sign_in(990,80)=$($c1.R),$($c1.G),$($c1.B) play(902,619)=$($c2.R),$($c2.G),$($c2.B)"
