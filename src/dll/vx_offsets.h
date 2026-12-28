#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "vx_patterns.h"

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

// Address resolution: each known address is taken from a unique pattern match
// first.  A MISS or AMBIG uses the known 0.12.0 fallback RVA instead.  The
// report says which source was used for each address, so diag.txt shows it.
enum class AddressSource { Pattern, FallbackMiss, FallbackAmbiguous };

const char* source_name(AddressSource source);

struct ResolvedAddress {
  std::string id;
  std::string kind;
  std::uint32_t expected_rva = 0;
  std::uint32_t rva = 0;
  std::uintptr_t address = 0;
  AddressSource source = AddressSource::FallbackMiss;
  std::uint64_t pattern_matches = 0;
};

struct ResolveReport {
  std::uintptr_t module_base = 0;
  std::size_t module_size = 0;
  bool pattern_scan_ran = false;
  int pattern_count = 0;
  int pattern_source_count = 0;
  int fallback_source_count = 0;
  std::vector<ResolvedAddress> addresses;
  std::string log;
};

ResolveReport resolve_from_report(const vxp::ScanReport& report, std::uintptr_t module_base);
ResolveReport resolve_addresses(const void* module_base, std::size_t module_size);
ResolveReport resolve_current_process();
std::string format_resolution(const ResolveReport& report);

}  // namespace vxb
