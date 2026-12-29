import pathlib
p = pathlib.Path('src/dll/vx_bridge.cpp')
s = p.read_text(encoding='utf-8')
start = s.index('// ---- live world instance probe')
end = s.rfind('\n}  // namespace vxb')
new = r'''
// ---- live world instance probe v2 ---------------------------------------
namespace {
bool wp_rpm(uintptr_t addr, void* buf, size_t n) {
    if (!addr || !buf || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, n, &got) && got == n;
}
std::string wp_hex(const uint8_t* p, size_t n) {
    std::string s; char h[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(h, sizeof(h), "%02x", p[i]); s += h; if (i + 1 < n) s += " "; }
    return s;
}
bool wp_printable(const uint8_t* p, size_t n) {
    if (!n) return false;
    for (size_t i = 0; i < n; ++i) if (p[i] < 0x20 || p[i] > 0x7e) return false;
    return true;
}
bool wp_read_str(uintptr_t ptr, uint64_t len, std::string* text, std::string* hexout) {
    if (!ptr || ptr < 0x10000 || len == 0 || len > 200) return false;
    std::vector<uint8_t> b(static_cast<size_t>(len));
    if (!wp_rpm(ptr, b.data(), b.size())) return false;
    if (!wp_printable(b.data(), b.size())) return false;
    text->assign(reinterpret_cast<const char*>(b.data()), b.size());
    *hexout = wp_hex(b.data(), b.size());
    return true;
}
bool wp_read_class_name(uintptr_t cls, std::string* text, std::string* hexout) {
    if (!cls) return false;
    uint64_t p = 0, l = 0;
    if (!wp_rpm(cls, &p, 8) || !wp_rpm(cls + 8, &l, 8)) return false;
    return wp_read_str(p, l, text, hexout);
}
struct WpStr { uint32_t off = 0; uint64_t ptr = 0, len = 0; std::string text, hex; };
struct WpHit { const char* tname; uintptr_t hit; uintptr_t cls; };
}  // namespace

std::string world_probe(const std::wstring& dir) {
    uintptr_t mb = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    struct Target { const char* name; uintptr_t va; };
    Target targets[] = {
        {"BasePart", mb + 0x7967c38}, {"Part", mb + 0x795a308},
        {"MeshPart", mb + 0x78b0030}, {"SpawnLocation", mb + 0x7872f00},
        {"Seat", mb + 0x79cefe8},
    };
    std::vector<WpHit> hits;
    uint64_t hit_counts[5] = {0}; uint64_t scanned = 0, total_hits = 0;
    const uint64_t kCap = 2600000000ULL;
    uintptr_t addr = 0; MEMORY_BASIC_INFORMATION mbi;
    while (addr < 0x7ffffffff000ULL && VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) {
        uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress); size_t rsz = mbi.RegionSize;
        if (base + rsz < base) break;
        bool ok = mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED) &&
                  (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
                  !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (ok) {
            std::vector<uint8_t> buf(1 << 20); size_t off = 0;
            while (off < rsz && scanned < kCap) {
                size_t n = std::min<size_t>(1 << 20, rsz - off);
                if (n < 8) break;
                if (wp_rpm(base + off, buf.data(), n)) {
                    for (size_t i = 0; i + 8 <= n; i += 8) {
                        uint64_t v = 0; std::memcpy(&v, buf.data() + i, 8);
                        for (size_t ti = 0; ti < 5; ++ti) {
                            if (v == targets[ti].va) {
                                hit_counts[ti]++; total_hits++;
                                if (hits.size() < 500) hits.push_back({targets[ti].name, base + off + i, targets[ti].va});
                            }
                        }
                    }
                    scanned += n;
                }
                off += n;
            }
        }
        addr = base + rsz;
    }

    std::string out; char b[2048];
    std::snprintf(b, sizeof(b), "world_probe=v2 module_base=0x%llx scanned=0x%llx hits=%llu recorded=%llu target_counts=",
                  (unsigned long long)mb, (unsigned long long)scanned, (unsigned long long)total_hits, (unsigned long long)hits.size());
    out += b;
    for (size_t ti = 0; ti < 5; ++ti) { std::snprintf(b, sizeof(b), "%s:%llu ", targets[ti].name, (unsigned long long)hit_counts[ti]); out += b; }
    out += "\n";

    auto scan_strings = [](uintptr_t base, std::vector<WpStr>& outv) {
        outv.clear();
        for (uint32_t off = 0; off + 16 <= 0x160; off += 8) {
            uint64_t p = 0, l = 0;
            if (!wp_rpm(base + off, &p, 8) || !wp_rpm(base + off + 8, &l, 8)) continue;
            std::string t, hx;
            if (wp_read_str(p, l, &t, &hx)) outv.push_back({off, p, l, t, hx});
        }
    };

    uintptr_t sel_ptr = 0, sel_hit = 0, sel_cls = 0;
    const char* sel_name = "";
    int printed = 0;
    std::vector<WpStr> sel_strs;
    for (const auto& h : hits) {
        uintptr_t cand = h.hit >= 0x98 ? h.hit - 0x98 : h.hit;
        std::string cn, cnh;
        wp_read_class_name(h.cls, &cn, &cnh);
        std::vector<WpStr> strs;
        scan_strings(cand, strs);
        bool realish = false;
        for (const auto& st : strs) if (st.text.size() >= 1) { realish = true; break; }
        if (printed < 24 || (realish && std::string(h.tname) == "Part" && sel_ptr == 0)) {
            std::snprintf(b, sizeof(b), "hit kind=%s hit=0x%llx cand=0x%llx cls=0x%llx class_name=%s class_hex=[%s] nstrings=%llu",
                          h.tname, (unsigned long long)h.hit, (unsigned long long)cand, (unsigned long long)h.cls,
                          cn.empty() ? "(none)" : cn.c_str(), cnh.c_str(), (unsigned long long)strs.size());
            out += b;
            for (size_t i = 0; i < strs.size() && i < 10; ++i) {
                std::snprintf(b, sizeof(b), " [off=0x%x ptr=0x%llx len=%llu text=%s hex=%s]",
                              strs[i].off, (unsigned long long)strs[i].ptr, (unsigned long long)strs[i].len,
                              strs[i].text.c_str(), strs[i].hex.c_str());
                out += b;
            }
            out += "\n";
            printed++;
        }
        if (sel_ptr == 0 && realish && std::string(h.tname) == "Part") {
            sel_ptr = cand; sel_hit = h.hit; sel_cls = h.cls; sel_name = h.tname; sel_strs = strs;
        }
    }
    out += "\n";
    if (!sel_ptr) {
        out += "selected=(none) no readable Part instance\n";
    } else {
        std::string sel_cn, sel_cnh;
        wp_read_class_name(sel_cls, &sel_cn, &sel_cnh);
        std::snprintf(b, sizeof(b), "selected kind=%s ptr=0x%llx hit=0x%llx class_ptr=0x%llx class_name=%s class_hex=[%s]\n",
                      sel_name, (unsigned long long)sel_ptr, (unsigned long long)sel_hit,
                      (unsigned long long)sel_cls, sel_cn.c_str(), sel_cnh.c_str());
        out += b;
        out += "name_candidates:";
        for (const auto& st : sel_strs) {
            std::snprintf(b, sizeof(b), " [off=0x%x ptr=0x%llx len=%llu text=%s hex=%s]",
                          st.off, (unsigned long long)st.ptr, (unsigned long long)st.len, st.text.c_str(), st.hex.c_str());
            out += b;
        }
        out += "\n";
        std::vector<uint8_t> t0(0x180), t1(0x180);
        bool ok0 = wp_rpm(sel_ptr, t0.data(), t0.size());
        Sleep(1000);
        bool ok1 = wp_rpm(sel_ptr, t1.data(), t1.size());
        bool stable = ok0 && ok1 && t0 == t1;
        std::snprintf(b, sizeof(b), "stable_full=%d read1_ok=%d read2_ok=%d\n", stable ? 1 : 0, ok0 ? 1 : 0, ok1 ? 1 : 0);
        out += b;
        if (ok0) {
            out += "dump t0:\n";
            for (size_t i = 0; i < t0.size(); i += 16) {
                std::string hx = wp_hex(t0.data() + i, 16);
                char asc[17];
                for (size_t j = 0; j < 16; ++j) { uint8_t ch = t0[i + j]; asc[j] = (ch >= 0x20 && ch <= 0x7e) ? static_cast<char>(ch) : '.'; }
                asc[16] = 0;
                std::snprintf(b, sizeof(b), "cand+0x%03llx %s |%s|\n", (unsigned long long)i, hx.c_str(), asc);
                out += b;
            }
        }
        std::snprintf(b, sizeof(b), "offset_b4_read1=%s\n", ok0 ? wp_hex(t0.data() + 0xb4, 12).c_str() : "(unreadable)");
        out += b;
        std::snprintf(b, sizeof(b), "offset_b4_read2=%s\n", ok1 ? wp_hex(t1.data() + 0xb4, 12).c_str() : "(unreadable)");
        out += b;
        for (size_t off = 0; off + 12 <= t0.size(); off += 4) {
            float x = 0, y = 0, z = 0;
            std::memcpy(&x, t0.data() + off, 4); std::memcpy(&y, t0.data() + off + 4, 4); std::memcpy(&z, t0.data() + off + 8, 4);
            if (!(x == x) || !(y == y) || !(z == z)) continue;
            if (x <= 0 || y <= 0 || z <= 0) continue;
            if (x > 2000 || y > 2000 || z > 2000) continue;
            std::snprintf(b, sizeof(b), "vec_candidate off=0x%llx bytes=[%s] floats=(%g,%g,%g)\n",
                          (unsigned long long)off, wp_hex(t0.data() + off, 12).c_str(), x, y, z);
            out += b;
        }
        std::vector<WpStr> s1, s2;
        scan_strings(sel_ptr, s1);
        Sleep(1000);
        scan_strings(sel_ptr, s2);
        bool sstable = s1.size() == s2.size();
        for (size_t i = 0; sstable && i < s1.size(); ++i) {
            if (s1[i].off != s2[i].off || s1[i].ptr != s2[i].ptr || s1[i].len != s2[i].len || s1[i].text != s2[i].text) sstable = false;
        }
        std::snprintf(b, sizeof(b), "strings_stable=%d\n", sstable ? 1 : 0);
        out += b;
        for (const auto& st : s1) {
            std::snprintf(b, sizeof(b), "str_read1 off=0x%x ptr=0x%llx len=%llu text=%s hex=%s\n",
                          st.off, (unsigned long long)st.ptr, (unsigned long long)st.len, st.text.c_str(), st.hex.c_str());
            out += b;
        }
        for (const auto& st : s2) {
            std::snprintf(b, sizeof(b), "str_read2 off=0x%x ptr=0x%llx len=%llu text=%s hex=%s\n",
                          st.off, (unsigned long long)st.ptr, (unsigned long long)st.len, st.text.c_str(), st.hex.c_str());
            out += b;
        }
    }
    vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"world_probe.txt"), out);
    return out;
}

'''
p.write_text(s[:start] + new + s[end:], encoding='utf-8', newline='')
print('world read v2 patched')
