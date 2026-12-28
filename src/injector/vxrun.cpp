// VxRun.exe - send one script to an attached Vortex (or test target) process.
//
// Usage:
//   VxRun.exe --pid N --script "print('hello')"
//   VxRun.exe --pid N --file script.luau [--timeout seconds]
//
// Exit codes: 0 script OK, 2 script error, 3 timeout/no result, 4 not attached,
//             5 bad arguments or file read error.

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "../common/vx_ipc.h"
#include "../dll/vx_offsets.h"

namespace {

std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

void usage() {
    std::cout << "Usage: VxRun.exe --pid N (--script \"luau source\" | --file path) [--timeout seconds]\n";
    std::cout << "       VxRun.exe --pid N --diag\n";
    std::cout << "       VxRun.exe --pid N --dump-lua\n";
    std::cout << "       VxRun.exe --pid N --enable-hook\n";
    std::cout << "       VxRun.exe --pid N --disable-hook\n";
    std::cout << "       VxRun.exe --pid N --dump-hook\n";
    std::cout << "       VxRun.exe --apply-diag path\n";
}

bool parse_ull(const std::wstring& s, unsigned long long* out) {
    wchar_t* end = nullptr;
    unsigned long long v = wcstoull(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != 0) return false;
    *out = v;
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    DWORD pid = 0;
    std::wstring script_w;
    std::wstring file;
    unsigned timeout_seconds = 25;
    bool diag = false;
    bool dump_lua = false;
    bool enable_hook = false;
    bool disable_hook = false;
    bool dump_hook = false;
    std::wstring apply_diag;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        auto next = [&](std::wstring* out) -> bool {
            if (i + 1 >= argc) return false;
            *out = argv[++i];
            return true;
        };
        if (arg == L"--help" || arg == L"-h") {
            usage();
            return 0;
        } else if (arg == L"--pid") {
            std::wstring v;
            unsigned long long n = 0;
            if (!next(&v) || !parse_ull(v, &n) || n == 0 || n > 0xFFFFFFFFull) {
                std::cerr << "Bad --pid\n";
                return 5;
            }
            pid = static_cast<DWORD>(n);
        } else if (arg == L"--script") {
            if (!next(&script_w)) { usage(); return 5; }
        } else if (arg == L"--file") {
            if (!next(&file)) { usage(); return 5; }
        } else if (arg == L"--diag") {
            diag = true;
        } else if (arg == L"--dump-lua") {
            dump_lua = true;
        } else if (arg == L"--enable-hook") {
            enable_hook = true;
        } else if (arg == L"--disable-hook") {
            disable_hook = true;
        } else if (arg == L"--dump-hook") {
            dump_hook = true;
        } else if (arg == L"--apply-diag") {
            if (!next(&apply_diag)) { usage(); return 5; }
        } else if (arg == L"--timeout") {
            std::wstring v;
            unsigned long long n = 0;
            if (!next(&v) || !parse_ull(v, &n) || n == 0 || n > 120) {
                std::cerr << "Bad --timeout\n";
                return 5;
            }
            timeout_seconds = static_cast<unsigned>(n);
        } else {
            std::cerr << "Unknown argument\n";
            usage();
            return 5;
        }
    }

    if (!apply_diag.empty()) {
        std::string path = wide_to_utf8(apply_diag);
        vxb::OffsetTable t;
        bool ok = vxb::load_diag(path, t);
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            bool known = (k=="module_base"||k=="game_ptr"||k=="players_ptr"||k=="local_player_ptr"||k=="character_ptr"||k=="humanoid_ptr"||k=="walkspeed"||k=="off_name"||k=="off_classname"||k=="off_parent"||k=="off_children"||k=="off_walkspeed"||k=="module_size"||k=="lua_state_candidate"||k=="reason"||k=="evidence");
            bool accepted = false;
            if (known) {
                if (k=="walkspeed") accepted = !v.empty();
                else if (k=="reason"||k=="evidence") accepted = !v.empty();
                else accepted = (v != "0" && v != "0x0" && !v.empty());
            }
            if (accepted) std::cout << "accepted: " << k << "=" << v << "\n";
            else if (known) std::cout << "skipped: " << k << " (zero or empty)\n";
            else std::cout << "skipped: " << k << " (unknown)\n";
        }
        std::cout << (ok ? "apply-diag: OK (real tree enabled)\n" : "apply-diag: NO (game_ptr missing, fake tree stays)\n");
        if (pid == 0) return ok ? 0 : 1;
    }

    if (pid == 0) {
        usage();
        return 5;
    }
    if (!diag && !dump_lua && !enable_hook && !disable_hook && !dump_hook && script_w.empty() && file.empty()) {
        usage();
        return 5;
    }

    std::string script;
    if (!file.empty()) {
        if (!vxipc::read_file(file, &script, 4 * 1024 * 1024)) {
            std::wcerr << L"ERROR: cannot read script file " << file << L"\n";
            return 5;
        }
    } else {
        script = wide_to_utf8(script_w);
    }

    if (diag) {
        // Trigger an on-demand scan in the worker and print its log.
        const std::wstring dir = vxipc::dir_for_pid(pid);
        vxipc::ensure_dir(vxipc::temp_root());
        vxipc::ensure_dir(dir);
        vxipc::delete_file(vxipc::path_in_dir(dir, L"diag.txt"));
        if (!vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.trigger"), std::to_string(GetTickCount64()))) {
            std::cerr << "ERROR: cannot write diag trigger\n";
            return 5;
        }
        // The scan has a 45 s budget, so wait up to 120 s (still under the
        // runner's 180 s step timeout) and print the progress file while it
        // runs.  The old fixed 10 s wait made diag.txt look empty.
        const ULONGLONG start = GetTickCount64();
        std::string last_progress;
        for (;;) {
            std::string prog;
            if (vxipc::read_file(vxipc::path_in_dir(dir, L"diag.progress"), &prog, 4096)) {
                while (!prog.empty() && (prog.back() == '\n' || prog.back() == '\r')) prog.pop_back();
                if (prog != last_progress) {
                    last_progress = prog;
                    std::cout << "[diag " << (GetTickCount64() - start) / 1000 << " s] " << prog << "\n";
                    std::cout.flush();
                }
            }
            if (vxipc::file_exists(vxipc::path_in_dir(dir, L"diag.txt"))) {
                std::string text;
                if (vxipc::read_file(vxipc::path_in_dir(dir, L"diag.txt"), &text, 64 * 1024)) {
                    std::fwrite(text.data(), 1, text.size(), stdout);
                    if (!text.empty() && text.back() != '\n') std::fputc('\n', stdout);
                    std::fflush(stdout);
                }
                return 0;
            }
            if (GetTickCount64() - start > 120000) {
                std::cerr << "ERROR: timed out after 120 s waiting for diag.txt\n";
                return 3;
            }
            Sleep(100);
        }
    }

    if (dump_lua) {
        // Trigger a Lua structure dump in the worker and print its output.
        const std::wstring dir = vxipc::dir_for_pid(pid);
        vxipc::ensure_dir(vxipc::temp_root());
        vxipc::ensure_dir(dir);
        vxipc::delete_file(vxipc::path_in_dir(dir, L"dump_lua.txt"));
        if (!vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"dump_lua.trigger"), std::to_string(GetTickCount64()))) {
            std::cerr << "ERROR: cannot write dump_lua trigger\n";
            return 5;
        }
        const ULONGLONG start = GetTickCount64();
        for (;;) {
            if (vxipc::file_exists(vxipc::path_in_dir(dir, L"dump_lua.txt"))) {
                std::string text;
                if (vxipc::read_file(vxipc::path_in_dir(dir, L"dump_lua.txt"), &text, 64 * 1024)) {
                    std::fwrite(text.data(), 1, text.size(), stdout);
                    if (!text.empty() && text.back() != '\n') std::fputc('\n', stdout);
                    std::fflush(stdout);
                }
                return 0;
            }
            if (GetTickCount64() - start > 120000) {
                std::cerr << "ERROR: timed out after 120 s waiting for dump_lua.txt\n";
                return 3;
            }
            Sleep(100);
        }
    }

    if (enable_hook || disable_hook) {
        const std::wstring dir = vxipc::dir_for_pid(pid);
        vxipc::ensure_dir(vxipc::temp_root());
        vxipc::ensure_dir(dir);
        if (enable_hook) {
            vxipc::delete_file(vxipc::path_in_dir(dir, L"hook.disable"));
            if (!vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook.enable"), std::to_string(GetTickCount64()))) {
                std::cerr << "ERROR: cannot write hook.enable\n"; return 5;
            }
        } else {
            vxipc::delete_file(vxipc::path_in_dir(dir, L"hook.enable"));
            if (!vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook.disable"), std::to_string(GetTickCount64()))) {
                std::cerr << "ERROR: cannot write hook.disable\n"; return 5;
            }
        }
        // Wait briefly for worker to apply.
        Sleep(500);
        vxb::publish_hook_meta(dir); // no-op in separate process; meta written by worker
        std::cout << (enable_hook ? "hook enable requested\n" : "hook disable requested\n");
        return 0;
    }

    if (dump_hook) {
        const std::wstring dir = vxipc::dir_for_pid(pid);
        vxipc::ensure_dir(vxipc::temp_root());
        vxipc::ensure_dir(dir);
        // Read hook_meta.txt published by the worker.
        std::string meta;
        vxipc::read_file(vxipc::path_in_dir(dir, L"hook_meta.txt"), &meta, 4096);
        // Parse buf= addr.
        unsigned long long buf_addr = 0, idx_addr = 0, counts_addr = 0;
        size_t cap = 0;
        // simple parse
        auto findv = [&](const char* key) -> std::string {
            size_t pos = meta.find(key);
            if (pos == std::string::npos) return "";
            size_t eq = meta.find('=', pos);
            if (eq == std::string::npos) return "";
            size_t sp = meta.find_first_of(" \n", eq + 1);
            return meta.substr(eq + 1, (sp == std::string::npos ? meta.size() : sp) - (eq + 1));
        };
        std::string b = findv("buf"); if (!b.empty()) sscanf(b.c_str(), "0x%llx", &buf_addr);
        std::string c = findv("cap"); if (!c.empty()) cap = strtoull(c.c_str(), nullptr, 10);
        std::string i = findv("idx_addr"); if (!i.empty()) sscanf(i.c_str(), "0x%llx", &idx_addr);
        std::string cn = findv("counts"); if (!cn.empty()) sscanf(cn.c_str(), "0x%llx", &counts_addr);
        if (!buf_addr || !idx_addr) {
            std::cerr << "ERROR: hook meta missing (enable hook first?)\n" << meta;
            return 5;
        }
        if (cap == 0) cap = 4096;
        // Read index.
        unsigned long long idx = 0;
        {
            SIZE_T got = 0;
            ReadProcessMemory(OpenProcess(PROCESS_VM_READ, FALSE, pid), reinterpret_cast<LPCVOID>(idx_addr), &idx, sizeof(idx), &got);
        }
        // Build a synthetic dump locally.
        std::cout << "hook_meta=" << meta;
        std::cout << "hook_index=" << idx << "\n";
        // Read type counts.
        if (counts_addr) {
            unsigned long long counts[256] = {};
            SIZE_T got = 0;
            ReadProcessMemory(OpenProcess(PROCESS_VM_READ, FALSE, pid), reinterpret_cast<LPCVOID>(counts_addr), counts, sizeof(counts), &got);
            std::cout << "type_counts:\n";
            for (int t = 0; t < 256; ++t) {
                if (counts[t]) std::cout << "  type=" << t << " count=" << counts[t] << "\n";
            }
        }
        // Read latest up to 200 entries.
        unsigned long long start = (idx > 200) ? (idx - 200) : 0;
        std::cout << "entries (latest up to 200):\n";
        // Need struct layout: instance(8) type(4)+pad(4) rdx(8) r8(8) r9(8) caller(8) bytes(16) = 64 bytes per entry? 
        // Our HookEntry is 8+4+4pad? Actually struct: instance8, type_code4, then rdx8... compiler pads type_code to 8? Let's define stride 64.
        const size_t stride = 64;
        HANDLE hProc = OpenProcess(PROCESS_VM_READ, FALSE, pid);
        for (unsigned long long i = start; i < idx; ++i) {
            size_t slot = i % cap;
            unsigned char buf[64] = {};
            SIZE_T got = 0;
            ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(buf_addr + slot * stride), buf, stride, &got);
            uint64_t inst; memcpy(&inst, buf, 8);
            uint32_t tc; memcpy(&tc, buf + 8, 4);
            uint64_t rdxv, r8v, r9v, caller; 
            memcpy(&rdxv, buf + 16, 8); memcpy(&r8v, buf + 24, 8); memcpy(&r9v, buf + 32, 8); memcpy(&caller, buf + 40, 8);
            std::cout << "  idx=" << i << " inst=0x" << std::hex << inst << " type=" << std::dec << tc
                      << " rdx=0x" << std::hex << rdxv << " r8=0x" << r8v << " r9=0x" << r9v
                      << " caller_rva=0x" << caller << std::dec << " bytes=";
            for (int j = 0; j < 16; ++j) printf("%02x", buf[48 + j]);
            std::cout << "\n";
        }
        CloseHandle(hProc);
        // xref scan not available client-side; rely on dump_lua's xref scan.
        return 0;
    }

    vxipc::Status st = vxipc::read_status(pid);
    if (!vxipc::status_fresh(st)) {
        std::cerr << "ERROR: no live VxDll worker for PID " << pid << " (inject first)\n";
        return 4;
    }

    const std::wstring dir = vxipc::dir_for_pid(pid);
    vxipc::ensure_dir(vxipc::temp_root());
    vxipc::ensure_dir(dir);
    const std::wstring req_txt = vxipc::path_in_dir(dir, L"req.txt");
    const std::wstring req_seq = vxipc::path_in_dir(dir, L"req.seq");

    unsigned long long seq = (GetTickCount64() & 0x7FFFFFFFull) + 1;
    unsigned long long old_seq = 0;
    std::string old_text;
    if (vxipc::read_file(req_seq, &old_text, 128)) old_seq = vxipc::parse_u64(old_text);
    if (seq == old_seq) ++seq;

    if (!vxipc::write_file_atomic(req_txt, script)) {
        std::cerr << "ERROR: cannot write request file\n";
        return 5;
    }
    if (!vxipc::write_file_atomic(req_seq, std::to_string(seq))) {
        std::cerr << "ERROR: cannot write request sequence\n";
        return 5;
    }

    ULONGLONG start = GetTickCount64();
    for (;;) {
        vxipc::Output out = vxipc::read_output(pid);
        if (out.present && out.seq == seq) {
            if (!out.body.empty()) {
                std::fwrite(out.body.data(), 1, out.body.size(), stdout);
                if (out.body.back() != '\n') std::fputc('\n', stdout);
                std::fflush(stdout);
            }
            return out.ok ? 0 : 2;
        }
        if (GetTickCount64() - start > static_cast<ULONGLONG>(timeout_seconds) * 1000ull) {
            std::cerr << "ERROR: timed out waiting for the script result\n";
            return 3;
        }
        Sleep(20);
    }
}
