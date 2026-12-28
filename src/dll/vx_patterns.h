#pragma once

// Pattern scanner for Vortex 0.12.0.  The scanner is platform independent so
// the same code runs in VxDll.dll, in the local test host, and on Linux CI.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vxp {

enum class MatchStatus { Unique, Miss, Ambiguous };

struct PatternSpec {
    const char* id;
    const char* kind;          // "function", "string", "xref", "name"
    std::uint32_t expected_rva; // known 0.12.0 RVA; used for logging and tests
    const char* bytes;          // hex bytes, whitespace separated, ?? = wildcard
    const char* note;
};

struct PatternHit {
    std::string id;
    std::string kind;
    std::uint32_t expected_rva = 0;
    MatchStatus status = MatchStatus::Miss;
    std::uint64_t match_count = 0;
    std::uint64_t first_rva = 0;
    bool found_at_expected = false;
};

struct ScanReport {
    std::size_t bytes_scanned = 0;
    int unique_count = 0;
    int miss_count = 0;
    int ambiguous_count = 0;
    int wrong_rva_count = 0;
    std::vector<PatternHit> hits;
};

// The fixed 16-pattern table for Vortex 0.12.0.  It mirrors
// src/dll/vx_patterns.json; tools/vx_patterns.py checks that the two agree.
const std::vector<PatternSpec>& table();

// Scan [base, base + size).  Offsets in the report are relative to base, so
// for a loaded module the first_rva values are real RVAs.
ScanReport scan(const void* base, std::size_t size);
ScanReport scan(const void* base, std::size_t size, const std::vector<PatternSpec>& specs);

const char* status_name(MatchStatus status);

// Format one line per pattern plus a summary line.
std::string format(const ScanReport& report);

}  // namespace vxp
