// VxGui.exe - simple Win32 front end for the Vortex executor.
//
// Controls: Attach, Status, Luau script box, Execute, Console box.
// The GUI manual maps VxDll.dll into Vortex.exe, then talks to the DLL worker
// through the per-process IPC folder (see src/common/vx_ipc.h).

#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

#include "injector_core.h"
#include "../common/vx_ipc.h"

#ifndef VX_VERSION_STRING
#define VX_VERSION_STRING "0.1.0"
#endif

namespace {

constexpr int ID_ATTACH = 101;
constexpr int ID_STATUS = 102;
constexpr int ID_EXECUTE = 103;
constexpr int ID_CLEAR = 104;
constexpr int TIMER_POLL = 1;
constexpr UINT_PTR kPollIntervalMs = 100;
constexpr ULONGLONG kExecuteTimeoutMs = 25000;

HWND g_window = nullptr;
HWND g_btn_attach = nullptr;
HWND g_btn_status = nullptr;
HWND g_btn_execute = nullptr;
HWND g_btn_clear = nullptr;
HWND g_lbl_status = nullptr;
HWND g_lbl_script = nullptr;
HWND g_edit_script = nullptr;
HWND g_lbl_console = nullptr;
HWND g_edit_console = nullptr;
HFONT g_font_ui = nullptr;
HFONT g_font_mono = nullptr;

DWORD g_pid = 0;
unsigned long long g_seq = 0;
bool g_pending = false;
unsigned long long g_pending_seq = 0;
DWORD g_pending_pid = 0;
ULONGLONG g_pending_start = 0;
int g_dpi = 96;
std::wstring g_last_status_text;

int S(int v) {
    return MulDiv(v, g_dpi, 96);
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring normalize_newlines(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\r') {
            if (i + 1 < text.size() && text[i + 1] == L'\n') continue;
            out += L"\r\n";
        } else if (c == L'\n') {
            out += L"\r\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::wstring get_window_text(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return std::wstring();
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(hwnd, text.data(), len + 1);
    if (got < 0) got = 0;
    text.resize(static_cast<size_t>(got));
    return text;
}

void set_status_text(const std::wstring& text) {
    if (text == g_last_status_text) return;
    g_last_status_text = text;
    SetWindowTextW(g_lbl_status, text.c_str());
}

void append_console(const std::wstring& text) {
    if (!g_edit_console || text.empty()) return;
    std::wstring normalized = normalize_newlines(text);
    int len = GetWindowTextLengthW(g_edit_console);
    SendMessageW(g_edit_console, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    SendMessageW(g_edit_console, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(normalized.c_str()));
    SendMessageW(g_edit_console, EM_SCROLLCARET, 0, 0);
}

std::wstring find_dll_path() {
    const wchar_t* candidates[] = {L"VxDll.dll"};
    std::wstring dir = vxinject::executable_directory();
    for (const wchar_t* name : candidates) {
        std::wstring path = dir + L"\\" + name;
        if (vxipc::file_exists(path)) return path;
    }
    std::wstring cwd = dir + L"\\VxDll.dll";
    if (vxipc::file_exists(cwd)) return cwd;
    if (vxipc::file_exists(L"VxDll.dll")) return L"VxDll.dll";
    return std::wstring();
}

DWORD find_attached_pid() {
    std::vector<DWORD> pids = vxinject::find_processes(L"Vortex.exe");
    for (DWORD pid : pids) {
        vxipc::Status st = vxipc::read_status(pid);
        if (vxipc::status_fresh(st)) return pid;
    }
    return 0;
}

void update_status_from_worker(DWORD pid, bool append_line) {
    if (pid == 0) {
        set_status_text(L"Not attached");
        return;
    }
    vxipc::Status st = vxipc::read_status(pid);
    if (!vxipc::status_fresh(st)) {
        std::wstring text = L"No heartbeat from PID " + std::to_wstring(pid);
        set_status_text(text);
        if (append_line) append_console(L"[status] " + text + L"\r\n");
        return;
    }
    std::wstring text = L"Attached: Vortex.exe (PID " + std::to_wstring(pid) + L") | VxDll " +
                        utf8_to_wide(st.version) + L" | target " + utf8_to_wide(st.target) +
                        L" | runs " + std::to_wstring(st.runs);
    set_status_text(text);
    if (append_line) append_console(L"[status] " + text + L"\r\n");
}

void prepare_ipc_dir(DWORD pid) {
    const std::wstring dir = vxipc::dir_for_pid(pid);
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);
    vxipc::delete_file(vxipc::path_in_dir(dir, L"status.txt"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"out.txt"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"req.seq"));
    vxipc::delete_file(vxipc::path_in_dir(dir, L"req.txt"));
}

void do_attach() {
    EnableWindow(g_btn_execute, FALSE);
    SetWindowTextW(g_btn_attach, L"Attaching...");
    UpdateWindow(g_btn_attach);

    DWORD attached = find_attached_pid();
    if (attached != 0) {
        g_pid = attached;
        update_status_from_worker(g_pid, false);
        append_console(L"[attach] Already attached to Vortex.exe (PID " + std::to_wstring(g_pid) + L").\r\n");
        EnableWindow(g_btn_execute, TRUE);
        SetWindowTextW(g_btn_attach, L"Attach");
        return;
    }

    DWORD pid = vxinject::find_process(L"Vortex.exe");
    if (pid == 0) {
        set_status_text(L"Vortex.exe is not running");
        append_console(L"[attach] Vortex.exe was not found. Start Vortex and wait for the main menu, then click Attach.\r\n");
        EnableWindow(g_btn_execute, TRUE);
        SetWindowTextW(g_btn_attach, L"Attach");
        return;
    }

    std::wstring dll_path = find_dll_path();
    if (dll_path.empty()) {
        set_status_text(L"VxDll.dll not found");
        append_console(L"[attach] VxDll.dll was not found next to VxGui.exe. Keep both files in the same folder.\r\n");
        EnableWindow(g_btn_execute, TRUE);
        SetWindowTextW(g_btn_attach, L"Attach");
        return;
    }

    std::vector<unsigned char> dll;
    std::string error;
    if (!vxinject::read_file_bytes(dll_path, &dll, &error)) {
        set_status_text(L"Cannot read VxDll.dll");
        append_console(L"[attach] " + utf8_to_wide(error) + L"\r\n");
        EnableWindow(g_btn_execute, TRUE);
        SetWindowTextW(g_btn_attach, L"Attach");
        return;
    }

    std::string warning;
    if (!vxinject::enable_debug_privilege(&warning) && !warning.empty()) {
        append_console(L"[attach] note: " + utf8_to_wide(warning) + L"\r\n");
    }

    prepare_ipc_dir(pid);
    set_status_text(L"Injecting into Vortex.exe (PID " + std::to_wstring(pid) + L")...");
    append_console(L"[attach] Mapping VxDll.dll into Vortex.exe (PID " + std::to_wstring(pid) + L")...\r\n");

    if (!vxinject::manual_map(pid, dll, &error)) {
        set_status_text(L"Injection failed");
        append_console(L"[attach] Injection failed: " + utf8_to_wide(error) + L"\r\n");
        EnableWindow(g_btn_execute, TRUE);
        SetWindowTextW(g_btn_attach, L"Attach");
        return;
    }

    // Wait briefly for the DLL worker to publish its first heartbeat.
    bool live = false;
    ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < 5000) {
        if (vxipc::status_fresh(vxipc::read_status(pid))) {
            live = true;
            break;
        }
        Sleep(50);
    }

    g_pid = pid;
    if (live) {
        g_seq = (GetTickCount64() & 0x7FFFFFFFull) + 1;
        append_console(L"[attach] Attached. The executor is ready.\r\n");
        update_status_from_worker(g_pid, false);
    } else {
        set_status_text(L"Injected, but the worker did not start");
        append_console(L"[attach] The DLL mapped into Vortex.exe, but no worker heartbeat arrived. Check that the build matches (64-bit) and try again.\r\n");
    }
    EnableWindow(g_btn_execute, TRUE);
    SetWindowTextW(g_btn_attach, L"Attach");
}

void do_status() {
    DWORD attached = find_attached_pid();
    if (attached != 0) {
        g_pid = attached;
        update_status_from_worker(g_pid, true);
        return;
    }
    if (g_pid != 0) {
        update_status_from_worker(g_pid, true);
    } else if (vxinject::find_process(L"Vortex.exe") != 0) {
        set_status_text(L"Vortex.exe is running but not attached");
        append_console(L"[status] Vortex.exe is running, but VxDll is not attached. Click Attach.\r\n");
    } else {
        set_status_text(L"Vortex.exe is not running");
        append_console(L"[status] Vortex.exe is not running and VxDll is not attached.\r\n");
    }
}

void do_execute() {
    if (g_pending) return;

    if (g_pid == 0 || !vxipc::status_fresh(vxipc::read_status(g_pid))) {
        DWORD attached = find_attached_pid();
        if (attached != 0) g_pid = attached;
    }
    if (g_pid == 0 || !vxipc::status_fresh(vxipc::read_status(g_pid))) {
        set_status_text(L"Not attached - click Attach first");
        append_console(L"[execute] Not attached. Start Vortex, wait for the main menu, click Attach, then Execute.\r\n");
        return;
    }

    std::wstring script_w = get_window_text(g_edit_script);
    if (script_w.empty()) {
        append_console(L"[execute] The script box is empty.\r\n");
        return;
    }
    std::string script = wide_to_utf8(script_w);

    const std::wstring dir = vxipc::dir_for_pid(g_pid);
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);

    unsigned long long seq = (GetTickCount64() & 0x7FFFFFFFull) + 1;
    if (seq <= g_seq) seq = g_seq + 1;
    g_seq = seq;

    if (!vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"req.txt"), script) ||
        !vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"req.seq"), std::to_string(seq))) {
        set_status_text(L"Cannot write the request folder");
        append_console(L"[execute] Could not write the request files in %TEMP%\\vortex_exec. Check folder permissions.\r\n");
        return;
    }

    g_pending = true;
    g_pending_seq = seq;
    g_pending_pid = g_pid;
    g_pending_start = GetTickCount64();
    EnableWindow(g_btn_execute, FALSE);
    set_status_text(L"Running script...");
}

void poll_worker() {
    if (g_pid != 0) {
        static ULONGLONG last_label = 0;
        ULONGLONG now = GetTickCount64();
        if (now - last_label >= 400) {
            update_status_from_worker(g_pid, false);
            last_label = now;
        }
    }

    if (!g_pending) return;

    vxipc::Output out = vxipc::read_output(g_pending_pid);
    if (out.present && out.seq == g_pending_seq) {
        std::wstring header = L"\r\n> run #" + std::to_wstring(g_pending_seq) +
                              (out.ok ? L" - OK" : L" - ERROR") + L"\r\n";
        append_console(header);
        if (out.body.empty()) {
            append_console(out.ok ? L"(no output)\r\n" : L"[error] (no error text)\r\n");
        } else {
            append_console(utf8_to_wide(out.body));
            if (out.body.back() != '\n') append_console(L"\r\n");
        }
        g_pending = false;
        EnableWindow(g_btn_execute, TRUE);
        update_status_from_worker(g_pid, false);
        SetFocus(g_edit_script);
        return;
    }

    if (GetTickCount64() - g_pending_start > kExecuteTimeoutMs) {
        append_console(L"\r\n> run #" + std::to_wstring(g_pending_seq) +
                       L"\r\n[execute] No result from the worker within 25 seconds. Vortex may be busy or frozen.\r\n");
        g_pending = false;
        EnableWindow(g_btn_execute, TRUE);
        update_status_from_worker(g_pid, false);
    }
}

void layout_controls(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int W = rc.right - rc.left;
    const int H = rc.bottom - rc.top;
    const int m = S(10);
    const int gap = S(8);
    const int btn_h = S(28);
    const int btn_y = m;
    int x = m;
    MoveWindow(g_btn_attach, x, btn_y, S(84), btn_h, TRUE);
    x += S(84) + gap;
    MoveWindow(g_btn_status, x, btn_y, S(84), btn_h, TRUE);
    x += S(84) + gap;
    MoveWindow(g_btn_execute, x, btn_y, S(96), btn_h, TRUE);
    x += S(96) + gap;
    MoveWindow(g_btn_clear, x, btn_y, S(76), btn_h, TRUE);
    x += S(76) + S(12);
    MoveWindow(g_lbl_status, x, btn_y + S(6), std::max(S(100), W - x - m), S(20), TRUE);

    const int label_h = S(20);
    int y = m + btn_h + gap;
    MoveWindow(g_lbl_script, m, y, W - 2 * m, label_h, TRUE);
    y += label_h;
    int avail = H - y - m - label_h - gap;
    if (avail < S(160)) avail = S(160);
    int script_h = std::max(S(120), avail * 45 / 100);
    MoveWindow(g_edit_script, m, y, W - 2 * m, script_h, TRUE);
    y += script_h + gap;
    MoveWindow(g_lbl_console, m, y, W - 2 * m, label_h, TRUE);
    y += label_h;
    int console_h = std::max(S(100), H - y - m);
    MoveWindow(g_edit_console, m, y, W - 2 * m, console_h, TRUE);
}

HWND make_control(const wchar_t* cls, const wchar_t* text, DWORD style, DWORD ex_style,
                  int id, HWND parent) {
    return CreateWindowExW(ex_style, cls, text, style | WS_CHILD | WS_VISIBLE,
                           0, 0, 10, 10, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                           GetModuleHandleW(nullptr), nullptr);
}

void create_controls(HWND hwnd) {
    g_btn_attach = make_control(L"BUTTON", L"Attach", WS_TABSTOP | BS_PUSHBUTTON, 0, ID_ATTACH, hwnd);
    g_btn_status = make_control(L"BUTTON", L"Status", WS_TABSTOP | BS_PUSHBUTTON, 0, ID_STATUS, hwnd);
    g_btn_execute = make_control(L"BUTTON", L"Execute", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, ID_EXECUTE, hwnd);
    g_btn_clear = make_control(L"BUTTON", L"Clear log", WS_TABSTOP | BS_PUSHBUTTON, 0, ID_CLEAR, hwnd);
    g_lbl_status = make_control(L"STATIC", L"Not attached", SS_LEFT | SS_ENDELLIPSIS, 0, 0, hwnd);
    g_lbl_script = make_control(L"STATIC", L"Luau script", SS_LEFT, 0, 0, hwnd);
    g_edit_script = make_control(L"EDIT", L"",
                                 WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
                                     ES_WANTRETURN | ES_NOHIDESEL,
                                 WS_EX_CLIENTEDGE, 0, hwnd);
    g_lbl_console = make_control(L"STATIC", L"Console (print, warn, errors)", SS_LEFT, 0, 0, hwnd);
    g_edit_console = make_control(L"EDIT", L"",
                                  WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_NOHIDESEL,
                                  WS_EX_CLIENTEDGE, 0, hwnd);

    SendMessageW(g_btn_attach, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_btn_status, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_btn_execute, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_btn_clear, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_lbl_status, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_lbl_script, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_lbl_console, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_ui), TRUE);
    SendMessageW(g_edit_script, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_mono), TRUE);
    SendMessageW(g_edit_console, WM_SETFONT, reinterpret_cast<WPARAM>(g_font_mono), TRUE);

    // Nice tab order: script box first on open, buttons reachable with Tab.
    SetWindowTextW(g_edit_script,
                   L"print(\"hello from Vortex\", identifyexecutor())\r\n"
                   L"warn(\"this is a warning\")\r\n"
                   L"local Players = game:GetService(\"Players\")\r\n"
                   L"print(\"Players:\", Players.Name, \"players:\", #Players:GetPlayers())\r\n"
                   L"local part = Instance.new(\"Part\")\r\n"
                   L"part.Name = \"VortexPart\"\r\n"
                   L"part.Parent = game.Workspace\r\n"
                   L"print(\"Created:\", part:GetFullName())\r\n");
    std::wstring welcome = L"Vortex Executor " + utf8_to_wide(VX_VERSION_STRING) + L" for Vortex 0.12.0\r\n";
    welcome += L"1. Start Vortex.exe and wait for the main menu.\r\n";
    welcome += L"2. Click Attach.\r\n";
    welcome += L"3. Edit the Luau script and click Execute.\r\n\r\n";
    SetWindowTextW(g_edit_console, welcome.c_str());
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_CREATE:
        g_window = hwnd;
        g_dpi = 96;
        {
            HDC dc = GetDC(hwnd);
            if (dc) {
                int dpi = GetDeviceCaps(dc, LOGPIXELSY);
                if (dpi >= 96 && dpi <= 480) g_dpi = dpi;
                ReleaseDC(hwnd, dc);
            }
        }
        g_font_ui = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_font_mono = CreateFontW(-MulDiv(10, g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        create_controls(hwnd);
        layout_controls(hwnd);
        SetTimer(hwnd, TIMER_POLL, kPollIntervalMs, nullptr);
        SetFocus(g_edit_script);
        return 0;

    case WM_SIZE:
        if (g_edit_script) layout_controls(hwnd);
        return 0;

    case WM_TIMER:
        if (wparam == TIMER_POLL) poll_worker();
        return 0;

    case WM_COMMAND: {
        int id = LOWORD(wparam);
        if (id == ID_ATTACH && HIWORD(wparam) == BN_CLICKED) do_attach();
        else if (id == ID_STATUS && HIWORD(wparam) == BN_CLICKED) do_status();
        else if (id == ID_EXECUTE && HIWORD(wparam) == BN_CLICKED) do_execute();
        else if (id == ID_CLEAR && HIWORD(wparam) == BN_CLICKED) SetWindowTextW(g_edit_console, L"");
        return 0;
    }

    case WM_CLOSE:
        KillTimer(hwnd, TIMER_POLL);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_font_ui) DeleteObject(g_font_ui);
        if (g_font_mono) DeleteObject(g_font_mono);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_cmd) {
    SetProcessDPIAware();

    HDC screen = GetDC(nullptr);
    if (screen) {
        int dpi = GetDeviceCaps(screen, LOGPIXELSY);
        if (dpi >= 96 && dpi <= 480) g_dpi = dpi;
        ReleaseDC(nullptr, screen);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"VortexExecutorGuiWindow";
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Vortex Executor - VxGui",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                S(960), S(740), nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, show_cmd);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}
