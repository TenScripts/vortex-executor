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
