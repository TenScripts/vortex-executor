#include "vx_players.h"
#include <windows.h>
#include <cstring>
#include <vector>
#include <cstdio>
#include <string>

namespace vxb {
namespace {
bool rpm(uintptr_t addr, void* buf, size_t n) {
    if (!addr || !buf || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, n, &got) && got == n;
}
size_t module_size(HMODULE mod) {
    if (!mod) return 0;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(reinterpret_cast<uintptr_t>(mod) + dos->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}
}

bool read_class_record(uintptr_t module_base, uintptr_t rva, ClassRecordInfo* out) {
    if (!out) return false;
    *out = ClassRecordInfo{};
    out->rva = rva;
    uintptr_t addr = module_base + rva;
    uint64_t np = 0, nl = 0;
    if (!rpm(addr, &np, 8) || !rpm(addr + 8, &nl, 8)) return false;
    out->name_ptr = np;
    out->name_len = nl;
    uint64_t mc = 0, pc = 0, dep = 0;
    rpm(addr + 0x28, &mc, 8);
    rpm(addr + 0x38, &pc, 8);
    rpm(addr + 0x48, &dep, 8);
    out->member_count = mc;
    out->property_count = pc;
    out->depth = dep;
    if (np && nl > 0 && nl <= 256) {
        std::vector<uint8_t> b(static_cast<size_t>(nl));
        if (rpm(np, b.data(), b.size())) {
            bool printable = true;
            for (size_t i = 0; i < b.size(); ++i) if (b[i] < 0x20 || b[i] > 0x7e) { printable = false; break; }
            if (printable) out->name.assign(reinterpret_cast<const char*>(b.data()), b.size());
        }
    }
    return true;
}

std::vector<ClassRecordInfo> find_class_candidates(uintptr_t module_base, const char* expected_name) {
    std::vector<ClassRecordInfo> out;
    if (!expected_name) return out;
    size_t msz = module_size(reinterpret_cast<HMODULE>(module_base));
    size_t elen = std::strlen(expected_name);
    for (uintptr_t off = 0; off + 0xb8 <= msz; off += 8) {
        ClassRecordInfo info;
        if (!read_class_record(module_base, off, &info)) continue;
        if (info.name_len != elen) continue;
        if (info.name != expected_name) continue;
        out.push_back(info);
        if (out.size() >= 200) break;
    }
    return out;
}

bool discover_player_rvas(uintptr_t* player_rva, uintptr_t* humanoid_rva) {
    if (!player_rva || !humanoid_rva) return false;
    *player_rva = 0; *humanoid_rva = 0;
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    auto pick = [](const std::vector<ClassRecordInfo>& cands) -> uintptr_t {
        for (const auto& c : cands) if (c.member_count > 0 && c.property_count > 0) return c.rva;
        if (!cands.empty()) return cands[0].rva;
        return 0;
    };
    auto pcands = find_class_candidates(mb, "Player");
    auto hcands = find_class_candidates(mb, "Humanoid");
    *player_rva = pick(pcands);
    *humanoid_rva = pick(hcands);
    return (*player_rva != 0 || *humanoid_rva != 0);
}

bool dump_player_records() {
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    uintptr_t mb = reinterpret_cast<uintptr_t>(mod);
    uintptr_t pr = 0, hr = 0;
    if (!discover_player_rvas(&pr, &hr)) return false;
    if (!pr || !hr) return false;
    ClassRecordInfo pi, hi;
    if (!read_class_record(mb, pr, &pi)) return false;
    if (!read_class_record(mb, hr, &hi)) return false;
    if (pi.name != "Player") return false;
    if (hi.name != "Humanoid") return false;
    return true;
}
}
