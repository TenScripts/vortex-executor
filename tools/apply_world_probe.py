import pathlib
root = pathlib.Path('.')

def fix_raw(t):
    return t.replace(chr(92)*2 + 'n', chr(92) + 'n')

sampler = r'''// Thread RIP sampler for VxDll. Samples every thread of the host process
// 40 times at 0.5 s, maps each RIP to its module name and module-relative RVA.
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "../common/vx_ipc.h"
#include "vx_bridge.h"
namespace vxb {
namespace {
size_t module_size(uintptr_t base) {
    if (!base) return 0;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return 0;
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}
uintptr_t main_base() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }
std::string narrow_ascii(const wchar_t* ws, size_t n) {
    if (!ws || n == 0) return "unknown";
    int need = WideCharToMultiByte(CP_ACP, 0, ws, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return "unknown";
    std::string s(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_ACP, 0, ws, static_cast<int>(n), s.data(), need, nullptr, nullptr);
    while (!s.empty() && (s.back() == '\0' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s.empty() ? "unknown" : s;
}
std::string module_name_for(uintptr_t addr, uintptr_t* base_out) {
    HMODULE hmod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(addr), &hmod) && hmod) {
        if (base_out) *base_out = reinterpret_cast<uintptr_t>(hmod);
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(hmod, path, MAX_PATH);
        if (n > 0) {
            std::wstring ws(path, n);
            size_t slash = ws.find_last_of(L"\\/");
            if (slash != std::wstring::npos) ws = ws.substr(slash + 1);
            return narrow_ascii(ws.c_str(), ws.size());
        }
        return "module";
    }
    uintptr_t mb = main_base();
    if (base_out) *base_out = mb;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n > 0) {
        std::wstring ws(path, n);
        size_t slash = ws.find_last_of(L"\\/");
        if (slash != std::wstring::npos) ws = ws.substr(slash + 1);
        return narrow_ascii(ws.c_str(), ws.size());
    }
    return "unknown";
}
struct ThreadCtx { DWORD tid; HANDLE handle; };
void sample_once(std::map<std::pair<std::string, uintptr_t>, uint64_t>& counts, uint64_t& total) {
    DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    std::vector<ThreadCtx> threads;
    THREADENTRY32 te; te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) + sizeof(te.th32OwnerProcessID) && te.th32OwnerProcessID == pid) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                if (h) threads.push_back({te.th32ThreadID, h});
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    for (auto& tc : threads) {
        if (tc.tid == GetCurrentThreadId()) { CloseHandle(tc.handle); continue; }
        if (SuspendThread(tc.handle) == static_cast<DWORD>(-1)) { CloseHandle(tc.handle); continue; }
        CONTEXT ctx; ZeroMemory(&ctx, sizeof(ctx)); ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(tc.handle, &ctx)) {
            uintptr_t rip = static_cast<uintptr_t>(ctx.Rip);
            if (rip) {
                uintptr_t base = 0;
                std::string mod = module_name_for(rip, &base);
                uintptr_t rva = (base && rip >= base) ? (rip - base) : rip;
                counts[{mod, rva}]++;
                total++;
            }
        }
        ResumeThread(tc.handle); CloseHandle(tc.handle);
    }
}
}  // namespace
void sample_rip_histogram(const std::wstring& dir, unsigned samples, unsigned interval_ms) {
    if (samples == 0) samples = 1;
    if (interval_ms == 0) interval_ms = 1;
    uintptr_t mb = main_base();
    size_t msz = module_size(mb);
    std::string main_name = module_name_for(mb, nullptr);
    std::map<std::pair<std::string, uintptr_t>, uint64_t> counts;
    uint64_t total = 0;
    for (unsigned i = 0; i < samples; ++i) { sample_once(counts, total); if (i + 1 < samples) Sleep(interval_ms); }
    std::vector<std::pair<std::pair<std::string, uintptr_t>, uint64_t>> rows(counts.begin(), counts.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        if (a.first.first != b.first.first) return a.first.first < b.first.first;
        return a.first.second < b.first.second;
    });
    std::string out; char b[512];
    std::snprintf(b, sizeof(b), "# samples=%u interval_ms=%u threads_total=%llu main_base=0x%llx main_size=0x%llx main_module=%s\\n", samples, interval_ms, (unsigned long long)total, (unsigned long long)mb, (unsigned long long)msz, main_name.c_str());
    out += b;
    for (size_t i = 0; i < rows.size() && i < 40; ++i) {
        std::snprintf(b, sizeof(b), "%llu module=%s rva=0x%llx\\n", (unsigned long long)rows[i].second, rows[i].first.first.c_str(), (unsigned long long)rows[i].first.second);
        out += b;
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"rip_histogram.txt"), out);
}
}  // namespace vxb
'''
(root / 'src/dll/vx_sampler.cpp').write_text(fix_raw(sampler), encoding='utf-8', newline='')

hp = root / 'src/dll/vx_bridge.h'
h = hp.read_text(encoding='utf-8')
if 'std::string world_probe(' not in h:
    old = 'void sample_rip_histogram(const std::wstring& dir, unsigned samples, unsigned interval_ms);\n'
    assert old in h
    h = h.replace(old, old + '\n// Scan live process memory for BasePart/class instances and read fields.\nstd::string world_probe(const std::wstring& dir);\n', 1)
    hp.write_text(h, encoding='utf-8', newline='')

bp = root / 'src/dll/vx_bridge.cpp'
s = bp.read_text(encoding='utf-8')
if 'std::string world_probe(const std::wstring& dir)' not in s:
    code = r'''
// ---- live world instance probe -------------------------------------------
namespace {
bool wp_rpm(uintptr_t addr, void* buf, size_t n) {
    if (!addr || !buf || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, n, &got) && got == n;
}
std::string wp_hex(const uint8_t* p, size_t n) {
    std::string s; char h[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(h, sizeof(h), "%02x", p[i]); s += h; if (i + 1 < n) s += " "; }
    return s;
}
bool wp_printable(const uint8_t* p, size_t n) {
    if (!n) return false;
    for (size_t i = 0; i < n; ++i) if (p[i] < 0x20 || p[i] > 0x7e) return false;
    return true;
}
bool wp_read_str(uintptr_t ptr, uint64_t len, std::string* text, std::string* hexout) {
    if (!ptr || ptr < 0x10000 || len == 0 || len > 200) return false;
    std::vector<uint8_t> b(static_cast<size_t>(len));
    if (!wp_rpm(ptr, b.data(), b.size())) return false;
    if (!wp_printable(b.data(), b.size())) return false;
    text->assign(reinterpret_cast<const char*>(b.data()), b.size());
    *hexout = wp_hex(b.data(), b.size());
    return true;
}
bool wp_read_rust_string(uintptr_t base, std::string* text, std::string* hexout, uint64_t* pptr, uint64_t* plen) {
    uint64_t p = 0, l = 0;
    if (!wp_rpm(base, &p, 8) || !wp_rpm(base + 8, &l, 8)) return false;
    if (pptr) *pptr = p;
    if (plen) *plen = l;
    return wp_read_str(p, l, text, hexout);
}
bool wp_read_class_name(uintptr_t cls, std::string* text, std::string* hexout) {
    if (!cls) return false;
    uint64_t p = 0, l = 0;
    if (!wp_rpm(cls, &p, 8) || !wp_rpm(cls + 8, &l, 8)) return false;
    return wp_read_str(p, l, text, hexout);
}
struct WpHit { int kind; uintptr_t hit; const char* tname; };
struct WpCand {
    uintptr_t ptr = 0, hit = 0, cls = 0;
    const char* tname = "";
    std::string clsname, clsname_hex, name, name_hex;
    uint64_t nameptr = 0, namelen = 0;
    uint8_t size_bytes[12];
    float sx = 0, sy = 0, sz = 0;
    bool ok = false; int score = 0;
};
bool wp_read_fields(const WpCand& c, std::string* name, std::string* name_hex, uint64_t* nptr, uint64_t* nlen, float* sx, float* sy, float* sz, std::string* size_bytes_hex) {
    uint64_t p = 0, l = 0;
    if (!wp_read_rust_string(c.ptr, name, name_hex, &p, &l)) return false;
    uint8_t sb[12];
    if (!wp_rpm(c.ptr + 0xb4, sb, sizeof(sb))) return false;
    float x = 0, y = 0, z = 0;
    std::memcpy(&x, sb, 4); std::memcpy(&y, sb + 4, 4); std::memcpy(&z, sb + 8, 4);
    if (!(x == x) || !(y == y) || !(z == z)) return false;
    if (x > 1e8f || x < -1e8f || y > 1e8f || y < -1e8f || z > 1e8f || z < -1e8f) return false;
    if (nptr) *nptr = p; if (nlen) *nlen = l;
    if (sx) *sx = x; if (sy) *sy = y; if (sz) *sz = z;
    if (size_bytes_hex) *size_bytes_hex = wp_hex(sb, sizeof(sb));
    return true;
}
}  // namespace
std::string world_probe(const std::wstring& dir) {
    uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    struct Target { const char* name; int kind; uintptr_t va; };
    Target targets[] = {
        {"BasePart", 1, mb + 0x7967c38}, {"Part", 1, mb + 0x795a308},
        {"MeshPart", 1, mb + 0x78b0030}, {"SpawnLocation", 1, mb + 0x7872f00},
        {"Seat", 1, mb + 0x79cefe8}, {"BasePartProps", 2, mb + 0x5aa8130},
        {"BasePartMembers", 2, mb + 0x795f8b8}, {"BasePartNameStr", 2, mb + 0x59c414b},
    };
    std::vector<WpHit> hits;
    uint64_t hit_counts[8] = {0}; uint64_t scanned = 0, total_hits = 0;
    const uint64_t kCap = 2600000000ULL;
    uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
    while (addr < 0x7ffffffff000ULL && VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress); size_t rsz = mbi.RegionSize;
        if (base + rsz < base) break;
        bool ok = mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED) &&
                  (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
                  !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (ok) {
            std::vector<uint8_t> buf(1 << 20); size_t off = 0;
            while (off < rsz && scanned < kCap) {
                size_t n = std::min<size_t>(1 << 20, rsz - off);
                if (n < 8) break;
                if (wp_rpm(base + off, buf.data(), n)) {
                    for (size_t i = 0; i + 8 <= n; i += 8) {
                        uint64_t v = 0; std::memcpy(&v, buf.data() + i, 8);
                        for (size_t ti = 0; ti < sizeof(targets) / sizeof(targets[0]); ++ti) {
                            if (v == targets[ti].va) {
                                hit_counts[ti]++; total_hits++;
                                if (hits.size() < 300) hits.push_back({targets[ti].kind, base + off + i, targets[ti].name});
                            }
                        }
                    }
                    scanned += n;
                }
                off += n;
            }
        }
        addr = base + rsz;
    }
    std::string out; char b[1024];
    std::snprintf(b, sizeof(b), "world_probe=v1 module_base=0x%llx scanned=0x%llx hits=%llu recorded=%llu\\n", (unsigned long long)mb, (unsigned long long)scanned, (unsigned long long)total_hits, (unsigned long long)hits.size());
    out += b; out += "target_counts=";
    for (size_t ti = 0; ti < sizeof(targets) / sizeof(targets[0]); ++ti) { std::snprintf(b, sizeof(b), "%s:%llu ", targets[ti].name, (unsigned long long)hit_counts[ti]); out += b; }
    out += "\\n";
    std::vector<WpCand> cands;
    for (const auto& h : hits) {
        if (h.kind != 1) { std::snprintf(b, sizeof(b), "other_hit kind=%s hit=0x%llx\\n", h.tname, (unsigned long long)h.hit); out += b; continue; }
        WpCand c; c.hit = h.hit; c.ptr = (h.hit >= 0x98) ? (h.hit - 0x98) : 0; c.cls = h.hit; c.tname = h.tname;
        wp_read_class_name(c.cls, &c.clsname, &c.clsname_hex);
        std::string name, name_hex, sbhex; uint64_t np = 0, nl = 0; float sx = 0, sy = 0, sz = 0;
        if (c.ptr && wp_read_fields(c, &name, &name_hex, &np, &nl, &sx, &sy, &sz, &sbhex)) {
            c.ok = true; c.name = name; c.name_hex = name_hex; c.nameptr = np; c.namelen = nl; c.sx = sx; c.sy = sy; c.sz = sz;
            std::memcpy(c.size_bytes, &sx, 4); std::memcpy(c.size_bytes + 4, &sy, 4); std::memcpy(c.size_bytes + 8, &sz, 4);
            c.score = 2; if (c.clsname == h.tname) c.score += 4; if (!name.empty()) c.score += 2; if (!(sx == 4 && sy == 1 && sz == 2)) c.score += 1;
            cands.push_back(c);
        }
        std::snprintf(b, sizeof(b), "class_hit kind=%s hit=0x%llx cand=0x%llx clsname=%s clsname_len=%llu name_ok=%d nameptr=0x%llx namelen=%llu name=%s name_hex=[%s] size_bytes=[%s] size=(%g,%g,%g)\\n", h.tname, (unsigned long long)h.hit, (unsigned long long)c.ptr, c.clsname.empty() ? "(none)" : c.clsname.c_str(), (unsigned long long)c.clsname.size(), c.ok ? 1 : 0, (unsigned long long)np, (unsigned long long)nl, c.name.empty() ? "(none)" : c.name.c_str(), name_hex.c_str(), sbhex.c_str(), sx, sy, sz);
        out += b;
        if (cands.size() >= 80) break;
    }
    if (!cands.empty()) {
        const WpCand& c0 = cands[0]; out += "\\n";
        std::snprintf(b, sizeof(b), "dump candidate=0x%llx class_hit=0x%llx\\n", (unsigned long long)c0.ptr, (unsigned long long)c0.hit); out += b;
        uint8_t raw[0x1a0];
        if (wp_rpm(c0.ptr, raw, sizeof(raw))) {
            for (size_t i = 0; i < sizeof(raw); i += 16) {
                std::string hx = wp_hex(raw + i, 16); char asc[17];
                for (size_t j = 0; j < 16; ++j) { uint8_t ch = raw[i + j]; asc[j] = (ch >= 0x20 && ch <= 0x7e) ? static_cast<char>(ch) : '.'; }
                asc[16] = 0;
                std::snprintf(b, sizeof(b), "cand+0x%03llx %s |%s|\\n", (unsigned long long)i, hx.c_str(), asc); out += b;
            }
        }
    }
    WpCand best; int best_score = -1;
    for (const auto& c : cands) if (c.ok && c.score > best_score) { best = c; best_score = c.score; }
    out += "\\n";
    if (best.ok) {
        std::string n1, nh1, sb1, n2, nh2, sb2; uint64_t p1 = 0, l1 = 0, p2 = 0, l2 = 0; float x1 = 0, y1 = 0, z1 = 0, x2 = 0, y2 = 0, z2 = 0;
        bool ok1 = wp_read_fields(best, &n1, &nh1, &p1, &l1, &x1, &y1, &z1, &sb1);
        Sleep(1000);
        bool ok2 = wp_read_fields(best, &n2, &nh2, &p2, &l2, &x2, &y2, &z2, &sb2);
        bool stable_name = ok1 && ok2 && n1 == n2 && p1 == p2 && l1 == l2;
        bool stable_size = ok1 && ok2 && x1 == x2 && y1 == y2 && z1 == z2;
        std::snprintf(b, sizeof(b), "selected ptr=0x%llx class_hit=0x%llx target=%s class_name=%s class_name_hex=[%s]\\n", (unsigned long long)best.ptr, (unsigned long long)best.hit, best.tname, best.clsname.c_str(), best.clsname_hex.c_str()); out += b;
        std::snprintf(b, sizeof(b), "read1 ok=%d name_ptr=0x%llx name_len=%llu name=%s name_hex=[%s] size_bytes=[%s] size=(%g,%g,%g)\\n", ok1 ? 1 : 0, (unsigned long long)p1, (unsigned long long)l1, n1.c_str(), nh1.c_str(), sb1.c_str(), x1, y1, z1); out += b;
        std::snprintf(b, sizeof(b), "read2 ok=%d name_ptr=0x%llx name_len=%llu name=%s name_hex=[%s] size_bytes=[%s] size=(%g,%g,%g)\\n", ok2 ? 1 : 0, (unsigned long long)p2, (unsigned long long)l2, n2.c_str(), nh2.c_str(), sb2.c_str(), x2, y2, z2); out += b;
        std::snprintf(b, sizeof(b), "stable_name=%d stable_size=%d\\n", stable_name ? 1 : 0, stable_size ? 1 : 0); out += b;
    } else {
        out += "selected=(none) no class-pointer candidate with readable Name+Size\\n";
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"world_probe.txt"), out);
    return out;
}
'''
    code = fix_raw(code)
    idx = s.rfind('\n}  // namespace vxb')
    assert idx >= 0
    s = s[:idx] + '\n' + code + s[idx:]
    bp.write_text(s, encoding='utf-8', newline='')

dp = root / 'src/dll/vxdll.cpp'
t = dp.read_text(encoding='utf-8')
if 'vx_world_probe' not in t:
    old = '''                vx::ExecResult result;
                if (!read_ok) {
                    result.ok = false;
                    result.output = "[error] could not read request file\\n";
                    last_error = "could not read request file";
                } else {
                    result = engine.execute(script, "=vortex", 15000);
                    last_error = result.ok ? "" : "script error";
                }'''
    new = '''                vx::ExecResult result;
                if (!read_ok) {
                    result.ok = false;
                    result.output = "[error] could not read request file\\n";
                    last_error = "could not read request file";
                } else if (script.find("-- vx_world_probe") != std::string::npos) {
                    result.ok = true;
                    result.output = vxb::world_probe(dir);
                    result.timed_out = false;
                    result.elapsed_ms = 0.0;
                    last_error = "";
                } else {
                    result = engine.execute(script, "=vortex", 15000);
                    last_error = result.ok ? "" : "script error";
                }'''
    assert old in t, 'vxdll exec block not found'
    t = t.replace(old, new, 1)
    dp.write_text(t, encoding='utf-8', newline='')
print('world probe patched')
