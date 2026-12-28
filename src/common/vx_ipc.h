#pragma once

// File IPC shared by VxDll.dll, VxGui.exe and VxRun.exe.
//
// Layout: %TEMP%\vortex_exec\<pid>\
//   req.txt      script source (UTF-8)
//   req.seq      request number, written last
//   out.txt      seq=NNN / status=OK|ERR / --- / captured stdout, stderr, errors
//   status.txt   heartbeat written by the DLL worker every ~400 ms
//
// Every file is written to a temporary name and then moved into place, so a
// reader never sees a half-written file.

#include <windows.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace vxipc {

inline std::wstring temp_root() {
    wchar_t buf[MAX_PATH + 2] = {};
    DWORD n = GetTempPathW(MAX_PATH, buf);
    std::wstring root(buf, n);
    if (!root.empty() && root.back() != L'\\' && root.back() != L'/') root.push_back(L'\\');
    root += L"vortex_exec";
    return root;
}

inline std::wstring dir_for_pid(DWORD pid) {
    return temp_root() + L"\\" + std::to_wstring(pid);
}

inline std::wstring path_in_dir(const std::wstring& dir, const wchar_t* name) {
    return dir + L"\\" + name;
}

inline bool ensure_dir(const std::wstring& dir) {
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS;
}

inline bool file_exists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline void delete_file(const std::wstring& path) {
    DeleteFileW(path.c_str());
}

inline bool read_file(const std::wstring& path, std::string* out, size_t max_bytes = 4 * 1024 * 1024) {
    if (!out) return false;
    out->clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    char buf[4096];
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof(buf), &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        if (out->size() + got > max_bytes) {
            ok = false;
            break;
        }
        out->append(buf, got);
    }
    CloseHandle(h);
    return ok;
}

inline bool write_file_atomic(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path;
    tmp += L".";
    tmp += std::to_wstring(GetCurrentProcessId());
    tmp += L".";
    tmp += std::to_wstring(GetCurrentThreadId());
    tmp += L".tmp";

    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    const char* p = data.data();
    size_t left = data.size();
    bool ok = true;
    while (left > 0) {
        DWORD chunk = static_cast<DWORD>(left > 0x100000 ? 0x100000 : left);
        DWORD wrote = 0;
        if (!WriteFile(h, p, chunk, &wrote, nullptr) || wrote != chunk) {
            ok = false;
            break;
        }
        p += chunk;
        left -= chunk;
    }
    if (ok) ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

inline unsigned long long parse_u64(const std::string& text) {
    char* end = nullptr;
    unsigned long long v = std::strtoull(text.c_str(), &end, 10);
    return end == text.c_str() ? 0 : v;
}

struct Status {
    bool present = false;
    std::string executor;
    std::string version;
    std::string target;
    std::string state;
    unsigned long long pid = 0;
    unsigned long long runs = 0;
    unsigned long long heartbeat_ms = 0;
    std::string dll_base;
    std::string last_error;
};

inline Status read_status(DWORD pid) {
    Status s;
    std::string text;
    if (!read_file(path_in_dir(dir_for_pid(pid), L"status.txt"), &text, 64 * 1024)) return s;
    s.present = true;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq != std::string::npos) {
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            if (k == "executor") s.executor = v;
            else if (k == "version") s.version = v;
            else if (k == "target") s.target = v;
            else if (k == "state") s.state = v;
            else if (k == "pid") s.pid = parse_u64(v);
            else if (k == "runs") s.runs = parse_u64(v);
            else if (k == "heartbeat_ms") s.heartbeat_ms = parse_u64(v);
            else if (k == "dll_base") s.dll_base = v;
            else if (k == "last_error") s.last_error = v;
        }
        pos = end + 1;
    }
    return s;
}

inline bool status_fresh(const Status& s, DWORD max_age_ms = 5000) {
    if (!s.present || s.heartbeat_ms == 0) return false;
    unsigned long long now = GetTickCount64();
    if (s.heartbeat_ms > now) return true;  // clock oddity; do not reject a live worker
    return now - s.heartbeat_ms <= max_age_ms;
}

struct Output {
    bool present = false;
    unsigned long long seq = 0;
    bool ok = false;
    std::string body;
};

inline Output read_output(DWORD pid) {
    Output o;
    std::string text;
    if (!read_file(path_in_dir(dir_for_pid(pid), L"out.txt"), &text, 2 * 1024 * 1024)) return o;
    size_t pos = 0;
    size_t line1_end = text.find('\n', pos);
    if (line1_end == std::string::npos) return o;
    std::string line1 = text.substr(0, line1_end);
    if (line1.rfind("seq=", 0) != 0) return o;
    o.seq = parse_u64(line1.substr(4));
    pos = line1_end + 1;
    size_t line2_end = text.find('\n', pos);
    if (line2_end == std::string::npos) return o;
    std::string line2 = text.substr(pos, line2_end - pos);
    if (!line2.empty() && line2.back() == '\r') line2.pop_back();
    o.ok = line2 == "status=OK";
    pos = line2_end + 1;
    if (text.compare(pos, 4, "---\n") == 0) pos += 4;
    else if (text.compare(pos, 5, "---\r\n") == 0) pos += 5;
    o.body = text.substr(pos);
    o.present = true;
    return o;
}

inline std::string make_output(unsigned long long seq, bool ok, const std::string& body) {
    std::string out = "seq=" + std::to_string(seq) + "\n";
    out += ok ? "status=OK\n" : "status=ERR\n";
    out += "---\n";
    out += body;
    return out;
}

}  // namespace vxipc
