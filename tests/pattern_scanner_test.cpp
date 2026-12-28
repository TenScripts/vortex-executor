// Pattern scanner tests.
//
// Always runs the fake-buffer MISS/AMBIG unit test and the fallback resolver
// test.  With a Vortex.exe path argument (or VORTEX_EXE), it loads the PE
// image, runs the 16-pattern table, and requires 16/16 unique matches at the
// expected RVAs.

#include "vx_offsets.h"
#include "vx_patterns.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

int fail(const char* msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int test_fake_buffer() {
    std::vector<unsigned char> buf(0x200, 0xCC);
    auto put = [&](std::size_t pos, const std::vector<unsigned char>& bytes) {
        for (std::size_t i = 0; i < bytes.size(); ++i) buf[pos + i] = bytes[i];
    };
    put(0x40, {0xDE, 0xAD, 0xBE, 0xEF});
    put(0x90, {0x11, 0x22, 0x33, 0x44});
    put(0x120, {0x11, 0x22, 0x99, 0x44});

    std::vector<vxp::PatternSpec> specs = {
        {"fake_unique", "test", 0x40, "DE AD BE EF", "one match at expected RVA"},
        {"fake_miss", "test", 0x80, "99 88 77 66", "no match in the buffer"},
        {"fake_ambiguous", "test", 0x90, "11 22 ?? 44", "two matches, wildcard byte"},
    };
    vxp::ScanReport rep = vxp::scan(buf.data(), buf.size(), specs);
    if (rep.hits.size() != 3) return fail("fake buffer: hit count");
    if (rep.unique_count != 1 || rep.miss_count != 1 || rep.ambiguous_count != 1)
        return fail("fake buffer: status counts");
    if (rep.hits[0].status != vxp::MatchStatus::Unique || rep.hits[0].first_rva != 0x40 ||
        rep.hits[0].match_count != 1 || !rep.hits[0].found_at_expected)
        return fail("fake buffer: unique match");
    if (rep.hits[1].status != vxp::MatchStatus::Miss || rep.hits[1].match_count != 0)
        return fail("fake buffer: MISS not reported");
    if (rep.hits[2].status != vxp::MatchStatus::Ambiguous || rep.hits[2].match_count != 2 ||
        rep.hits[2].first_rva != 0x90)
        return fail("fake buffer: AMBIG not reported");

    const std::string text = vxp::format(rep);
    if (text.find("PATTERN OK id=fake_unique") == std::string::npos)
        return fail("fake buffer: format OK line");
    if (text.find("PATTERN MISS id=fake_miss") == std::string::npos)
        return fail("fake buffer: format MISS line");
    if (text.find("PATTERN AMBIG id=fake_ambiguous") == std::string::npos)
        return fail("fake buffer: format AMBIG line");

    std::printf("PASS fake buffer: unique=1 miss=1 ambiguous=1\n");
    return 0;
}

int test_resolver_fallback() {
    const std::vector<vxp::PatternSpec>& specs = vxp::table();
    if (specs.size() != 16) return fail("pattern table does not have 16 entries");

    vxp::ScanReport rep;
    vxp::PatternHit ok;
    ok.id = specs[0].id;
    ok.kind = specs[0].kind;
    ok.expected_rva = specs[0].expected_rva;
    ok.status = vxp::MatchStatus::Unique;
    ok.match_count = 1;
    ok.first_rva = 0x12345;

    vxp::PatternHit miss;
    miss.id = specs[1].id;
    miss.kind = specs[1].kind;
    miss.expected_rva = specs[1].expected_rva;
    miss.status = vxp::MatchStatus::Miss;

    vxp::PatternHit amb;
    amb.id = specs[2].id;
    amb.kind = specs[2].kind;
    amb.expected_rva = specs[2].expected_rva;
    amb.status = vxp::MatchStatus::Ambiguous;
    amb.match_count = 2;
    amb.first_rva = 0x222;

    rep.hits.push_back(ok);
    rep.hits.push_back(miss);
    rep.hits.push_back(amb);

    const std::uintptr_t base = 0x140000000ULL;
    vxb::ResolveReport rr = vxb::resolve_from_report(rep, base);
    if (rr.addresses.size() != specs.size()) return fail("resolver: address count");
    if (rr.addresses[0].source != vxb::AddressSource::Pattern ||
        rr.addresses[0].rva != 0x12345 || rr.addresses[0].address != base + 0x12345)
        return fail("resolver: pattern source not used");
    if (rr.addresses[1].source != vxb::AddressSource::FallbackMiss ||
        rr.addresses[1].rva != specs[1].expected_rva)
        return fail("resolver: MISS fallback RVA not used");
    if (rr.addresses[2].source != vxb::AddressSource::FallbackAmbiguous ||
        rr.addresses[2].rva != specs[2].expected_rva)
        return fail("resolver: AMBIG fallback RVA not used");
    if (rr.addresses[3].source != vxb::AddressSource::FallbackMiss ||
        rr.addresses[3].rva != specs[3].expected_rva)
        return fail("resolver: missing hit fallback RVA not used");
    if (rr.pattern_source_count != 1 || rr.fallback_source_count != 15)
        return fail("resolver: source counts");
    if (rr.log.find("source=pattern") == std::string::npos)
        return fail("resolver: diag log missing source=pattern");
    if (rr.log.find("source=fallback reason=pattern_miss") == std::string::npos)
        return fail("resolver: diag log missing fallback MISS reason");
    if (rr.log.find("source=fallback reason=pattern_ambiguous") == std::string::npos)
        return fail("resolver: diag log missing fallback AMBIG reason");

    std::printf("PASS resolver fallback: from_pattern=%d from_fallback=%d\n",
                rr.pattern_source_count, rr.fallback_source_count);
    return 0;
}

std::uint32_t u16(const unsigned char* p, std::size_t off) {
    std::uint16_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}
std::uint32_t u32(const unsigned char* p, std::size_t off) {
    std::uint32_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

bool load_pe_image(const std::string& path, std::vector<unsigned char>& image, std::string& err) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) { err = "cannot open file"; return false; }
    const std::streamoff len = f.tellg();
    if (len < 0x200) { err = "file too small"; return false; }
    f.seekg(0);
    std::vector<unsigned char> file(static_cast<std::size_t>(len));
    if (!f.read(reinterpret_cast<char*>(file.data()), len)) { err = "cannot read file"; return false; }
    const unsigned char* p = file.data();
    if (p[0] != 'M' || p[1] != 'Z') { err = "missing MZ header"; return false; }
    const std::uint32_t peoff = u32(p, 0x3C);
    if (static_cast<std::size_t>(peoff) + 24 > file.size() ||
        std::memcmp(p + peoff, "PE\0\0", 4) != 0) {
        err = "missing PE header";
        return false;
    }
    if (u16(p, peoff + 4) != 0x8664) { err = "not x64 PE"; return false; }
    const std::uint16_t nsec = static_cast<std::uint16_t>(u16(p, peoff + 6));
    const std::uint16_t optsize = static_cast<std::uint16_t>(u16(p, peoff + 20));
    const std::size_t opt = static_cast<std::size_t>(peoff) + 24;
    if (opt + 0x70 > file.size() || u16(p, opt) != 0x20B) { err = "not PE32+"; return false; }
    const std::uint32_t size_of_image = u32(p, opt + 56);
    std::uint32_t size_of_headers = u32(p, opt + 60);
    if (size_of_image == 0 || size_of_image > (1u << 30)) { err = "bad SizeOfImage"; return false; }
    image.assign(size_of_image, 0);
    if (size_of_headers > file.size()) size_of_headers = static_cast<std::uint32_t>(file.size());
    if (size_of_headers > image.size()) size_of_headers = size_of_image;
    std::memcpy(image.data(), p, size_of_headers);

    const std::size_t sec = opt + optsize;
    for (std::uint16_t i = 0; i < nsec; ++i) {
        const std::size_t sh = sec + static_cast<std::size_t>(i) * 40;
        if (sh + 40 > file.size()) { err = "truncated section table"; return false; }
        const unsigned char* s = p + sh;
        std::uint32_t vsize = u32(s, 8);
        std::uint32_t va = u32(s, 12);
        std::uint32_t rawsize = u32(s, 16);
        std::uint32_t rawptr = u32(s, 20);
        if (vsize == 0) vsize = rawsize;
        if (rawsize == 0 || va >= image.size()) continue;
        std::size_t n = rawsize;
        if (n > vsize) n = vsize;
        if (static_cast<std::size_t>(va) + n > image.size()) n = image.size() - va;
        if (rawptr >= file.size()) continue;
        if (static_cast<std::size_t>(rawptr) + n > file.size()) n = file.size() - rawptr;
        std::memcpy(image.data() + va, p + rawptr, n);
    }
    return true;
}

int test_real_vortex(const std::string& path) {
    std::vector<unsigned char> image;
    std::string err;
    if (!load_pe_image(path, image, err)) {
        std::fprintf(stderr, "FAIL: %s: %s\n", path.c_str(), err.c_str());
        return 1;
    }
    vxp::ScanReport rep = vxp::scan(image.data(), image.size());
    std::fputs(vxp::format(rep).c_str(), stdout);
    if (rep.hits.size() != 16 || rep.unique_count != 16 || rep.miss_count != 0 ||
        rep.ambiguous_count != 0 || rep.wrong_rva_count != 0) {
        std::fprintf(stderr, "FAIL: expected 16/16 unique matches at expected RVAs\n");
        return 1;
    }
    std::printf("PASS real Vortex.exe: 16/16 unique matches at expected RVAs (image_size=0x%zx)\n",
                image.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    int rc = test_fake_buffer();
    if (rc != 0) return rc;
    rc = test_resolver_fallback();
    if (rc != 0) return rc;

    std::string exe = argc > 1 ? argv[1] : "";
    if (exe.empty()) {
        const char* env = std::getenv("VORTEX_EXE");
        if (env) exe = env;
    }
    if (exe.empty()) {
        std::printf("SKIPPED real Vortex.exe: no path argument and VORTEX_EXE is not set\n");
        return 0;
    }
    std::ifstream probe(exe, std::ios::binary);
    if (!probe) {
        if (argc > 1) {
            std::fprintf(stderr, "FAIL: cannot open %s\n", exe.c_str());
            return 1;
        }
        std::printf("SKIPPED real Vortex.exe: %s not found\n", exe.c_str());
        return 0;
    }
    return test_real_vortex(exe);
}
