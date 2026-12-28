#include "vx_patterns.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace vxp {
namespace {

const PatternSpec kPatterns[] = {
    {"lua_newstate", "function", 0x5322f90u, "55 57 56 53 48 83 EC 28 41 B9 50 02 02 00 45 31 C0 48 89 D6 48 89 CF 31 D2 48 89 F1 FF D7 48 89 C3 48 85 C0 0F 84 ?? ?? ?? ??",
     "lua_newstate allocator wrapper; prologue and 0x20250 allocation size. Wildcard bytes are the short-jump displacement."},
    {"lua_resume", "function", 0x5326330u, "56 53 48 83 EC 38 0F B6 41 03 48 89 CB 3C 06 0F 84 ?? ?? ?? ?? 3C 01 74 ?? 84 C0 75 0A 48 8B 41 40 48 39 41 20 74 ??",
     "lua_resume entry. Checks lua_State::status at +3 and ci/base_ci at +0x20/+0x40; wildcard bytes are branch displacements."},
    {"lua_resume_helper_a", "function", 0x53260c0u, "56 53 48 83 EC 38 0F B6 41 03 48 89 CB 4D 63 C8 3C 01 0F 84 ?? ?? ?? ?? 3C 06 0F 84 ?? ?? ?? ?? 84 C0 75 0A 48 8B 41 40 48 39 41 20 74 ??",
     "lua_resume helper A (three-argument path). Longer than a bare prologue so it cannot collide with lua_resume."},
    {"lua_resume_helper_b", "function", 0x53265d0u, "57 56 53 48 83 EC 30 0F B6 41 03 48 89 CB 4C 89 CE 3C 01 0F 84 ?? ?? ?? ?? 3C 06 0F 84 ?? ?? ?? ?? 84 C0 75 0A 48 8B 41 40 48 39 41 20 74 ??",
     "lua_resume helper B (four-argument variant). Longer than a bare prologue so it cannot collide with lua_resume."},
    {"instance_access_error", "string", 0x7a128c0u, "69 6E 73 74 61 6E 63 65 20 61 63 63 65 73 73 20 72 65 71 75 69 72 65 73 20 61 6E 20 61 63 74 69 76 65 20 65 6E 67 69 6E 65 20 65 6E 74 72 79",
     "Instance binding error string; guard result when InstanceWorld.active_entry is null."},
    {"instance_access_xref", "xref", 0x2321634u, "48 8D 05 ?? ?? ?? ?? 41 B8 2F 00 00 00 E9 ?? ?? ?? ??",
     "Code reference to the instance access error string: lea rax,[rip+disp]; mov r8d,47; jmp rel32. Wildcards are the rel32 displacement and the tail jump."},
    {"missing_thread_metadata", "string", 0x5b5d988u, "6D 69 73 73 69 6E 67 20 74 68 72 65 61 64 20 6D 65 74 61 64 61 74 61",
     "Engine script-runner error string for a lua_State with null thread metadata at +0x78."},
    {"instance_plugin_missing", "string", 0x7a128a0u, "69 6E 73 74 61 6E 63 65 20 70 6C 75 67 69 6E 20 69 73 20 6E 6F 74 20 69 6E 73 74 61 6C 6C 65 64",
     "Instance error string for a missing instance plugin."},
    {"instance_world_dropped", "string", 0x7a12911u, "74 68 65 20 69 6E 73 74 61 6E 63 65 20 77 6F 72 6C 64 20 68 61 73 20 62 65 65 6E 20 64 72 6F 70 70 65 64",
     "Instance error string for a dropped InstanceWorld (alive byte at +0x2a9 != 1)."},
    {"name_datamodel", "name", 0x59c4280u, "44 61 74 61 4D 6F 64 65 6C 47 75 69 53 65 72 76 69 63 65 54 65 61 6D 4D 61 72 6B 65 74 70 6C 61 63 65 53 65 72 76 69 63 65 4A 6F 69 6E 74 49 6E",
     "ClassName blob anchor for DataModel, with neighbouring class names (GuiService, Team, MarketplaceService) as context."},
    {"name_workspace", "name", 0x59c4400u, "57 6F 72 6B 73 70 61 63 65 42 6C 6F 6F 6D 45 66 66 65 63 74 4C 69 67 68 74 42 6F 64 79 41 6E 67 75 6C 61 72 56 65 6C 6F 63 69 74 79 48 75 6D 61",
     "ClassName blob anchor for Workspace, with neighbouring names (BloomEffect, LightBody, AngularVelocity, Humanoid) as context."},
    {"name_players", "name", 0x59c4504u, "50 6C 61 79 65 72 73 50 6F 73 74 45 66 66 65 63 74 42 69 6E 64 61 62 6C 65 45 76 65 6E 74 50 6C 61 79 65 72 4D 6F 75 73 65 4D 6F 75 73 65 53 74",
     "ClassName blob anchor for Players, with neighbouring names (PostEffect, BindableEvent, PlayerMouse) as context."},
    {"name_humanoid", "name", 0x59c4048u, "48 75 6D 61 6E 6F 69 64 41 74 6D 6F 73 70 68 65 72 65 50 61 72 74 53 74 61 72 74 65 72 50 6C 61 79 65 72 53 63 72 69 70 74 73 53 6F 75 6E 64 53",
     "ClassName blob anchor for Humanoid, with neighbouring names (Atmosphere, Part, StarterPlayerScripts) as context."},
    {"name_character", "name", 0x59e0162u, "43 68 61 72 61 63 74 65 72 57 61 6C 6B 53 70 65 65 64 43 68 61 72 61 63 74 65 72 4A 75 6D 70 50 6F 77 65 72 4E 61 6D 65 44 69 73 70 6C 61 79 44",
     "Property-name blob anchor for Character, next to WalkSpeed and CharacterJumpPower."},
    {"name_walkspeed", "name", 0x59ec723u, "57 61 6C 6B 53 70 65 65 64 4A 75 6D 70 50 6F 77 65 72 4A 75 6D 70 48 65 69 67 68 74 48 69 70 48 65 69 67 68 74 41 75 74 6F 52 6F 74 61 74 65 42",
     "Humanoid property-name blob anchor for WalkSpeed, next to JumpPower, JumpHeight and HipHeight."},
    {"name_localplayer", "name", 0x59ec856u, "4C 6F 63 61 6C 50 6C 61 79 65 72 52 65 73 70 61 77 6E 54 69 6D 65 43 68 61 72 61 63 74 65 72 41 75 74 6F 4C 6F 61 64 73",
     "Player property-name blob anchor for LocalPlayer, next to RespawnTime and CharacterAutoLoads."},
};

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_pattern(const char* text, std::vector<int>& out) {
    out.clear();
    if (!text) return false;
    const char* p = text;
    while (*p) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        const char* start = p;
        while (*p && !std::isspace(static_cast<unsigned char>(*p))) ++p;
        std::size_t len = static_cast<std::size_t>(p - start);
        if (len == 2 && start[0] == '?' && start[1] == '?') {
            out.push_back(-1);
            continue;
        }
        if (len != 2) return false;
        int hi = hex_nibble(start[0]);
        int lo = hex_nibble(start[1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(hi * 16 + lo);
    }
    return !out.empty();
}

std::string hex_rva(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

}  // namespace

const std::vector<PatternSpec>& table() {
    static const std::vector<PatternSpec> kTable(std::begin(kPatterns), std::end(kPatterns));
    return kTable;
}

const char* status_name(MatchStatus status) {
    switch (status) {
        case MatchStatus::Unique: return "OK";
        case MatchStatus::Ambiguous: return "AMBIG";
        case MatchStatus::Miss: default: return "MISS";
    }
}

ScanReport scan(const void* base, std::size_t size) {
    return scan(base, size, table());
}

ScanReport scan(const void* base, std::size_t size, const std::vector<PatternSpec>& specs) {
    ScanReport report;
    report.bytes_scanned = size;
    const unsigned char* buf = static_cast<const unsigned char*>(base);

    for (const PatternSpec& spec : specs) {
        PatternHit hit;
        hit.id = spec.id ? spec.id : "";
        hit.kind = spec.kind ? spec.kind : "";
        hit.expected_rva = spec.expected_rva;

        std::vector<int> pat;
        if (buf && size > 0 && parse_pattern(spec.bytes, pat) && pat.size() <= size) {
            std::size_t anchor = 0;
            while (anchor < pat.size() && pat[anchor] < 0) ++anchor;
            if (anchor < pat.size()) {
                const std::size_t last = size - pat.size();
                std::size_t search = anchor;
                while (search <= last) {
                    const unsigned char* found = static_cast<const unsigned char*>(
                        std::memchr(buf + search, pat[anchor], last - search + 1));
                    if (!found) break;
                    const std::size_t at = static_cast<std::size_t>(found - buf);
                    const std::size_t cand = at - anchor;
                    bool ok = true;
                    for (std::size_t i = 0; i < pat.size(); ++i) {
                        if (pat[i] >= 0 && buf[cand + i] != static_cast<unsigned char>(pat[i])) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) {
                        if (hit.match_count == 0) hit.first_rva = cand;
                        ++hit.match_count;
                    }
                    search = at + 1;  // allow overlapping matches too
                }
            }
        }

        if (hit.match_count == 0) {
            hit.status = MatchStatus::Miss;
            ++report.miss_count;
        } else if (hit.match_count == 1) {
            hit.status = MatchStatus::Unique;
            ++report.unique_count;
        } else {
            hit.status = MatchStatus::Ambiguous;
            ++report.ambiguous_count;
        }
        hit.found_at_expected = (hit.status == MatchStatus::Unique && hit.first_rva == hit.expected_rva);
        if (hit.status == MatchStatus::Unique && !hit.found_at_expected) ++report.wrong_rva_count;
        report.hits.push_back(hit);
    }
    return report;
}

std::string format(const ScanReport& report) {
    std::string out;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "patterns_scanned=%zu unique=%d miss=%d ambiguous=%d wrong_rva=%d\n",
                  report.hits.size(), report.unique_count, report.miss_count,
                  report.ambiguous_count, report.wrong_rva_count);
    out += buf;
    for (const PatternHit& hit : report.hits) {
        if (hit.status == MatchStatus::Unique) {
            if (hit.found_at_expected) {
                std::snprintf(buf, sizeof(buf),
                              "PATTERN OK id=%s kind=%s expected_rva=%s match_rva=%s matches=%llu\n",
                              hit.id.c_str(), hit.kind.c_str(), hex_rva(hit.expected_rva).c_str(),
                              hex_rva(hit.first_rva).c_str(), static_cast<unsigned long long>(hit.match_count));
            } else {
                std::snprintf(buf, sizeof(buf),
                              "PATTERN RVA_MISMATCH id=%s kind=%s expected_rva=%s match_rva=%s matches=1\n",
                              hit.id.c_str(), hit.kind.c_str(), hex_rva(hit.expected_rva).c_str(),
                              hex_rva(hit.first_rva).c_str());
            }
            out += buf;
        } else if (hit.status == MatchStatus::Ambiguous) {
            std::snprintf(buf, sizeof(buf),
                          "PATTERN AMBIG id=%s kind=%s expected_rva=%s matches=%llu first_rva=%s\n",
                          hit.id.c_str(), hit.kind.c_str(), hex_rva(hit.expected_rva).c_str(),
                          static_cast<unsigned long long>(hit.match_count), hex_rva(hit.first_rva).c_str());
            out += buf;
        } else {
            std::snprintf(buf, sizeof(buf),
                          "PATTERN MISS id=%s kind=%s expected_rva=%s matches=0\n",
                          hit.id.c_str(), hit.kind.c_str(), hex_rva(hit.expected_rva).c_str());
            out += buf;
        }
    }
    return out;
}

}  // namespace vxp
