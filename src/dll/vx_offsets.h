#pragma once
#include <cstdint>
#include <string>

namespace vxb {
struct OffsetTable {
  std::uintptr_t module_base = 0;
  std::uintptr_t game_ptr = 0;
  std::uintptr_t players_ptr = 0;
  std::uintptr_t local_player_ptr = 0;
  std::uintptr_t character_ptr = 0;
  std::uintptr_t humanoid_ptr = 0;
  double walkspeed = 0.0;
  std::uint32_t off_name = 0;
  std::uint32_t off_classname = 0;
  std::uint32_t off_parent = 0;
  std::uint32_t off_children = 0;
  std::uint32_t off_walkspeed = 0;
  bool loaded = false;
};
bool load_diag(const std::string& path, OffsetTable& t);
} // namespace vxb
