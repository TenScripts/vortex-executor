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
if ($sign) { return 'menu' }
if ($play) { return 'detail' }
return 'other'
}
Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
using System.Threading;
public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
public struct POINT { public int X; public int Y; }
public static class WinFind {
delegate bool EnumProc(IntPtr h, IntPtr l);
[DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
[DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
[DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
[DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
[DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
[DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
[DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
[DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h, ref POINT p);
public static IntPtr Find(int pid) {
IntPtr best=IntPtr.Zero; int bestScore=-1;
EnumWindows((h,l)=>{
uint p; GetWindowThreadProcessId(h,out p); if(p!=(uint)pid) return true;
if(!IsWindowVisible(h)) return true;
RECT r; if(!GetWindowRect(h,out r)) return true;
int w=r.Right-r.Left, ht=r.Bottom-r.Top; if(w<200||ht<150) return true;
var sb=new StringBuilder(512); GetWindowText(h,sb,512); string t=sb.ToString();
int score=w*ht + (t.IndexOf("Vortex",StringComparison.OrdinalIgnoreCase)>=0?100000000:0);
if(score>bestScore){bestScore=score; best=h;}
return true;
}, IntPtr.Zero);
return best;
}
public static string Title(IntPtr h){var sb=new StringBuilder(512);GetWindowText(h,sb,512);return sb.ToString();}
public static string Class(IntPtr h){var sb=new StringBuilder(256);GetClassName(h,sb,256);return sb.ToString();}
public static int[] WndRect(IntPtr h){RECT r;if(!GetWindowRect(h,out r))return null;return new int[]{r.Left,r.Top,r.Right,r.Bottom,r.Right-r.Left,r.Bottom-r.Top};}
public static int[] ClientRect(IntPtr h){
RECT r; if(!GetClientRect(h,out r)) return null;
POINT tl=new POINT(); tl.X=r.Left; tl.Y=r.Top; POINT br=new POINT(); br.X=r.Right; br.Y=r.Bottom;
if(!ClientToScreen(h,ref tl)||!ClientToScreen(h,ref br)) return null;
return new int[]{tl.X,tl.Y,br.X,br.Y,br.X-tl.X,br.Y-tl.Y};
}
}
public static class RunnerInput {
[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
[DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int cmd);
public static void Activate(IntPtr h) { ShowWindow(h, 3); keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero); SetForegroundWindow(h); }
public static void Click(int x, int y) {
SetCursorPos(x, y); Thread.Sleep(200);
mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero); Thread.Sleep(100);
mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
}
public static void Wheel(int delta, int count) {
for (int i = 0; i < count; i++) { mouse_event(0x0800, 0, 0, unchecked((uint)delta), UIntPtr.Zero); Thread.Sleep(150); }
}
public static void Key(byte vk) { keybd_event(vk, 0, 0, UIntPtr.Zero); Thread.Sleep(100); keybd_event(vk, 0, 2, UIntPtr.Zero); }
public static void Paste() {
keybd_event(0x11, 0, 0, UIntPtr.Zero); Thread.Sleep(100);
keybd_event(0x56, 0, 0, UIntPtr.Zero); Thread.Sleep(100);
keybd_event(0x56, 0, 2, UIntPtr.Zero); Thread.Sleep(100);
keybd_event(0x11, 0, 2, UIntPtr.Zero);
}
public static void KeyDown(byte vk) { keybd_event(vk, 0, 0, UIntPtr.Zero); }
public static void KeyUp(byte vk) { keybd_event(vk, 0, 2, UIntPtr.Zero); }
}
public static class MemRead {
[DllImport("kernel32.dll", SetLastError=true)] public static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool ReadProcessMemory(IntPtr h, IntPtr addr, byte[] buf, int size, out IntPtr read);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
}
'@