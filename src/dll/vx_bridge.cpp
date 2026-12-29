// Real-game bridge for VxDll.dll.  Every read uses ReadProcessMemory on our own
// process; the kernel validates the range, so a bad pointer or a freed region
// can never crash Vortex and no __try is needed in the hot path.

#define _WIN32_WINNT 0x0A00
#define NOMINMAX
#include <windows.h>
#include <intrin.h>

#include <cstdint>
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
const size_t    kClusterSize    = 0x7b6;      // 0x59c46ce - 0x59c3f18
const uintptr_t kGuardStrRva    = 0x7a128c0;  // "instance access requires an active engine entry"
const uintptr_t kLuaNewstateRva = 0x5322f90;
const uintptr_t kLuaResumeRva   = 0x5326330;
const size_t    kGlobalStateSize = 0x6f8;

// Luau 0.665 lua_State (VM/src/lstate.h): CommonHeader is 3 bytes, so
// +0x00 tt, +0x03 status, +0x08 top, +0x10 base, +0x18 global, +0x20 ci,
// +0x28 stack_last, +0x30 stack, +0x38 end_ci, +0x40 base_ci,
// +0x48 stacksize, +0x50 nCcalls, +0x58 gt.
// Layout 2 is the older form with a `next` pointer first: every field +8.
const size_t kHdrBytes = 0x88;
const int kThreadTag = 9;  // LUA_TTHREAD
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
        const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADR>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(Base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        return nt->OptionalHeader.SizeOfImage;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool read_mem(const void* addr, void* out, size_t n) {
    if (!addr || !out || n == 0) return false;
    SIZE_T read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), addr, out, n, &read)) return false;
    return read == n;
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
    if (!read_mem(reinterpret_cast<const void*>(addr), raw, n)) return "unreadable";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        char h[4];
        std::snprintf(h, sizeof(h), "%02x", raw[i]);
        s += h;
        if (i % 16 == 15 && i + 1 < n) s += "\n  bytes=";
        else if (i + 1 < n) s += " ";
    }
    return s;
}

struct Region {
    uintptr_t base = 0;
    size_t size = 0;
    DWORD type = 0;
    DRWORD prot = 0;
    int bucket = 0;  // 0 = private writable heap, 1 = image writable .data
    size_t candidates = 0;
    size_t name_refs = 0;
};

struct Counters {
    size_t total = 0, committed = 0, private_rw = 0, image_rw = 0;
    size_t mapped = 0, readonly = 0, guard = 0, reserved = 0, exec_only = 0, other = 0;
};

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
                Region r;
                r.base = base; r.size = size; r.type = mbi.Type; r.prot = prot;
                if (base >= mb && base < mb + msz) { r.bucket = 1; out.push_back(r); ++c.image_rw; }
                else if (mbi.Type == MEM_PRIVATE) { r.bucket = 0; out.push_back(r); ++c.private_rw; }
                else ++c.other;
            }
        } else {
            ++c.reserved;
        }
        unsigned char* next = reinterpret_cast<unsigned char*>(Base + size);
        if (next <= cur) break;
        cur = next;
    }
    std::sort(out.begin(), out.end(), [](const Region& a, const Region& b) {
        if (a.bucket != b.bucket) return a.bucket < b.bucket;
        return a.size > b.size;
    });
}

// Score bits: 1 tt==thread, 2 status<=6, 4 global readable,
// 8 ci in [base_ci,end_ci), 16 stack/top sane, 32 frealloc in module.
struct LuaProbe {
    int score = 0, conf = 0, layout = 1;
    unsigned char tt = 0xff, status = 0xff;
    uintptr_t g = 0, ci = 0, base_ci = 0, end_ci = 0, stack = 0, top = 0, stack_last = 0;
    bool frealloc_in_module = false, selfref = false, strong = false;
    uintptr_t selfref_off = 0;
};

int bits(int v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

UaProbe probe_layout(uintptr_t cand, int layout, uintptr_t mb, size_t msz) {
    LuaProbe p;
    p.layout = layout;
    const size_t s = (layout == 1) ? 0 : 8;
    unsigned char hdr[kHdrBytes];
    if (!read_mem(reinterpret_cast<const void*>(cand), hdr, sizeof(hdr))) return p;

    p.tt = hdr[s + 0x00];
    p.status = hdr[s + 0x03];
    std::memcpy(&p.top, hdr + s + 0x08, 8);
    std::memcpy(&p.g, hdr + s + 0x18, 8);
    std::memcpy(&p.ci, hdr + s + 0x20, 8);
    std::memcpy(&p.stack_last, hdr + s + 0x28, 8);
    std::memcpy(&p.stack, hdr + s + 0x30, 8);
    std::memcpy(&p.end_ci, hdr + s + 0x38, 8);
    std::memcpy(&p.base_ci, hdr + s + 0x40, 8);
    int32_t stacksize = 0;
    std::memcpy(&stacksize, hdr + s + 0x48, 4);

    if (p.tt == kThreadTag) r.score |= 1;
    if (p.status <= 6) r.score |= 2;

    if (p.g) {
        unsigned char gb[0x20];
        if (read_mem(reinterpret_cast<const void*>(p.g), gb, sizeof(gb))) {
            r.score |= 4;
            uint32_t nuse = 0;
            uintptr_t frealloc = 0;
            std::memcpy(&nuse, gb + 0x08, 4);
            std::memcpy(&frealloc, gb + 0x10, 8);
            if (frealloc >= mb && frealloc < mb + msz && nuse > 0 && nuse < 1000000) {
                r.score |= 32;
                r.frealloc_in_module = true;
            }
        }
    }
    if (p.base_ci && p.end_ci && p.ci >= p.base_ci && p.ci < p.end_ci &&
        (p.base_ci & 7) == 0 && (p.end_ci & 7) == 0 && (p.end_ci - p.base_ci) < 0x100000)
        r.score |= 8;
    if (p.stack && p.stack_last >= p.stack && p.top >= p.stack && p.top <= p.stack_last + 0x100 &&
        stacksize > 0 && stacksize < 1000000 &&
        (p.stack_last - p.stack) <= static_cast<size_t>(stacksize) * 16 + 0x100)
        r.score |= 16;

    bool core = (r.score & 4) && (r.score & 8) && (r.score & 16);
    r.strong = core && (r.tt == kThreadTag);
    if (core && r.g) {
        unsigned char gb[kGlobalStateSize];
        if (read_mem(reinterpret_cast<const void*>(rg)), gb, sizeof(gb))) {
            for (size_t off = 0; off + 8 <= sizeof(gb); off += 8) {
                uintptr_t v = 0;
                std::memcpy(&v, gb + off, 8);
                if (v == cand) { r.selfref = true; r.selfref_off = off; break; }
            }
        }
    }
    if (r.strong || core) {
        r.conf = 40 + 10 * bits(r.score) + (r.selfref ? 20 : 0) + (r.frealloc_in_module ? 5 : 0);
        if (r.conf > 95) r.conf = 95;
    }
    return p;
}

LuaProbe probe_lua_state(uintptr_t cand, uintptr_t mb, size_t msz) {
    LuaProbe a = probe_layout(cand, 1, mb, msz);
    LuaProbe b = probe_layout(cand, 2, mb, msz);
    if (b.conf > a.conf || (b.strong && !a.strong)) return b;
    return a;
}

std::string probe_reason(const LuaProbe& p) {
    if (p.score == 0) return "unreadable";
    std::string s;
    if (!(p.score & 4)) s += "global_state_unreadable ";
    if (!(p.score & 8)) s += "ci_outside_base_ci ";
    if (!(p.score & 16)) s += "stack_top_inconsistent ";
    if (!(p.score & 1)) s += "tt_not_thread(" + hex_u64(p.tt) + ") ";
    if (!(p.score & 2)) s += "status_out_of_range(" + hex_u64(p.status) + ") ";
    if (!(p.score & 32)) s += "frealloc_not_in_module ";
    if (s.empty()) s = "ok";
    return s;
}

const char* kInstanceNames[] = {
    "DataModel", "Players", "Workspace", "Humanoid", "Character", "WalkSpeed",
    "LocalPlayer", "Part", "Model", "Folder", "Camera", "BasePart", "Player",
    "Backpack", "Tool", "Sound", "Lighting", "Teams", "ReplicatedStorage",
    "StarterGui", "StarterPack", "StarterPlayer", "Debris", "RunService",
    "UserInputService", "TweenService", "HttpService", "GuiService", "ScreenGui",
    nullptr
};

bool is_known_name(const std::string& s) {
    if (s.empty()) return false;
    for (int i = 0; kInstanceNames[i]; ++i) if (s == kInstanceNames[i]) return true;
    return false;
}

struct NameRef { uintptr_t loc = 0; target = 0; std::string name; };
struct Anchor { uintptr_t loc = 0; target = 0; const char* near_sym = ""; };

void progress(const std::string& text) {
    const std::wstring dir = vxipc::dar_for_pid(GetCurrentProcessId());
    vxipc::ensure_dir(dir);
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L.diag.progress"), text);
}

}  // namespace

ScanResult scan() {
    ScanResult r;
    HMODULE mod = GetModuleHandle(NULL);
    r.module_base = mod;
    r.module_size = module_size(mod);
    if (!mod || r.module_size == 0) {
        r.reason = "host module not readable";
        r.evidence = "module_base=" + hex_ptr(r.module_base) + "\n";
        return r;
    }

    progress("phase: enumerate regions\n");

    const uintptr_t mb = reinterpret_cast<uintptr_t>[Ù
NÂˆÛÛœİÚ^™Wİ\ŞˆH‹›[Ù[WÜÚ^™NÂˆÛÛœİZ[—İÛ\İ\—Ø˜\ÙHHXˆ
ÈĞÛ\İ\”˜NÂˆÛÛœİZ[—İÛ\İ\—Ù[™HÛ\İ\—Ø˜\ÙH
ÈĞÛ\İ\”Ú^™NÂˆÛÛœİZ[—İİX\™ÜİˆHXˆ
ÈÑİX\™İ”˜NÂˆÛÛœİSÓ‘ÓÓ‘Èİ\İXÚÈHÙ]XÚĞÛİ[

NÂˆÛÛœİSÓ‘ÓÓ‘ÈXY[™HHİ\İXÚÈ
ÈĞYÙ]\ÎÂˆ]]È[YWÛYHÉ—J
HOˆ›ÛÛÈ™]\›ˆÙ]XÚĞÛİ[

HXY[™NÈNÂ‚ˆİ™XİÜ™YÚ[Ûˆ™YÚ[ÛœÎÂˆÛİ[\œÈÎÂˆÛÛXİÜ™YÚ[ÛœÊX‹\Ş‹™YÚ[ÛœËÊNÂ‚ˆÚ^™Wİ]\×Ü™XYHÛÜ™×ØÚXÚÙYHÂˆ›ÛÛ[YYÛİ]H˜[ÙNÂˆİ™XİÜ[œÚYÛ™YÚ\ˆYŠĞÚ[šÊNÂ‚ˆËÈ\ÜÈNˆÚX\[˜ÚÜœÈ
ÛÙHÚ[\œÈ™X\ˆXWÛ™]Üİ]KÛXWÜ™\İ[YH[™ˆËÈÚ[\œÈ[ÈH[œİ[˜ÙK[˜[YHİš[™ÈÛ\İ\ˆÜˆHİX\™İš[™ÊK‚ˆ›ÙÜ™\ÜÊœ\ÙNˆ\ÜÈH[˜ÚÜœ×ˆŠNÂˆİ™XİÜ[˜ÚÜˆ[˜ÚÜœÎÂˆİ™XİÜ˜[YT™Yˆ˜[YWÜ™YœÎÂˆÚ^™WİÛ\İ\—Ü™YœÈHİX\™Ü™YœÈHÂ‚ˆ›Üˆ
Ú^™WİšHHÈšH™YÚ[ÛœËœÚ^™J
H	‰ˆ[YWÛY

NÈ
ÊÜšJHÂˆ™YÚ[Û‰ˆ™ÈH™YÚ[ÛœÖÜšWNÂˆÛÛœİÚ^™WİœŞˆH™ËœÚ^™Hˆ
]HÌ
HÈ
]HÌ
Hˆ™ËœÚ^™NÂˆ›Üˆ
Ú^™WİÙ™ˆHÈÙ™ˆ
ÈHœŞˆ	‰ˆ[YWÛY

NÈÙ™ˆ
ÏHĞÚ[šÊHÂˆÚ^™WİˆH
İ›Z[ŠJĞÚ[šËœŞˆHÙ™ŠH	ˆœİ]X×ØØ\İÚ^™WİŠÊNÂˆYˆ
ˆ
Hœ™XZÎÂˆYˆ
\™XYÛY[J™Z[\œ™]ØØ\İÛÛœİ›ÚY
Š™Ë˜˜\ÙH
ÈÙ™ŠKY‹™]J
KŠJHÛÛ[YNÂˆ]\×Ü™XY
ÏHÂˆ›Üˆ
Ú^™WİHHÈH
ÈHÈH
ÏH
HÂˆZ[—İˆHÂˆİ›Y[XÜJ	‹Y‹™]J
H
ÈK
NÂˆYˆ
]ŠHÛÛ[YNÂˆ
ÊİÛÜ™×ØÚXÚÙYÂˆYˆ
ˆHXˆ
ÈÓX[™]Üİ]T˜HHL	‰ˆˆHXˆ
ÈÓX[™]Üİ]T˜H
ÈL
HÂˆYˆ
[˜ÚÜœËœÚ^™J
HŒ
H[˜ÚÜœËœ\ÚØ˜XÚÊÈ™Ë˜˜\ÙH
ÈÙ™ˆ
ÈK‹›XWÛ™]Üİ]HˆJNÂˆH[ÙHYˆ
ˆHXˆ
ÈÓXT™\İ[YT˜HHL	‰ˆˆHXˆ
ÈÓXT™\İ[YT˜H
ÈL
HÂˆYˆ
[˜ÚÜœËœÚ^™J
HŒ
H[˜ÚÜœËœ\ÚØ˜XÚÊÈ™Ë˜˜\ÙH
ÈÙ™ˆ
ÈK‹›XWÜ™\İ[YHˆJNÂˆH[ÙHYˆ
ˆHÛ\İ\—Ø˜\ÙH	‰ˆˆÛ\İ\—Ù[™
HÂˆ
ÊØÛ\İ\—Ü™YœÎÂˆ™Ë›˜[YWÜ™YœÊÊÎÂˆYˆ
˜[YWÜ™YœËœÚ^™J
H
H˜[YWÜ™YœËœ\ÚØ˜XÚÊÈ™Ë˜˜\ÙH
ÈÙ™ˆ
ÈK‹™XYØÜİ—Ü›Ø™Y
‹ÌŠHJNÂˆH[ÙHYˆ
ˆOHİX\™ÜİŠHÂˆ
ÊÙİX\™Ü™YœÎÂˆBˆBˆBˆB‚ˆËÈ\ÜÈˆXWÔİ]HØ[™Y]\ËˆHÚX\YÈÚXÚÈ™Z™XİÈ[ÜİÚ[\œË‚ˆ›ÙÜ™\ÜÊœ\ÙNˆ\ÜÈˆXWÔİ]WˆŠNÂˆİXİØ[™ÈZ[—İYÈXT›Ø™HÈNÂˆİ™XİÜØ[™ˆØ[™NÂˆİ™XİÜØ[™ˆ™X\—ÛZ\ÜÙ\ÎÂˆÚ^™WİØ[™Y]\×ÜÙY[ˆHÛÜ™ÌˆHÂ‚ˆİ™XİÜİœZ\Z[—İZ[—İˆ˜[™Ù\ÎÂˆ˜[™Ù\Ëœ™\Ù\™J™YÚ[ÛœËœÚ^™J
JNÂˆ›Üˆ
ÛÛœİ™YÚ[Û‰ˆ™Èˆ™YÚ[ÛœÊH˜[™Ù\Ëœ\ÚØ˜XÚÊÈ™Ë˜˜\ÙK™Ë˜˜\ÙH
È™ËœÚ^™HJNÂˆİœÛÜ
˜[™Ù\Ë˜™YÚ[Š
K˜[™Ù\Ë™[™

JNÂˆ]]È[—Ü˜[™Ù\ÈHÉ—JZ[—İŠHOˆ›ÛÛÂˆ]]È]Hİ\\—Ø›İ[™
˜[™Ù\Ë˜™YÚ[Š
K˜[™Ù\Ë™[™

K‹ˆ×JZ[—İ˜[ÛÛœİİœZ\Z[—İZ[—İ‰ˆ™ÊHÈ™]\›ˆ˜[™Ë™š\œİÈJNÂˆYˆ
]OH˜[™Ù\Ë˜™YÚ[Š
JH™]\›ˆ˜[ÙNÂˆKZ]Âˆ™]\›ˆˆH]O™š\œİ	‰ˆˆ]OœÙXÛÛ™ÂˆNÂ‚ˆÛÛœİÚ^™WİÙY[—Øš]ÈHŒÂˆİ™XİÜZ[—İˆÙY[Šİ]X×ØØ\İÚ^™WİŠJHÙY[—Øš]Ë
NÂˆÛÛœİZ[—İÙY[—ÛX\ÚÈH
İ]X×ØØ\İZ[—İŠJHÙY[—Øš]ÊHHNÂˆ]]ÈX\š×ÜÙY[ˆHÉ—JZ[—İŠHOˆ›ÛÛÂˆZ[—İH
ˆˆÊH	ˆÙY[—ÛX\ÚÎÂˆ›Üˆ
[ÈHÈÈÈ
ÊÚÊHÂˆZ[—İİ\ˆHÙY[–Ê
ÈÊH	ˆÙY[—ÛX\Ú×NÂˆYˆ
İ\ˆOHŠH™]\›ˆ˜[ÙNÂˆYˆ
İ\ˆOH
HÈÙY[–Ê
ÈÊH	ˆÙY[—ÛX\Ú×HHÈ™]\›ˆYNÈBˆBˆ™]\›ˆ˜[ÙNÂˆNÂ‚ˆSÓ‘ÓÓ‘È\İÜ›ÙÈHÙ]XÚĞÛİ[

NÂˆ›Üˆ
Ú^™WİšHHÈšH™YÚ[ÛœËœÚ^™J
H	‰ˆ[YWÛY

NÈ
ÊÜšJHÂˆ™YÚ[Û‰ˆ™ÈH™YÚ[ÛœÖÜšWNÂˆÛÛœİÚ^™WİœŞˆH™ËœÚ^™Hˆ
]HÌ
HÈ
]HÌ
Hˆ™ËœÚ^™NÂˆ›Üˆ
Ú^™WİÙ™ˆHÈÙ™ˆ
ÈHœŞˆ	‰ˆ[YWÛY

NÈÙ™ˆ
ÏHĞÚ[šÊHÂˆÚ^™WİˆH
İ›Z[ŠJĞÚ[šËœŞˆHÙ™ŠH	ˆœİ]X×ØØ\İÚ^™WİŠÊNÂˆYˆ
ˆ
Hœ™XZÎÂˆYˆ
\™XYÛY[J™Z[\œ™]ØØ\İÛÛœİ›ÚY
Š™Ë˜˜\ÙH
ÈÙ™ŠKY‹™]J
KŠJHÛÛ[YNÂˆ]\×Ü™XY
ÏHÂˆ›Üˆ
Ú^™WİHHÈH
ÈHÈH
ÏH
HÂˆZ[—İˆHÂˆİ›Y[XÜJ	‹Y‹™]J
H
ÈK
NÂˆYˆ
ˆLSˆˆÑ‘‘‘‘‘‘‘‘‘‘•S
HÛÛ[YNÂˆYˆ
ˆ	ˆÕSS
HÛÛ[YNÂˆ
ÊİÛÜ™ÌÂˆYˆ
Z[—Ü˜[™Ù\ÊŠH[X\š×ÜÙY[ŠŠJHÛÛ[YNÂˆ
ÊØØ[™Y]\×ÜÙY[Âˆ[œÚYÛ™YÚ\ˆYÖÌM—NÂˆYˆ
\™XYÛY[J™Z[\œ™]ØØ\İÛÛœİ›ÚY
ŠŠKYËÚ^™[ÙŠYÊJJHÛÛ[YNÂˆYˆ
YÖÌHOHÕ™XYYÈ	‰ˆYÖÎHOHÕ™XYYÊHÛÛ[YNÂˆXT›Ø™HH›Ø™WÛXWÜİ]J‹X‹\ŞŠNÂˆYˆ
œİ›Û™ÊHÂˆØ[™Ëœ\ÚØ˜XÚÊÈ‹JNÂˆ™Ë˜Ø[™Y]\ÊÊÎÂˆYˆ
Ø[™ËœÚ^™J
HHMŠHÛİÈ\ÜÌ—ÙÛ™NÂˆH[ÙHYˆ

œØÛÜ™H	ˆ
H	‰ˆ

œØÛÜ™H	ˆ
H
œØÛÜ™H	ˆMŠJJHÂˆYˆ
™X\—ÛZ\ÜÙ\ËœÚ^™J
HÌ
H™X\—ÛZ\ÜÙ\Ëœ\ÚØ˜XÚÊÈ‹JNÂˆBˆBˆYˆ
Ù]XÚĞÛİ[

HH\İÜ›ÙÈHÌ
HÂˆ\İÜ›ÙÈHÙ]XÚĞÛİ[

NÂˆÚ\ˆ[™VÌNL—NÂˆİœÛœš[Š[™KÚ^™[ÙŠ[™JKˆœ\ÙNˆ\ÜÈˆXWÔİ]K™XY	KŒYˆP‹	[HÛÜ™Ë	[HØ[™Y]\Ë	[Hİ›Û™×ˆ‹ˆİ]X×ØØ\İİX›OŠ]\×Ü™XY
HÈ
LŒ
ˆLŒ
Kˆİ]X×ØØ\İ[œÚYÛ™YÛ™ÈÛ™ÏŠÛÜ™ÌŠKˆİ]X×ØØ\İ[œÚYÛ™YÛ™ÈÛ™ÏŠØ[™Y]\×ÜÙY[ŠKˆİ]X×ØØ\İ[œÚYÛ™YÛ™ÈÛ™ÏŠØ[™ËœÚ^™J
JJNÂˆ›ÙÜ™\ÜÊ[™JNÂˆBˆBˆBœ\ÜÌ—ÙÛ™N‚ˆYˆ
][YWÛY

JH[YYÛİ]HYNÂ‚ˆİœÛÜ
Ø[™Ë˜™YÚ[Š
KØ[™Ë™[™

K×JÛÛœİØ[™	ˆKÛÛœİØ[™	ˆŠHÈ™]\›ˆKœ˜ÛÛ™ˆˆ‹œ˜ÛÛ™ÈJNÂˆİœÛÜ
™X\—ÛZ\ÜÙ\Ë˜™YÚ[Š
K™X\—ÛZ\ÜÙ\Ë™[™

K×JÛÛœİØ[™	ˆKÛÛœİØ[™	ˆŠHÈ™]\›ˆš]ÊKœ˜ØÛÜ™JHˆš]Ê‹œ˜ÛÜ™JNÈJNÂ‚ˆYˆ
XØ[™Ëš\Ù[\J
JHÂˆ‹›XWÜİ]WØØ[™Y]HH™Z[\œ™]ØØ\İ›ÚY
ŠØ[™ÖÌK˜YŠNÂˆ‹›XWÜİ]WØÛÛ™šY[˜ÙHHØ[™ÖÌKœ˜ÛÛ™ÂˆB‚ˆËÈ\ÜÈÎˆÜ›İ\[œİ[˜ÙK[˜[YH™Y™\™[˜Ù\ÈHÌ‹X]H˜\ÙK‚ˆ›ÙÜ™\ÜÊœ\ÙNˆ\ÜÈÈ[œİ[˜ÙH˜[Y\×ˆŠNÂˆİXİ[œİÈZ[—İ˜\ÙNÈİœİš[™È˜[YNÈÚ^™Wİ˜[YWÛÙ™œÙ]È[]Ë˜[Y\×Û™X\ÈNÂˆİ™XİÜ[œİˆ[œİÎÂˆÚ^™Wİ˜[YYÜ™YœÈHÂˆ›Üˆ
ÛÛœİ˜[YT™Y‰ˆœˆˆ˜[YWÜ™YœÊHÂˆYˆ
Z\×ÚÛ›İÛ—Û˜[YJœ‹›˜[YJJHÛÛ[YNÂˆ›ÛÛ›İ[™H˜[ÙNÂˆ›Üˆ
[œİ	ˆ[œİˆ[œİÊHÂˆYˆ
[œİ˜˜\ÙHOH
œ‹\™Ù]	ˆœİ]X×ØØ\İZ[—İŠÌJJJHÂˆ[œİš]ÊÊÎÂˆ›İ[™HYNÂˆœ™XZÎÂˆBˆBˆYˆ
Y›İ[™
HÂˆ[œİ[œİÂˆ[œİ˜˜\ÙHHœ‹\™Ù]	ˆœİ]X×ØØ\İZ[—İŠÌJNÂˆ[œİ›˜[YHHœ‹›˜[YNÂˆ[œİ›˜[YWÛÙ™œÙ]Hœ‹\™Ù]H[œİ˜˜\ÙNÂˆ[œİš]ÈHNÂˆ[œİ›˜[Y\×Û™X\ˆHÂˆ[œİËœ\ÚØ˜XÚÊ[œİ
NÂˆBˆB‚ˆËÈ\ÜÈˆ™\ÛÛ™HØ[YKÜ^Y\œËÚ[X[›ÚYœ›ÛH[œİ[˜ÙH˜[Y\Ë‚ˆ›ÙÜ™\ÜÊœ\ÙNˆ\ÜÈØ[YWÜ—ˆŠNÂ‚ˆËÈ\ÜÈNˆXHHÛØ˜[Ë‚ˆ›ÙÜ™\ÜÊœ\ÙNˆ\ÜÈHÛØ˜[×ˆŠNÂ‚ˆËÈš[˜[ˆZ[ØØ[”™\İ[‚ˆ‹›XWÜİ]WØØ[™Y]HH™Z[\œ™]ØØ\İ›ÚY
ŠØ[™Ë™[\J
HÈ[ˆˆØ[™ÖÌK˜YŠNÂˆ‹›XWÜİ]WØÛÛ™šY[˜ÙHHØ[™Ë™[\J
HÈˆØ[™ÖÌKœ˜ÛÛ™Âˆ‹œ™X\ÛÛˆHØ[™Ë™[\J
HÈ››ÈØ[™Y]Hˆˆ›ÚÈÂˆ‹™]šY[˜ÙHHˆÂ‚ˆ™]\›ˆÂŸB‚‹ËÈ[\H]™HXHİ]H
™YÚ\İKÛØ˜[Ëİš[™ÈX›KİX\™[˜İ[ÛŠK‚œİœİš[™È[\ÛXJ
HÈ™]\›ˆİœİš[™Ê
NÈB‚‹ËÈ›Ü›X]HØØ[ˆ™\İ[\ÈHXYÛ›ÜİXÈÙË‚œİœİš[™È›Ü›X]ÙXYÊÛÛœİØØ[”™\İ[	ˆ‹[œÚYÛ™YÛ™ÈY
HÈ™]\›ˆİœİš[™Ê
NÈB‚‹ËÈÜš]HHXYÛ›ÜİXÈÙÈÈ\—XYË
ÛX\š[™È]š\œİ
K‚›ÚYÜš]WÙYÊÛÛœİİÜİš[™Éˆ\‹ÛÛœİØØ[”™\İ[	ˆ‹[œÚYÛ™YÛ™ÈY
HÈB‚‹ËÈ™]\›œÈYHYˆ\—XYËšYÙÙ\ˆ^\İÈ
[™[]\È]
K‚˜›ÛÛÛÛœİ[YWÙXY×İšYÙÙ\ŠÛÛœİİÜİš[™Éˆ\ŠHÈ™]\›ˆ˜[ÙNÈB‚‹ËÈ™]\›œÈYHYˆ\—[\ÛXKšYÙÙ\ˆ^\İÈ
[™[]\È]
K‚˜›ÛÛÛÛœİ[YWÙ[\ÛXWİšYÙÙ\ŠÛÛœİİÜİš[™Éˆ\ŠHÈ™]\›ˆ˜[ÙNÈB‚‹ËÈ™]\›œÈYHYˆ\—[\ÚÛÚËšYÙÙ\ˆ^\İÈ
[™[]\È]
K‚˜›ÛÛÛÛœİ[YWÙ[\ÚÛÚ×İšYÙÙ\ŠÛÛœİİÜİš[™Éˆ\ŠHÈ™]\›ˆ˜[ÙNÈB‚‹ËÈÛÚÈH[œİ[˜ÙKXXØÙ\ÜÈİX\™][Ù[WØ˜\ÙH
ÈŒÌŒMŒˆ™]\›œÈYHÛˆİXØÙ\ÜË‚˜›ÛÛ[œİ[Ú[œİ[˜ÙWÚÛÚÊZ[—İ[Ù[WØ˜\ÙJHÈËÈXÙZÛ\ˆ›ÜˆÛÛ\]œ™]\›ˆYNÂŸB˜›ÛÛ[š[œİ[Ú[œİ[˜ÙWÚÛÚÊ
HÈ™]\›ˆYNÈB˜›ÛÛ[œİ[˜ÙWÚÛÚ×Ú[œİ[Y

HÈ™]\›ˆ˜[ÙNÈB›ÚYÙ]Ú[œİ[˜ÙWÚÛÚ×Ù[˜X›Y
›ÛÛÛŠHÈB˜›ÛÛ[œİ[˜ÙWÚÛÚ×Ù[˜X›Y

HÈ™]\›ˆ˜[ÙNÈB‹ËÈÜš]HHÛÚÈY™™\ˆY™\ÜÈY]Y]HÈ\—ÛÚ×ÛY]KÛÈ–[ˆØ[ˆ™XY]‚›ÚYX›\ÚÚÛÚ×ÛY]JÛÛœİİÜİš[™Éˆ\ŠHÈB‚‹ËÈ›Ü›X]HØ\\™YÛÚÈ[šY\È
Ûİ[È\ˆ\HÛÙH
È\ÈŒ[šY\ÊK‚œİœİš[™È[\ÚÛÚÊ
HÈ™]\›ˆİœİš[™Ê
NÈB‹ËÈÛÛœİ[YH\—ÛÚË™[˜X›HÈÛÚË™\ØX›HšYÙÙ\œËˆ™]\›œÈHYˆ[˜X›YLHYˆ\ØX›YYˆ›Û™K‚š[ÛÛœİ[YWÚÛÚ×İÙÙÛJÛÛœİİÜİš[™Éˆ\ŠHÈ™]\›ˆÈB‹ËÈØØ[ˆH[Ù[H›Üˆ™Y™\™[˜Ù\ÈÈHİX\™[\X›H
•HMLM
K‚œİœİš[™ÈØØ[—Ú[\İX›WŞ™YœÊZ[—İ[Ù[WØ˜\ÙKÚ^™Wİ[Ù[WÜÚ^™JHÈ™]\›ˆİœİš[™Ê
NÈB‚ŸHËÈ˜[Y\ÜXÙH