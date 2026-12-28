#pragma once

// Safe memory probes used by the real-game bridge.  Every read from Vortex
// memory goes through one of these helpers so that a bad pointer can never
// crash the host process.

#if defined(_WIN32)
#include <windows.h>
#endif

#include <cstddef>
#include <cstdint>

namespace vxprobe {

// Returns true when `ptr` points at readable memory of at least `size` bytes.
inline bool readable(const void* ptr, size_t size) {
#if defined(_WIN32)
    if (!ptr || size == 0) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    SIZE_T got = VirtualQuery(ptr, &mbi, sizeof(mbi));
    if (got == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD protect = mbi.Protect;
    if (protect == 0) return false;
    if (protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    // readable protections
    bool ok = (protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ |
                          PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY |
                          PAGE_WRITECOPY)) != 0;
    if (!ok) return false;
    // range must fit in the committed region
    uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (start + size > region_end) return false;
    return true;
#else
    (void)ptr; (void)size;
    return false;
#endif
}

// Safe read of a pointer-sized value.  Returns false on any fault.
inline bool read_ptr(const void* base, size_t offset, void** out) {
#if defined(_WIN32)
    if (!out) return false;
    *out = nullptr;
    if (!readable(static_cast<const char*>(base) + offset, sizeof(void*))) return false;
    __try {
        *out = *reinterpret_cast<void* const*>(static_cast<const char*>(base) + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = nullptr;
        return false;
    }
#else
    (void)base; (void)offset; (void)out;
    return false;
#endif
}

// Safe read of a 32-bit value.
inline bool read_u32(const void* base, size_t offset, uint32_t* out) {
#if defined(_WIN32)
    if (!out) return false;
    *out = 0;
    if (!readable(static_cast<const char*>(base) + offset, sizeof(uint32_t))) return false;
    __try {
        *out = *reinterpret_cast<const uint32_t*>(static_cast<const char*>(base) + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
#else
    (void)base; (void)offset; (void)out;
    return false;
#endif
}

// Safe read of a 64-bit value.
inline bool read_u64(const void* base, size_t offset, uint64_t* out) {
#if defined(_WIN32)
    if (!out) return false;
    *out = 0;
    if (!readable(static_cast<const char*>(base) + offset, sizeof(uint64_t))) return false;
    __try {
        *out = *reinterpret_cast<const uint64_t*>(static_cast<const char*>(base) + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
#else
    (void)base; (void)offset; (void)out;
    return false;
#endif
}

// Safe read of a short UTF-8/ASCII string into a buffer.  Returns length read
// (0 if unreadable or not a string).
inline size_t read_cstr(const void* base, size_t offset, char* buf, size_t buf_size) {
#if defined(_WIN32)
    if (!buf || buf_size == 0) return 0;
    buf[0] = '\0';
    const char* p = static_cast<const char*>(base) + offset;
    if (!readable(p, 1)) return 0;
    __try {
        size_t i = 0;
        while (i + 1 < buf_size) {
            char c = p[i];
            if (c == '\0') break;
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) {
                // not a printable ASCII run
                if (i == 0) return 0;
                break;
            }
            buf[i++] = c;
            if (!readable(p + i, 1)) break;
        }
        buf[i] = '\0';
        return i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        buf[0] = '\0';
        return 0;
    }
#else
    (void)base; (void)offset; (void)buf; (void)buf_size;
    return 0;
#endif
}

} // namespace vxprobe
