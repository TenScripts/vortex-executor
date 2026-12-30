#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace vxb {
struct PlayerHit {
    uintptr_t instance = 0;
    uintptr_t cls = 0;
    std::string name;
    std::string clsname;
    int slot_offset = 0;
};

// Discover class-record RVAs for Player and Humanoid by scanning the module.
bool discover_player_rvas(uintptr_t* player_rva, uintptr_t* humanoid_rva);

// Scan live instances of the given class-record RVAs (Player, Humanoid).
// Returns only hits whose instance has a printable Name. raw_hits and
// name_passed report counts when non-null. raw_hit_addrs receives every
// raw occurrence address when non-null.
std::vector<PlayerHit> scan_player_instances(uintptr_t player_rva, uintptr_t humanoid_rva,
                                            int* raw_hits = nullptr, int* name_passed = nullptr,
                                            std::vector<uintptr_t>* raw_hit_addrs = nullptr);

// Full text dump for players_dump.txt.
std::string dump_players(const std::wstring& dir);

struct ClassRecordInfo {
    uintptr_t rva = 0;
    uint64_t name_ptr = 0;
    uint64_t name_len = 0;
    uint64_t member_count = 0;
    uint64_t property_count = 0;
    uint64_t depth = 0;
    std::string name;
};

// Read 0xb8 bytes at module_base + rva and fill the record fields.
bool read_class_record(uintptr_t module_base, uintptr_t rva, ClassRecordInfo* out);

// Search the module for name/len pairs matching expected_name.
std::vector<ClassRecordInfo> find_class_candidates(uintptr_t module_base, const char* expected_name);
}
