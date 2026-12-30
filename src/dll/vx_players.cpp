#include "vx_players.h"
#include <windows.h>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cstdio>

namespace vxb {
namespace {
bool rpm(uintptr_t addr, void* buf, size_t n) {
    if (!addr || !buf || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, n, &got) && got == n;
}
bool read_str(uintptr_t base, std::string* text) {
    uint64_t p = 0, l = 0;
    if (!rpm(base, &p, 8) || !rpm(base + 8, &l, 8)) return false;
    if (!p || p < 0x10000 || l == 0 || l > 256) return false;
    std::vector<uint8_t> b(static_cast<size_t>(l));
    if (!rpm(p, b.data(), b.size())) return false;
    for (size_t i = 0; i < b.size(); ++i) if (b[i] < 0x20 || b[i] > 0x7e) return false;
    text->assign(reinterpret_cast<const char*>(b.data()), b.size());
    return true;
}
}

bool discover_player_rvas(uintptr_t* player_rva, uintptr_t* humanoid_rva) {
    if (!player_rva || !humanoid_rva) return false;
    *player_rva = 0; *humanoid_rva = 0;
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    size_t msz = 0;
    {
        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(mb + dos->e_lfanew);
        msz = nt->OptionalHeader.SizeOfImage;
    }
    for (uintptr_t off = 0; off + 0xb8 <= msz; off += 8) {
        uintptr_t loc = mb + off;
        uint64_t p = 0, l = 0;
        if (!rpm(loc, &p, 8) || !rpm(loc + 8, &l, 8)) continue;
        if (p < 0x10000 || l == 0 || l > 32) continue;
        char namebuf[32] = {0};
        if (!rpm(p, namebuf, static_cast<size_t>(l))) continue;
        bool isPlayer = (l == 6 && std::memcmp(namebuf, "Player", 6) == 0);
        bool isHumanoid = (l == 8 && std::memcmp(namebuf, "Humanoid", 8) == 0);
        if (!isPlayer && !isHumanoid) continue;
        std::vector<uint8_t> probe(0xb8);
        if (!rpm(loc, probe.data(), probe.size())) continue;
        uintptr_t rva = off;
        if (isPlayer && *player_rva == 0) *player_rva = rva;
        if (isHumanoid && *humanoid_rva == 0) *humanoid_rva = rva;
        if (*player_rva && *humanoid_rva) return true;
    }
    return (*player_rva != 0 || *humanoid_rva != 0);
}

std::vector<PlayerHit> scan_player_instances(uintptr_t player_rva, uintptr_t humanoid_rva) {
    std::vector<PlayerHit> out;
    uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    struct Target { const char* name; uintptr_t va; };
    Target targets[2] = { {"Player", mb + player_rva}, {"Humanoid", mb + humanoid_rva} };
    std::vector<std::pair<uintptr_t,int>> hits;
    uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
    const uint64_t kCap = 2600000000ULL;
    uint64_t scanned = 0;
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
                if (rpm(base + off, buf.data(), n)) {
                    for (size_t i = 0; i + 8 <= n; i += 8) {
                        uint64_t v = 0; std::memcpy(&v, buf.data() + i, 8);
                        for (int ti = 0; ti < 2; ++ti) {
                            if (v == targets[ti].va) {
                                if (hits.size() < 5000) hits.push_back({base + off + i, ti});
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
    for (const auto& h : hits) {
        if (out.size() >= 32) break;
        PlayerHit ph;
        uint64_t cls = 0;
        rpm(h.first, &cls, 8);
        ph.cls = cls;
        uintptr_t inst = 0;
        {
            std::string t;
            uintptr_t cand = (h.first >= 0x98) ? (h.first - 0x98) : 0;
            if (cand && read_str(cand, &t)) { inst = cand; }
            else {
                for (int off = 0x80; off <= 0xb0; off += 8) {
                    if (off == 0x98) continue;
                    uintptr_t c2 = (h.first >= (size_t)off) ? (h.first - off) : 0;
                    std::string t2;
                    if (c2 && read_str(c2, &t2)) { inst = c2; break; }
                }
            }
            if (!inst) inst = (h.first >= 0x98) ? (h.first - 0x98) : 0;
        }
        ph.instance = inst;
        if (inst) read_str(inst, &ph.name);
        ph.clsname = targets[h.second].name;
        out.push_back(ph);
    }
    std::vector<PlayerHit> deduped;
    std::vector<uintptr_t> seen;
    for (const auto& ph : out) {
        bool dup = false;
        for (auto s : seen) if (s == ph.instance) { dup = true; break; }
        if (dup) continue;
        seen.push_back(ph.instance);
        deduped.push_back(ph);
        if (deduped.size() >= 16) break;
    }
    return deduped;
}
}
