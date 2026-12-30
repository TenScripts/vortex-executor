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
};

// Discover class-record RVAs for Player and Humanoid by scanning the module.
bool discover_player_rvas(uintptr_t* player_rva, uintptr_t* humanoid_rva);

// Scan live instances of the given class-record RVAs (Player, Humanoid).
// Returns up to 16 hits per class with instance address and Name.
std::vector<PlayerHit> scan_player_instances(uintptr_t player_rva, uintptr_t humanoid_rva);

// Full text dump for players_dump.txt: RVAs, hits, names, and float candidates
// (0.5..500) with their offsets for every Humanoid hit.
std::string dump_players(const std::wstring& dir);
}
