#include "vx_players.h"
#include <windows.h>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <string>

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

std::vector<PlayerHit> scan_player_instances(uintptr_t player_rva, uintptr_t humanoid_rva,
                                            int* raw_hits, int* name_passed,
                                            std::vector<uintptr_t>* raw_hit_addrs) {
    if (raw_hits) *raw_hits = 0;
    if (name_passed) *name_passed = 0;
    if (raw_hit_addrs) raw_hit_addrs->clear();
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
    if (raw_hits) *raw_hits = static_cast<int>(hits.size());
    if (raw_hit_addrs) {
        for (const auto& h : hits) raw_hit_addrs->push_back(h.first);
    }

    const int offsets[] = {0x98, 0x80, 0x88, 0x90, 0xa0, 0xa8, 0xb0, 0xb8};
    for (const auto& h : hits) {
        if (out.size() >= 16) break;
        int chosen_off = 0;
        uintptr_t inst = 0;
        bool kept = false;
        for (int off : offsets) {
            if (h.first < (size_t)off) continue;
            uintptr_t cand = h.first - (size_t)off;
            std::string t;
            if (cand && read_str(cand, &t)) { inst = cand; chosen_off = off; kept = true; break; }
        }
        if (!kept) continue;
        if (name_passed) ++(*name_passed);
        PlayerHit ph;
        ph.instance = inst;
        ph.cls = targets[h.second].va;
        if (inst) read_str(inst, &ph.name);
        ph.clsname = targets[h.second].name;
        ph.slot_offset = chosen_off;
        bool dup = false;
        for (const auto& e : out) if (e.instance == ph.instance) { dup = true; break; }
        if (dup) continue;
        out.push_back(ph);
    }
    return out;
}
}
