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

std::string dump_players(const std::wstring& dir) {
    (void)dir;
    std::string out;
    char b[512];
    uintptr_t pr = 0, hr = 0;
    bool found = discover_player_rvas(&pr, &hr);
    uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    std::snprintf(b, sizeof(b), "discover_ok=%d player_rva=0x%llx humanoid_rva=0x%llx module_base=0x%llx\n",
                  found ? 1 : 0, (unsigned long long)pr, (unsigned long long)hr, (unsigned long long)mb);
    out += b;
    {
        struct Rec { const char* name; uintptr_t rva; };
        Rec recs[2] = { {"Player", pr}, {"Humanoid", hr} };
        for (int i = 0; i < 2; ++i) {
            if (!recs[i].rva) continue;
            uint8_t rec[0xb8];
            bool rok = rpm(mb + recs[i].rva, rec, sizeof(rec));
            uint64_t nameptr = 0, namelen = 0, member_count = 0, property_count = 0, depth = 0;
            if (rok) {
                std::memcpy(&nameptr, rec, 8);
                std::memcpy(&namelen, rec + 8, 8);
                std::memcpy(&member_count, rec + 0x28, 8);
                std::memcpy(&property_count, rec + 0x38, 8);
                std::memcpy(&depth, rec + 0x48, 8);
            }
            std::string rname;
            if (rok && nameptr && namelen >= 1 && namelen <= 64) {
                std::vector<uint8_t> nb(static_cast<size_t>(namelen));
                if (rpm(nameptr, nb.data(), nb.size())) {
                    bool ok = true;
                    for (size_t j = 0; j < nb.size(); ++j) if (nb[j] < 0x20 || nb[j] > 0x7e) { ok = false; break; }
                    if (ok) rname.assign(reinterpret_cast<const char*>(nb.data()), nb.size());
                }
            }
            std::snprintf(b, sizeof(b), "record %s rva=0x%llx nameptr=0x%llx namelen=%llu member_count=%llu property_count=%llu depth=%llu name=\"%s\"\n",
                          recs[i].name, (unsigned long long)recs[i].rva, (unsigned long long)nameptr,
                          (unsigned long long)namelen, (unsigned long long)member_count,
                          (unsigned long long)property_count, (unsigned long long)depth, rname.c_str());
            out += b;
        }
    }
    if (!pr && !hr) { out += "no_player_or_humanoid_class_records\n"; return out; }
    std::vector<PlayerHit> hits = scan_player_instances(pr, hr);
    std::snprintf(b, sizeof(b), "hits=%d\n", (int)hits.size());
    out += b;
    for (const auto& h : hits) {
        uintptr_t hit_addr = h.instance ? h.instance + 0x98 : 0;
        std::snprintf(b, sizeof(b), "hit_addr=0x%llx %s instance=0x%llx cls=0x%llx name=%s\n",
                      (unsigned long long)hit_addr, h.clsname.c_str(), (unsigned long long)h.instance,
                      (unsigned long long)h.cls, h.name.c_str());
        out += b;
        std::vector<uint8_t> buf(0x1000);
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(h.instance), buf.data(), buf.size(), &got) && got >= 0x1000) {
            out += "  floats 0.5..500:\n";
            int n = 0;
            for (size_t off = 0; off + 4 <= buf.size() && n < 200; off += 4) {
                float f = 0.0f;
                std::memcpy(&f, buf.data() + off, 4);
                if (f >= 0.5f && f <= 500.0f && !std::isnan(f) && !std::isinf(f)) {
                    std::snprintf(b, sizeof(b), "    0x%04llx = %g\n", (unsigned long long)off, (double)f);
                    out += b; ++n;
                }
            }
            if (n == 0) out += "    (none)\n";
        } else {
            out += "  (instance memory not readable)\n";
        }
    }
    // slot scan for histogram
    std::vector<uintptr_t> slots[2];
    {
        uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
        const uint64_t kCap = 2600000000ULL;
        uint64_t scanned = 0;
        uintptr_t targets[2] = { mb + pr, mb + hr };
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
                                if (v == targets[ti].va && slots[ti].size() < 500) slots[ti].push_back(base + off + i);
                            }
                        }
                        scanned += n;
                    }
                    off += n;
                }
            }
            addr = base + rsz;
        }
    }
    for (int ti = 0; ti < 2; ++ti) {
        const char* nm = (ti==0)?"Player":"Humanoid";
        std::snprintf(b, sizeof(b), "histogram %s (slots=%d):\n", nm, (int)slots[ti].size()); out += b;
        std::vector<int> cnt(0x400/8 + 1, 0);
        for (size_t s = 0; s < slots[ti].size(); ++s) {
            for (int oi = 0; oi <= 0x400; oi += 8) {
                uintptr_t inst = (slots[ti][s] >= (size_t)oi) ? (slots[ti][s] - oi) : 0;
                if (!inst) continue;
                std::string t;
                if (read_str(inst, &t)) cnt[oi/8]++;
            }
        }
        for (int oi = 0; oi <= 0x400; oi += 8) {
            if (cnt[oi/8] > 0) {
                std::snprintf(b, sizeof(b), "  off=0x%03x hits=%d\n", oi, cnt[oi/8]); out += b;
            }
        }
    }
    // top3 offsets
    for (int ti = 0; ti < 2; ++ti) {
        const char* nm = (ti==0)?"Player":"Humanoid";
        std::vector<int> cnt(0x400/8 + 1, 0);
        for (size_t s = 0; s < slots[ti].size(); ++s) {
            for (int oi = 0; oi <= 0x400; oi += 8) {
                uintptr_t inst = (slots[ti][s] >= (size_t)oi) ? (slots[ti][s] - oi) : 0;
                if (!inst) continue;
                std::string t;
                if (read_str(inst, &t)) cnt[oi/8]++;
            }
        }
        std::vector<std::pair<int,int>> v;
        for (int oi = 0; oi <= 0x400; oi += 8) v.push_back({cnt[oi/8], oi});
        std::sort(v.rbegin(), v.rend());
        std::snprintf(b, sizeof(b), "top3 %s:\n", nm); out += b;
        for (int k = 0; k < 3 && k < (int)v.size(); ++k) {
            if (v[k].first == 0) break;
            int off = v[k].second;
            uintptr_t ex = 0;
            for (size_t s = 0; s < slots[ti].size(); ++s) {
                uintptr_t inst = (slots[ti][s] >= (size_t)off) ? (slots[ti][s] - off) : 0;
                if (!inst) continue;
                std::string t;
                if (read_str(inst, &t)) { ex = inst; break; }
            }
            std::string nmstr;
            if (ex) read_str(ex, &nmstr);
            std::snprintf(b, sizeof(b), "  off=0x%03x count=%d example_inst=0x%llx name=\"%s\" (len=%d)\n",
                          off, v[k].first, (unsigned long long)ex, nmstr.c_str(), (int)nmstr.size()); out += b;
        }
    }
    // humanoid string locations
    out += "humanoid_string_locations:\n";
    {
        const char* needle = "Humanoid";
        size_t nlen = 8;
        std::vector<uintptr_t> locs;
        uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
        const uint64_t kCap = 2600000000ULL;
        uint64_t scanned = 0;
        while (addr < 0x7ffffffff000ULL && VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) && locs.size() < 50) {
            uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress); size_t rsz = mbi.RegionSize;
            if (base + rsz < base) break;
            bool ok = mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED) &&
                      (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY)) &&
                      !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
            if (ok) {
                std::vector<uint8_t> buf(1 << 20); size_t off = 0;
                while (off < rsz && scanned < kCap && locs.size() < 50) {
                    size_t n = std::min<size_t>(1 << 20, rsz - off);
                    if (n < nlen) break;
                    if (rpm(base + off, buf.data(), n)) {
                        for (size_t i = 0; i + nlen <= n; ++i) {
                            if (std::memcmp(buf.data() + i, needle, nlen) == 0) {
                                locs.push_back(base + off + i);
                                if (locs.size() >= 50) break;
                            }
                        }
                        scanned += n;
                    }
                    off += n;
                }
            }
            addr = base + rsz;
        }
        for (auto l : locs) {
            std::snprintf(b, sizeof(b), "  0x%llx\n", (unsigned long long)l); out += b;
        }
        if (locs.empty()) out += "  (none)\n";
    }
    // humanoid candidates
    out += "humanoid_candidates:\n";
    {
        int printed = 0;
        for (size_t s = 0; s < slots[1].size() && printed < 10; ++s) {
            uintptr_t inst = (slots[1][s] >= 0x98) ? (slots[1][s] - 0x98) : 0;
            if (!inst) continue;
            std::vector<uint8_t> buf(0x1000);
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(inst), buf.data(), buf.size(), &got) || got < 0x1000) continue;
            std::string floats;
            int n = 0;
            for (size_t off = 0; off + 4 <= buf.size() && n < 40; off += 4) {
                float f = 0.0f; std::memcpy(&f, buf.data() + off, 4);
                if (f >= 0.5f && f <= 500.0f && !std::isnan(f) && !std::isinf(f)) {
                    std::snprintf(b, sizeof(b), "    0x%04llx=%g\n", (unsigned long long)off, (double)f);
                    floats += b; ++n;
                }
            }
            if (n == 0) continue;
            std::string nmstr; read_str(inst, &nmstr);
            std::snprintf(b, sizeof(b), "  slot=0x%llx inst=0x%llx name=\"%s\" floats:\n", (unsigned long long)slots[1][s], (unsigned long long)inst, nmstr.c_str()); out += b;
            out += floats;
            ++printed;
        }
        if (printed == 0) out += "  (none)\n";
    }
    return out;
}
}
