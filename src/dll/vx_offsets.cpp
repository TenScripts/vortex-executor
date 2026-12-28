#include "vx_offsets.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#endif

namespace vxb {
static std::uintptr_t parseptr(const std::string& s){ if(s.rfind("0x",0)==0) return std::stoull(s,nullptr,16); return std::stoull(s); }
bool load_diag(const std::string& path, OffsetTable& t){
  std::ifstream f(path); if(!f) return false;
  std::string line;
  while(std::getline(f,line)){
    auto eq=line.find('='); if(eq==std::string::npos) continue;
    std::string k=line.substr(0,eq), v=line.substr(eq+1);
    if(k=="module_base") t.module_base=parseptr(v);
    else if(k=="game_ptr") t.game_ptr=parseptr(v);
    else if(k=="players_ptr") t.players_ptr=parseptr(v);
    else if(k=="local_player_ptr") t.local_player_ptr=parseptr(v);
    else if(k=="character_ptr") t.character_ptr=parseptr(v);
    else if(k=="humanoid_ptr") t.humanoid_ptr=parseptr(v);
    else if(k=="walkspeed") t.walkspeed=std::stod(v);
    else if(k=="off_name") t.off_name=(std::uint32_t)parseptr(v);
    else if(k=="off_classname") t.off_classname=(std::uint32_t)parseptr(v);
    else if(k=="off_parent") t.off_parent=(std::uint32_t)parseptr(v);
    else if(k=="off_children") t.off_children=(std::uint32_t)parseptr(v);
    else if(k=="off_walkspeed") t.off_walkspeed=(std::uint32_t)parseptr(v);
  }
  t.loaded = (t.game_ptr!=0);
  return t.loaded;
}

const char* source_name(AddressSource source) {
  switch (source) {
    case AddressSource::Pattern: return "pattern";
    case AddressSource::FallbackMiss:
    case AddressSource::FallbackAmbiguous:
    default: return "fallback";
  }
}

static ResolveReport unscanned_report(std::uintptr_t module_base) {
  vxp::ScanReport empty;
  ResolveReport out = resolve_from_report(empty, module_base);
  out.pattern_scan_ran = false;
  out.log = format_resolution(out);
  return out;
}

ResolveReport resolve_from_report(const vxp::ScanReport& report, std::uintptr_t module_base) {
  ResolveReport out;
  out.module_base = module_base;
  out.pattern_scan_ran = true;
  const std::vector<vxp::PatternSpec>& specs = vxp::table();
  out.pattern_count = static_cast<int>(specs.size());

  for (const vxp::PatternSpec& spec : specs) {
    ResolvedAddress a;
    a.id = spec.id ? spec.id : "";
    a.kind = spec.kind ? spec.kind : "";
    a.expected_rva = spec.expected_rva;

    const vxp::PatternHit* hit = nullptr;
    for (const vxp::PatternHit& h : report.hits) {
      if (h.id == a.id) { hit = &h; break; }
    }

    if (hit && hit->status == vxp::MatchStatus::Unique) {
      a.source = AddressSource::Pattern;
      a.rva = static_cast<std::uint32_t>(hit->first_rva);
      a.pattern_matches = hit->match_count;
    } else if (hit && hit->status == vxp::MatchStatus::Ambiguous) {
      a.source = AddressSource::FallbackAmbiguous;
      a.rva = spec.expected_rva;
      a.pattern_matches = hit->match_count;
    } else {
      a.source = AddressSource::FallbackMiss;
      a.rva = spec.expected_rva;
      a.pattern_matches = hit ? hit->match_count : 0;
    }
    a.address = module_base + static_cast<std::uintptr_t>(a.rva);
    if (a.source == AddressSource::Pattern) ++out.pattern_source_count;
    else ++out.fallback_source_count;
    out.addresses.push_back(a);
  }
  out.log = format_resolution(out);
  return out;
}

ResolveReport resolve_addresses(const void* module_base, std::size_t module_size) {
  if (!module_base || module_size == 0) {
    return unscanned_report(reinterpret_cast<std::uintptr_t>(module_base));
  }
  vxp::ScanReport report = vxp::scan(module_base, module_size);
  ResolveReport out = resolve_from_report(report, reinterpret_cast<std::uintptr_t>(module_base));
  out.module_size = module_size;
  out.log = format_resolution(out);
  return out;
}

std::string format_resolution(const ResolveReport& report) {
  std::string out;
  char buf[512];
  std::snprintf(buf, sizeof(buf),
                "offset_resolution: pattern_scan=%d module_base=0x%llx module_size=0x%llx patterns=%d from_pattern=%d from_fallback=%d\n",
                report.pattern_scan_ran ? 1 : 0,
                static_cast<unsigned long long>(report.module_base),
                static_cast<unsigned long long>(report.module_size),
                report.pattern_count, report.pattern_source_count, report.fallback_source_count);
  out += buf;
  for (const ResolvedAddress& a : report.addresses) {
    if (a.source == AddressSource::Pattern) {
      std::snprintf(buf, sizeof(buf),
                    "offset id=%s kind=%s source=pattern rva=0x%x address=0x%llx expected_rva=0x%x pattern_matches=%llu\n",
                    a.id.c_str(), a.kind.c_str(), a.rva,
                    static_cast<unsigned long long>(a.address), a.expected_rva,
                    static_cast<unsigned long long>(a.pattern_matches));
    } else {
      const char* reason = !report.pattern_scan_ran ? "pattern_scan_unavailable" :
                           (a.source == AddressSource::FallbackAmbiguous ? "pattern_ambiguous" : "pattern_miss");
      std::snprintf(buf, sizeof(buf),
                    "offset id=%s kind=%s source=fallback reason=%s rva=0x%x address=0x%llx expected_rva=0x%x pattern_matches=%llu\n",
                    a.id.c_str(), a.kind.c_str(), reason, a.rva,
                    static_cast<unsigned long long>(a.address), a.expected_rva,
                    static_cast<unsigned long long>(a.pattern_matches));
    }
    out += buf;
  }
  return out;
}

ResolveReport resolve_current_process() {
#ifdef _WIN32
  HMODULE mod = GetModuleHandleW(nullptr);
  if (!mod) return unscanned_report(0);
  const unsigned char* base = reinterpret_cast<const unsigned char*>(mod);
  const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
    return unscanned_report(reinterpret_cast<std::uintptr_t>(mod));
  }
  const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    return unscanned_report(reinterpret_cast<std::uintptr_t>(mod));
  }
  const std::size_t image_size = nt->OptionalHeader.SizeOfImage;
  return resolve_addresses(base, image_size);
#else
  return unscanned_report(0);
#endif
}

}  // namespace vxb
