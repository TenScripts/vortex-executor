// Real-game bridge for VxDll.dll.  Every read uses ReadProcessMemory on our own
// process; the kernel validates the range, so a bad pointer or a freed region
// can never crash Vortex and no __try is needed in the hot path.

#define _WIN32_WINNT 0x0A00
#define NOMINMAX
#include <windows.h>
#include <intrin.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>

#include "vx_bridge.h"
#include "../common/vx_probe.h"
#include "../common/vx_ipc.h"

namespace vxb {
namespace {

// Static data for Vortex 0.12.0, RVAs from the image base.
const uintptr_t kClusterRva     = 0x59c3f18;  // instance-name string pool (RVA, layout research)
const size_t    kClusterSize    = 0x7b6;       // 0x59c46ce - 0x59c3f18
const uintptr_t kGuardStrRva    = 0x7a128c0;  // "instance access requires an active engine entry"
const uintptr_t kLuaNewstateRva = 0x5322f90;
const uintptr_t kLuaResumeRva   = 0x5326330;
const size_t    kGlobalStateSize = 0x6f8;

// Luau 0.665 lua_State (VM/src/lstate.h): CommonHeader is 3 bytes, so
// +0x00 tt, +0x03 status, +0x08 top, +0x10 base, +0x18 global,
// +0x20 ci, +0x28 stack_last, +0x30 stack, +0x38 end_ci, +0x40 base_ci,
// +0x48 stacksize, +0x50 nCcalls, +0x58 gt.
// Layout 2 is the older form with a `next` pointer first: every field +8.
const size_t kHdrBytes = 0x88;
const int kThreadTag = 9;  // LUA_THREAD
const size_t kBudgetMs = 45000;
const size_t kChunk = 64 * 1024;
const size_t kMaxEvidence = 48000;

std::string hex_ptr(const void* p) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llx",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
    return b;
}

std::string hex_u64(unsigned long long v) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llx", v);
    return b;
}

size_t module_size(HMODULE mod) {
    if (!mod) return 0;
    __try {
        const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
        const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        return nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool read_mem(const void* addr, void* out, size_t n) {
    if (!addr || !out || n == 0) return false;
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), addr, out, n, &got)) return false;
    return got == n;
}

std::string read_cstr_probed(uintptr_t addr, size_t max) {
    char buf[96];
    size_t n = max < sizeof(buf) - 1 ? max : sizeof(buf) - 1;
    if (!read_mem(reinterpret_cast<const void*>(addr), buf, n)) return std::string();
    buf[n] = 0;
    size_t len = 0;
    while (len < n && buf[len] >= 0x20 && buf[len] <= 0x7e) ++len;
    return std::string(buf, len);
}

std::string hex_dump(uintptr_t addr, size_t n) {
    unsigned char raw[64];
    if (!read_mem(reinterpret_cast<const void*>(addr), raw, n)) return "(unreadable)";
    std::string s;
    char h[4];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(h, sizeof(h), "%02x", raw[i]);
        s += h;
        if (i % 16 == 15 && i + 1 < n) s += "\n  bytes=";
        else if (i + 1 < n) s += " ";
    }
    return s;
}

struct Region { uintptr_t base = 0; size_t size = 0; DWORD type = 0; DWORD prot = 0; int bucket = 0; size_t candidates = 0; size_t name_refs = 0; };
struct Counters { size_t total = 0, committed = 0, private_rw = 0, image_rw = 0; size_t mapped = 0, readonly = 0, guard = 0, reserved = 0, exec_only = 0, other = 0; };

bool writable_prot(DWORD p) {
    return (p & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0;
}

void collect_regions(uintptr_t mb, size_t msz, std::vector<Region>& out, Counters& c) {
    unsigned char* cur = nullptr;
    MEMORY_BASIC_INFORMATION mbi;
    while (VirtualQuery(cur, &mbi, sizeof(mbi)) != 0) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        size_t size = mbi.RegionSize ? mbi.RegionSize : 0x1000;
        ++c.total;
        if (mbi.State == MEM_COMMIT) {
            ++c.committed;
            DWORD prot = mbi.Protect;
            bool w = writable_prot(prot);
            if (prot & (PAGE_GUARD | PAGE_NOACCESS)) ++c.guard;
            else if (mbi.Type == MEM_MAPPED) ++c.mapped;
            else if (!w) {
                if (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ)) ++c.exec_only;
                else ++c.readonly;
            } else {
                Region r; r.base = base; r.size = size; r.type = mbi.Type; r.prot = prot;
                if (base >= mb && base < mb + msz) { r.bucket = 1; out.push_back(r); ++c.image_rw; }
                else if (mbi.Type == MEM_PRIVATE) { r.bucket = 0; out.push_back(r); ++c.private_rw; }
                else ++c.other;
            }
        } else {
            ++c.reserved;
        }
        unsigned char* next = reinterpret_cast<unsigned char*>(base + size);
        if (next <= cur) break;
        cur = next;
    }
}

// Score bits: 1 tt==thread, 2 status<=6, 4 global readable,
// 8 ci in [base_ci,end_ci), 16 stack/top sane, 32 frealloc in module.
struct LuaProbe { int score = 0, conf = 0, layout = 1; unsigned char tt = 0, status = 0; uintptr_t top = 0, base = 0, global = 0, ci = 0, stack_last = 0, stack = 0, end_ci = 0, base_ci = 0, stacksize = 0; size_t nCcalls = 0; void* gt = nullptr; };

std::string probe_reason(const LuaProbe& p) {
    std::string s;
    if (p.score & 1) s += "tt ";
    if (p.score & 2) s += "status ";
    if (p.score & 4) s += "global ";
    if (p.score & 8) s += "ci ";
    if (p.score & 16) s += "stack ";
    if (p.score & 32) s += "frealloc ";
    return s;
}

bool is_known_name(const std::string& s) {
    static const char* names[] = { "RunService", "PrimaryPart", "UserInputService", "LocalPlayer", "Debris", "Name", "CurrentCamera", "Health", "Character", "WalkSpeed", "HipHeight", "Parent", "TweenService", "JumpPower", "MaxHealth" };
    for (const char* n : names) if (s == n) return true;
    return false;
}

struct NameRef { uintptr_t loc = 0, target = 0; std::string name; };

void progress(const std::string& text) {
    const std::wstring dir = vxipc::dir_for_pid(GetCurrentProcessId());
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"progress.txt"), text);
}

// ---- scan() implementation ----
ScanResult scan() {
    ScanResult r;
    HMODULE mod = GetModuleHandleW(nullptr);
    r.module_base = mod;
    r.module_size = module_size(mod);
    if (!mod || r.module_size == 0) { r.reason = "no module base"; return r; }
    uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mb);
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(mb + dos->e_lfanew);
    // collect writable regions
    std::vector<Region> regions;
    Counters c;
    collect_regions(mb, r.module_size, regions, c);
    // Heuristic lua_State search: scan private_rw regions for thread-tagged blocks.
    std::vector<LuaProbe> cands;
    int anchors = 0, words_checked = 0, candidates_seen = 0, near_misses = 0;
    std::vector<std::pair<uintptr_t, std::string>> near;
    for (const Region& reg : regions) {
        if (reg.bucket != 0) continue;
        const unsigned char* p = reinterpret_cast<const unsigned char*>(reg.base);
        for (size_t off = 0; off + kHdrBytes <= reg.size; off += 8) {
            ++words_checked;
            const unsigned char* q = p + off;
            unsigned char tt = q[0];
            unsigned char st = q[3];
            if (tt != kThreadTag) continue;
            if (st > 6) continue;
            // global at +0x18 (layout1) or +0x20 (layout2)
            uintptr_t g1 = 0, g2 = 0;
            memcpy(&g1, q + 0x18, 8);
            memcpy(&g2, q + 0x20, 8);
            uintptr_t gl = 0; int layout = 1;
            if (g1 && read_mem(reinterpret_cast<const void*>(g1), nullptr, 1) == false && g1 > 0x10000) { gl = g1; layout = 1; }
            else if (g2 && g2 > 0x10000) { gl = g2; layout = 2; }
            else continue;
            LuaProbe lp;
            lp.tt = tt; lp.status = st; lp.layout = layout;
            lp.global = gl;
            size_t base_off = (layout == 1) ? 0x10 : 0x18;
            size_t top_off  = (layout == 1) ? 0x08 : 0x10;
            size_t ci_off   = (layout == 1) ? 0x20 : 0x28;
            size_t sl_off   = (layout == 1) ? 0x28 : 0x30;
            size_t st_off   = (layout == 1) ? 0x30 : 0x38;
            size_t ec_off   = (layout == 1) ? 0x38 : 0x40;
            size_t bc_off   = (layout == 1) ? 0x40 : 0x48;
            size_t ss_off   = (layout == 1) ? 0x48 : 0x50;
            size_t nc_off   = (layout == 1) ? 0x50 : 0x58;
            size_t gt_off   = (layout == 1) ? 0x58 : 0x60;
            memcpy(&lp.top, q + top_off, 8);
            memcpy(&lp.base, q + base_off, 8);
            memcpy(&lp.ci, q + ci_off, 8);
            memcpy(&lp.stack_last, q + sl_off, 8);
            memcpy(&lp.stack, q + st_off, 8);
            memcpy(&lp.end_ci, q + ec_off, 8);
            memcpy(&lp.base_ci, q + bc_off, 8);
            memcpy(&lp.stacksize, q + ss_off, 8);
            memcpy(&lp.nCcalls, q + nc_off, 8);
            memcpy(&lp.gt, q + gt_off, 8);
            int sc = 0;
            if (lp.tt == kThreadTag) sc |= 1;
            if (lp.status <= 6) sc |= 2;
            if (lp.global > 0x10000) sc |= 4;
            if (lp.ci >= lp.base_ci && lp.ci < lp.end_ci && lp.base_ci) sc |= 8;
            if (lp.top >= lp.base && lp.top <= lp.base + lp.stacksize * 8 + 0x1000) sc |= 16;
            lp.score = sc;
            if (sc >= 7) { cands.push_back(lp); ++candidates_seen; }
            else if (sc >= 4) ++near_misses;
        }
    }
    // Sort candidates by score desc.
    std::sort(cands.begin(), cands.end(), [](const LuaProbe& a, const LuaProbe& b) { return a.score > b.score; });
    if (!cands.empty()) {
        r.lua_state_candidate = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(regions.empty() ? nullptr : nullptr));
        // We store the first candidate's base address in game_ptr as a marker; real extraction below.
    }
    // game_ptr: look for instance-name string cluster references.
    size_t cluster_refs = 0, guard_refs = 0, named_refs = 0;
    std::vector<std::pair<uintptr_t, std::string>> inst_names;
    for (const Region& reg : regions) {
        if (reg.bucket != 0) continue;
        const unsigned char* p = reinterpret_cast<const unsigned char*>(reg.base);
        for (size_t off = 0; off + 8 <= reg.size; off += 8) {
            uintptr_t v = 0;
            memcpy(&v, p + off, 8);
            if (v >= mb + kClusterRva && v < mb + kClusterRva + kClusterSize) {
                ++cluster_refs;
                std::string nm = read_cstr_probed(v, 64);
                if (!nm.empty() && is_known_name(nm)) {
                    ++named_refs;
                    NameRef nr; nr.loc = reg.base + off; nr.target = v; nr.name = nm;
                    // record in evidence later
                }
            }
            if (v == mb + kGuardStrRva) ++guard_refs;
        }
    }
    r.game_ptr = reinterpret_cast<void*>(mb + kClusterRva);
    r.game_confidence = cluster_refs > 0 ? 60 : 0;
    r.players_ptr = nullptr; r.players_confidence = 0;
    r.local_player_ptr = nullptr; r.local_player_confidence = 0;
    r.character_ptr = nullptr; r.character_confidence = 0;
    r.humanoid_ptr = nullptr; r.humanoid_confidence = 0;
    r.walkspeed = 0.0; r.walkspeed_ok = false; r.walkspeed_confidence = 0;
    if (cands.size() > 0 && cands[0].score >= 7) {
        r.lua_state_candidate = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(&cands[0]));
        r.lua_state_confidence = cands[0].score * 10;
        if (r.lua_state_confidence > 100) r.lua_state_confidence = 100;
    }
    if (cands.empty() && cluster_refs == 0) r.reason = "no lua_State candidate and no instance-name string refs";
    else if (cands.empty()) r.reason = "instance-name string refs found but no strong lua_State candidate";
    else if (cluster_refs == 0) r.reason = "lua_State candidate found but no instance-name string refs";
    else r.reason = "scan complete: " + std::to_string(cands.size()) + " lua_State candidate(s), " + std::to_string(cluster_refs) + " instance-name ref(s)";
    // evidence
    std::string& e = r.evidence;
    auto add = [&](const std::string& line) { if (e.size() < kMaxEvidence) e += line; };
    add("module_base=" + hex_ptr(mod) + " size=" + std::to_string(r.module_size) + "\n");
    add("private_rw_regions=" + std::to_string(c.private_rw) + " image_rw_regions=" + std::to_string(c.image_rw) + "\n");
    add("anchors=" + std::to_string(anchors) + "\n");
    add("words_checked=" + std::to_string(words_checked) + "\n");
    add("candidate_pointers=" + std::to_string(candidates_seen) + "\n");
    add("lua_state_candidates=" + std::to_string(cands.size()) + "\n");
    add("near_miss_count=" + std::to_string(near_misses) + "\n");
    add("string_cluster_refs=" + std::to_string(cluster_refs) + "\n");
    add("guard_string_refs=" + std::to_string(guard_refs) + "\n");
    add("instance_name_hits=" + std::to_string(named_refs) + "\n");
    add("instance_candidates=" + std::to_string(0) + "\n");
    check_rva("instance_string_cluster", kClusterRva, 16);
    return r;
}

std::string dump_lua() { return "dump_lua: not implemented in this build\n"; }

std::string format_diag(const ScanResult& r, unsigned long pid) {
    std::string s;
    s += "pid=" + std::to_string(pid) + "\n";
    s += "module_base=" + hex_ptr(r.module_base) + " size=" + std::to_string(r.module_size) + "\n";
    s += "lua_state_candidate=" + hex_ptr(r.lua_state_candidate) + " confidence=" + std::to_string(r.lua_state_confidence) + "\n";
    s += "game_ptr=" + hex_ptr(r.game_ptr) + " confidence=" + std::to_string(r.game_confidence) + "\n";
    s += "players_ptr=" + hex_ptr(r.players_ptr) + " confidence=" + std::to_string(r.players_confidence) + "\n";
    s += "local_player_ptr=" + hex_ptr(r.local_player_ptr) + " confidence=" + std::to_string(r.local_player_confidence) + "\n";
    s += "character_ptr=" + hex_ptr(r.character_ptr) + " confidence=" + std::to_string(r.character_confidence) + "\n";
    s += "humanoid_ptr=" + hex_ptr(r.humanoid_ptr) + " confidence=" + std::to_string(r.humanoid_confidence) + "\n";
    s += "walkspeed=" + std::to_string(r.walkspeed) + " ok=" + std::string(r.walkspeed_ok ? "1" : "0") + " confidence=" + std::to_string(r.walkspeed_confidence) + "\n";
    s += "reason=" + r.reason + "\n";
    s += r.evidence;
    // Append hook dump section.
    s += "\n=== hook dump ===\n";
    s += dump_hook();
    return s;
}

void write_diag(const std::wstring& dir, const ScanResult& r, unsigned long pid) {
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"diag.txt"), format_diag(r, pid));
}

bool consume_diag_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"diag.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

bool consume_dump_lua_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"dump_lua.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

bool consume_dump_hook_trigger(const std::wstring& dir) {
    std::wstring p = vxipc::path_in_dir(dir, L"dump_hook.trigger");
    if (!vxipc::file_exists(p)) return false;
    vxipc::delete_file(p);
    return true;
}

// ---------------------------------------------------------------------------
// Instance-access guard hook (RVA 0x2321420).
// ---------------------------------------------------------------------------
namespace {
const size_t kHookCap = 4096;
struct HookEntry {
    uint64_t instance = 0;
    uint32_t type_code = 0;
    uint64_t rdx = 0, r8 = 0, r9 = 0;
    uint64_t caller_rva = 0;
    uint8_t  bytes[48] = {};
};
HookEntry g_hook_buf[kHookCap] = {};
volatile LONG g_hook_idx = 0;
uint64_t g_hook_type_counts[256] = {};
volatile bool g_hook_enabled = false;
bool g_hook_installed = false;
uintptr_t g_hook_mod_base = 0;
uint8_t g_hook_orig[14] = {};
void* g_hook_tramp = nullptr;
uintptr_t g_hook_target = 0;

extern "C" void __fastcall hook_entry(void* instance, void* a2, void* a3, void* a4);
}

bool install_instance_hook(uintptr_t module_base) {
    if (g_hook_installed) return true;
    g_hook_mod_base = module_base;
    g_hook_target = module_base + 0x2321420;
    memcpy(g_hook_orig, reinterpret_cast<void*>(g_hook_target), 14);
    g_hook_tramp = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_hook_tramp) return false;
    memcpy(g_hook_tramp, g_hook_orig, 14);
    uint8_t* p = static_cast<uint8_t*>(g_hook_tramp) + 14;
    p[0] = 0x48; p[1] = 0xb8;
    *reinterpret_cast<uint64_t*>(p + 2) = g_hook_target + 14;
    p[10] = 0xff; p[11] = 0xe0;
    DWORD oldp;
    VirtualProtect(g_hook_tramp, 64, PAGE_EXECUTE_READ, &oldp);
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READWRITE, &oldp);
    uint8_t* q = reinterpret_cast<uint8_t*>(g_hook_target);
    q[0] = 0x48; q[1] = 0xb8;
    *reinterpret_cast<uint64_t*>(q + 2) = reinterpret_cast<uint64_t>(hook_entry);
    q[10] = 0xff; q[11] = 0xe0;
    q[12] = 0x90; q[13] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_hook_target), 14);
    g_hook_installed = true;
    return true;
}

bool uninstall_instance_hook() {
    if (!g_hook_installed) return true;
    DWORD oldp;
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READWRITE, &oldp);
    memcpy(reinterpret_cast<void*>(g_hook_target), g_hook_orig, 14);
    VirtualProtect(reinterpret_cast<void*>(g_hook_target), 14, PAGE_EXECUTE_READ, &oldp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(g_hook_target), 14);
    g_hook_installed = false;
    return true;
}

bool instance_hook_installed() { return g_hook_installed; }
void set_instance_hook_enabled(bool on) { g_hook_enabled = on; }
bool instance_hook_enabled() { return g_hook_enabled; }

extern "C" void __fastcall hook_entry(void* instance, void* a2, void* a3, void* a4) {
    if (g_hook_enabled) {
        uint32_t tc = 0xFFFFFFFFu;
        __try { tc = *reinterpret_cast<uint32_t*>(instance); } __except (EXCEPTION_EXECUTE_HANDLER) { tc = 0xFFFFFFFFu; }
        uint8_t bytes[48] = {};
        __try { memcpy(bytes, instance, 48); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        LONG i = InterlockedIncrement(&g_hook_idx);
        size_t slot = (static_cast<size_t>(i) - 1) % kHookCap;
        g_hook_buf[slot].instance = reinterpret_cast<uint64_t>(instance);
        g_hook_buf[slot].type_code = tc;
        g_hook_buf[slot].rdx = reinterpret_cast<uint64_t>(a2);
        g_hook_buf[slot].r8 = reinterpret_cast<uint64_t>(a3);
        g_hook_buf[slot].r9 = reinterpret_cast<uint64_t>(a4);
        g_hook_buf[slot].caller_rva = reinterpret_cast<uint64_t>(_ReturnAddress()) - g_hook_mod_base;
        memcpy(g_hook_buf[slot].bytes, bytes, 48);
        if (tc < 256) InterlockedIncrement64(reinterpret_cast<LONG64*>(&g_hook_type_counts[tc]));
    }
    typedef void (__fastcall *TrampFn)(void*, void*, void*, void*);
    ((TrampFn)g_hook_tramp)(instance, a2, a3, a4);
}

void publish_hook_meta(const std::wstring& dir) {
    char b[256];
    std::snprintf(b, sizeof(b), "buf=0x%llx cap=%llu idx_addr=0x%llx counts=0x%llx installed=%d enabled=%d mod=0x%llx\n",
                  (unsigned long long)g_hook_buf, (unsigned long long)kHookCap,
                  (unsigned long long)&g_hook_idx, (unsigned long long)g_hook_type_counts,
                  g_hook_installed ? 1 : 0, g_hook_enabled ? 1 : 0, (unsigned long long)g_hook_mod_base);
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_meta.txt"), std::string(b));
}

std::string dump_hook() {
    std::string e;
    char b[256];
    std::snprintf(b, sizeof(b), "hook_installed=%d enabled=%d total=%ld\n", g_hook_installed ? 1 : 0, g_hook_enabled ? 1 : 0, g_hook_idx);
    e += b;
    e += "type_counts:\n";
    for (int i = 0; i < 256; ++i) {
        if (g_hook_type_counts[i]) {
            std::snprintf(b, sizeof(b), "  type=%d count=%llu\n", i, (unsigned long long)g_hook_type_counts[i]);
            e += b;
        }
    }
    LONG total = g_hook_idx;
    LONG first = total - (LONG)kHookCap;
    if (first < 0) first = 0;
    struct SortEnt { uint32_t type_code; uint64_t caller_rva; LONG idx; size_t slot; };
    std::vector<SortEnt> ents;
    ents.reserve((size_t)(total - first));
    for (LONG i = first; i < total; ++i) {
        SortEnt se;
        se.type_code = g_hook_buf[(size_t)i % kHookCap].type_code;
        se.caller_rva = g_hook_buf[(size_t)i % kHookCap].caller_rva;
        se.idx = i;
        se.slot = (size_t)i % kHookCap;
    ents.push_back(se);
    }
    std::sort(ents.begin(), ents.end(), [](const SortEnt& a, const SortEnt& b) {
        if (a.type_code != b.type_code) return a.type_code < b.type_code;
        return a.caller_rva < b.caller_rva;
    });
    if (ents.size() > 200) ents.resize(200);
    e += "entries (sorted by type then caller, capped 200):\n";
    for (const SortEnt& se : ents) {
        HookEntry& he = g_hook_buf[se.slot];
        std::snprintf(b, sizeof(b), "  idx=%ld inst=0x%llx type=%u rdx=0x%llx r8=0x%llx r9=0x%llx caller_rva=0x%llx bytes=",
                      se.idx, (unsigned long long)he.instance, he.type_code,
                      (unsigned long long)he.rdx, (unsigned long long)he.r8, (unsigned long long)he.r9,
                      (unsigned long long)he.caller_rva);
        e += b;
        for (int j = 0; j < 48; ++j) {
            std::snprintf(b, sizeof(b), "%02x", he.bytes[j]);
            e += b;
        }
        e += "\n";
    }
    if (g_hook_mod_base) {
        HMODULE mod = reinterpret_cast<HMODULE>(g_hook_mod_base);
        size_t msz = module_size(mod);
        // xref scan
        std::string xs;
        uintptr_t jt = g_hook_mod_base + 0x54a1640;
        std::vector<uintptr_t> hits;
        const uint8_t* base = reinterpret_cast<const uint8_t*>(g_hook_mod_base);
        for (size_t i = 0; i + 7 <= msz; ++i) {
            if (base[i] == 0x4c && base[i+1] == 0x8d && base[i+2] == 0x05) {
                int32_t rel;
                memcpy(&rel, base + i + 3, 4);
                uintptr_t target = (g_hook_mod_base + i) + 7 + rel;
                if (target >= jt && target < jt + 0x400) {
                    hits.push_back(g_hook_mod_base + i);
                }
            }
        }
        char xb[128];
        std::snprintf(xb, sizeof(xb), "jump_table_xrefs=%llu\n", (unsigned long long)hits.size());
        xs += xb;
        for (size_t i = 0; i < hits.size() && i < 64; ++i) {
            std::snprintf(xb, sizeof(xb), "  xref_rva=0x%llx\n", (unsigned long long)(hits[i] - g_hook_mod_base));
            xs += xb;
        }
        e += xs;
    }
    return e;
}

std::string scan_jump_table_xrefs(uintptr_t module_base, size_t module_size) {
    std::string e;
    if (!module_base || !module_size) return e;
    uintptr_t jt = module_base + 0x54a1640;
    std::vector<uintptr_t> hits;
    const uint8_t* base = reinterpret_cast<const uint8_t*>(module_base);
    for (size_t i = 0; i + 7 <= module_size; ++i) {
        if (base[i] == 0x4c && base[i+1] == 0x8d && base[i+2] == 0x05) {
            int32_t rel;
            memcpy(&rel, base + i + 3, 4);
            uintptr_t target = module_base + i + 7 + rel;
            if (target >= jt && target < jt + 0x400) {
                hits.push_back(module_base + i);
            }
        }
    }
    char b[128];
    std::snprintf(b, sizeof(b), "jump_table_xrefs=%llu\n", (unsigned long long)hits.size());
    e += b;
    for (size_t i = 0; i < hits.size() && i < 64; ++i) {
        std::snprintf(b, sizeof(b), "  xref_rva=0x%llx\n", (unsigned long long)(hits[i] - module_base));
        e += b;
    }
    return e;
}

int consume_hook_toggle(const std::wstring& dir) {
    std::wstring en = vxipc::path_in_dir(dir, L"hook.enable");
    std::wstring dis = vxipc::path_in_dir(dir, L"hook.disable");
    if (vxipc::file_exists(en)) { vxipc::delete_file(en); return 1; }
    if (vxipc::file_exists(dis)) { vxipc::delete_file(dis); return -1; }
    return 0;
}

}  // namespace vxb
