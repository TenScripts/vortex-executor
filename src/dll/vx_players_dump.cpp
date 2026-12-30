#include "vx_players.h"
#include <windows.h>
#include <cstring>
#include <vector>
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

    struct Rec { const char* name; uintptr_t rva; };
    Rec recs[2] = { {"Player", pr}, {"Humanoid", hr} };
    for (int i = 0; i < 2; ++i) {
        if (recs[i].rva == 0) {
            std::snprintf(b, sizeof(b), "record %s: (none)\n", recs[i].name);
            out += b;
            continue;
        }
        ClassRecordInfo info;
        bool ok = read_class_record(mb, recs[i].rva, &info);
        std::snprintf(b, sizeof(b), "record %s @0x%llx: read_ok=%d nameptr=0x%llx namelen=%llu member_count=%llu property_count=%llu depth=%llu name=\"%s\" reads_back=%d\n",
                      recs[i].name, (unsigned long long)recs[i].rva, ok ? 1 : 0,
                      (unsigned long long)info.name_ptr, (unsigned long long)info.name_len,
                      (unsigned long long)info.member_count, (unsigned long long)info.property_count,
                      (unsigned long long)info.depth, info.name.c_str(),
                      (info.name == recs[i].name) ? 1 : 0);
        out += b;
        if (info.name != recs[i].name) {
            auto cands = find_class_candidates(mb, recs[i].name);
            out += std::string("  candidates ") + recs[i].name + " (member_count>0 and property_count>0):\n";
            int n = 0;
            for (const auto& c : cands) {
                if (c.member_count == 0 || c.property_count == 0) continue;
                std::snprintf(b, sizeof(b), "    rva=0x%llx member_count=%llu property_count=%llu depth=%llu name=\"%s\"\n",
                              (unsigned long long)c.rva, (unsigned long long)c.member_count,
                              (unsigned long long)c.property_count, (unsigned long long)c.depth, c.name.c_str());
                out += b;
                ++n;
            }
            if (n == 0) out += "    (none)\n";
        }
    }

    (void)dump_player_records();
    if (!pr && !hr) { out += "no_player_or_humanoid_class_records\n"; return out; }

    int raw_hits = 0, name_passed = 0;
    std::vector<PlayerHit> hits = scan_player_instances(pr, hr, &raw_hits, &name_passed);
    std::snprintf(b, sizeof(b), "raw_hits=%d name_passed=%d hits=%d\n", raw_hits, name_passed, (int)hits.size());
    out += b;
    for (const auto& h : hits) {
        std::snprintf(b, sizeof(b), "%s instance=0x%llx cls=0x%llx name=%s slot=0x%x\n",
                      h.clsname.c_str(), (unsigned long long)h.instance,
                      (unsigned long long)h.cls, h.name.c_str(), h.slot_offset);
        out += b;
        if (h.clsname != "Humanoid") continue;
        std::vector<uint8_t> buf(0x1000);
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(h.instance), buf.data(), buf.size(), &got) && got >= 0x1000) {
            out += "  floats 0.5..500:\n";
            int n = 0;
            for (size_t off = 0; off + 4 <= buf.size() && n < 500; off += 4) {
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
    return out;
}
}
