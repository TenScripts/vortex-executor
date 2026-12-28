#include "injector_core.h"

#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace vxinject {
namespace {

std::wstring lower_wide(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

std::wstring base_name(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

std::wstring widen_ascii(const char* s) {
    std::wstring w;
    if (!s) return w;
    while (*s) w.push_back(static_cast<unsigned char>(*s++));
    return w;
}

std::string win_error_text(DWORD e) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Windows error %lu", static_cast<unsigned long>(e));
    return buf;
}

struct RemoteModule {
    std::wstring name;  // lower-case base name
    uintptr_t base;
};

bool remote_modules(HANDLE process, std::vector<RemoteModule>* out) {
    out->clear();
    HMODULE mods[2048];
    DWORD needed = 0;
    if (!EnumProcessModulesEx(process, mods, sizeof(mods), &needed, LIST_MODULES_ALL)) {
        // Fall back to the default list on systems that reject LIST_MODULES_ALL.
        if (!EnumProcessModules(process, mods, sizeof(mods), &needed)) return false;
    }
    DWORD count = needed / sizeof(HMODULE);
    if (count > 2048) count = 2048;
    for (DWORD i = 0; i < count; ++i) {
        wchar_t name[MAX_PATH + 2] = {};
        if (!GetModuleBaseNameW(process, mods[i], name, MAX_PATH)) continue;
        out->push_back({lower_wide(name), reinterpret_cast<uintptr_t>(mods[i])});
    }
    return !out->empty();
}

uintptr_t remote_base_for(const std::vector<RemoteModule>& mods, const std::wstring& module_name) {
    std::wstring want = lower_wide(base_name(module_name));
    for (const auto& m : mods) {
        if (m.name == want) return m.base;
    }
    return 0;
}

bool resolve_import(const std::vector<RemoteModule>& remote,
                    const std::string& import_dll,
                    const char* func_name,
                    WORD ordinal,
                    uintptr_t* address,
                    std::vector<HMODULE>* loaded_local,
                    std::string* error) {
    std::wstring dll_w = widen_ascii(import_dll.c_str());
    HMODULE local = LoadLibraryExW(dll_w.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!local) local = LoadLibraryW(dll_w.c_str());
    if (!local) {
        if (error) *error = "cannot load local copy of " + import_dll + " (" + win_error_text(GetLastError()) + ")";
        return false;
    }
    loaded_local->push_back(local);

    FARPROC fn = ordinal
                     ? GetProcAddress(local, reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(ordinal)))
                     : GetProcAddress(local, func_name);
    if (!fn) {
        if (error) {
            *error = "cannot resolve " + import_dll + "!" +
                     (ordinal ? ("#" + std::to_string(ordinal)) : std::string(func_name));
        }
        return false;
    }

    // A forwarder (for example kernel32!HeapAlloc -> kernelbase!HeapAlloc)
    // returns an address in another module.  Find the module that really owns
    // the address locally, then use the same module's base in the target.
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(fn), &owner) ||
        !owner) {
        if (error) *error = "cannot find the module that owns an imported function";
        return false;
    }

    wchar_t owner_path[MAX_PATH + 2] = {};
    if (!GetModuleFileNameW(owner, owner_path, MAX_PATH)) {
        if (error) *error = "cannot get the path of a local module";
        return false;
    }

    uintptr_t remote_owner = remote_base_for(remote, base_name(owner_path));
    if (!remote_owner) {
        // Last chance: if the imported module itself is loaded in the target,
        // use its offset.  This is only valid when the local and target builds
        // of that DLL are the same, which is true for one machine.
        uintptr_t remote_dll = remote_base_for(remote, dll_w);
        if (remote_dll) {
            *address = remote_dll + (reinterpret_cast<uintptr_t>(fn) - reinterpret_cast<uintptr_t>(local));
            return true;
        }
        if (error) {
            *error = "module " + std::string(import_dll) + " is not loaded in the target process";
        }
        return false;
    }

    *address = remote_owner + (reinterpret_cast<uintptr_t>(fn) - reinterpret_cast<uintptr_t>(owner));
    return true;
}

bool apply_relocations(std::vector<unsigned char>& image,
                       uintptr_t remote_base,
                       uintptr_t preferred_base,
                       std::string* error) {
    if (remote_base == preferred_base) return true;

    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (dir.VirtualAddress == 0 || dir.Size == 0) {
        if (error) *error = "DLL has relocations stripped and cannot move from its preferred base";
        return false;
    }

    const int64_t delta = static_cast<int64_t>(remote_base) - static_cast<int64_t>(preferred_base);
    size_t offset = 0;
    while (offset + sizeof(IMAGE_BASE_RELOCATION) <= dir.Size) {
        IMAGE_BASE_RELOCATION block;
        std::memcpy(&block, image.data() + dir.VirtualAddress + offset, sizeof(block));
        if (block.SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) break;

        size_t count = (block.SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
        for (size_t i = 0; i < count; ++i) {
            WORD entry = 0;
            std::memcpy(&entry, image.data() + dir.VirtualAddress + offset +
                                    sizeof(IMAGE_BASE_RELOCATION) + i * sizeof(WORD),
                        sizeof(entry));
            WORD type = entry >> 12;
            WORD rel_off = entry & 0x0FFF;
            size_t target = static_cast<size_t>(block.VirtualAddress) + rel_off;

            if (type == IMAGE_REL_BASED_ABSOLUTE) continue;
            if (type == IMAGE_REL_BASED_DIR64) {
                if (target + sizeof(uint64_t) > image.size()) {
                    if (error) *error = "DIR64 relocation points outside the image";
                    return false;
                }
                uint64_t value = 0;
                std::memcpy(&value, image.data() + target, sizeof(value));
                value = static_cast<uint64_t>(static_cast<int64_t>(value) + delta);
                std::memcpy(image.data() + target, &value, sizeof(value));
            } else if (type == IMAGE_REL_BASED_HIGHLOW) {
                if (target + sizeof(uint32_t) > image.size()) {
                    if (error) *error = "HIGHLOW relocation points outside the image";
                    return false;
                }
                uint32_t value = 0;
                std::memcpy(&value, image.data() + target, sizeof(value));
                value = static_cast<uint32_t>(static_cast<int64_t>(value) + delta);
                std::memcpy(image.data() + target, &value, sizeof(value));
            } else if (type == IMAGE_REL_BASED_HIGH) {
                uint16_t value = 0;
                std::memcpy(&value, image.data() + target, sizeof(value));
                value = static_cast<uint16_t>(value + static_cast<int64_t>(delta >> 16));
                std::memcpy(image.data() + target, &value, sizeof(value));
            } else if (type == IMAGE_REL_BASED_LOW) {
                if (target + sizeof(uint16_t) > image.size()) {
                    if (error) *error = "LOW relocation points outside the image";
                    return false;
                }
                uint16_t value = 0;
                std::memcpy(&value, image.data() + target, sizeof(value));
                value = static_cast<uint16_t>(value + static_cast<int64_t>(delta & 0xFFFF));
                std::memcpy(image.data() + target, &value, sizeof(value));
            } else {
                if (error) *error = "unsupported relocation type " + std::to_string(type);
                return false;
            }
        }
        offset += block.SizeOfBlock;
    }
    return true;
}

bool resolve_imports(std::vector<unsigned char>& image,
                     const std::vector<RemoteModule>& remote,
                     std::vector<HMODULE>* loaded_local,
                     std::string* error) {
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return true;
    if (static_cast<size_t>(dir.VirtualAddress) + sizeof(IMAGE_IMPORT_DESCRIPTOR) > image.size()) {
        if (error) *error = "import directory is outside the image";
        return false;
    }

    size_t desc_off = dir.VirtualAddress;
    for (;;) {
        if (desc_off + sizeof(IMAGE_IMPORT_DESCRIPTOR) > image.size()) {
            if (error) *error = "unterminated import directory";
            return false;
        }
        IMAGE_IMPORT_DESCRIPTOR desc;
        std::memcpy(&desc, image.data() + desc_off, sizeof(desc));
        if (desc.Name == 0 && desc.FirstThunk == 0 && desc.OriginalFirstThunk == 0) break;

        if (desc.Name == 0 || desc.Name >= image.size()) {
            if (error) *error = "import descriptor has an invalid DLL name";
            return false;
        }
        const char* dll_name = reinterpret_cast<const char*>(image.data() + desc.Name);
        size_t dll_len = strnlen(dll_name, image.size() - desc.Name);
        if (dll_len == 0 || dll_len == image.size() - desc.Name) {
            if (error) *error = "unterminated import DLL name";
            return false;
        }
        std::string import_dll(dll_name, dll_len);

        DWORD lookup_rva = desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk;
        for (size_t i = 0;; ++i) {
            size_t lookup_off = static_cast<size_t>(lookup_rva) + i * sizeof(IMAGE_THUNK_DATA64);
            size_t iat_off = static_cast<size_t>(desc.FirstThunk) + i * sizeof(IMAGE_THUNK_DATA64);
            if (lookup_off + sizeof(IMAGE_THUNK_DATA64) > image.size() ||
                iat_off + sizeof(IMAGE_THUNK_DATA64) > image.size()) {
                if (error) *error = "import thunk is outside the image";
                return false;
            }
            IMAGE_THUNK_DATA64 thunk;
            std::memcpy(&thunk, image.data() + lookup_off, sizeof(thunk));
            if (thunk.u1.AddressOfData == 0) break;

            const char* func_name = nullptr;
            WORD ordinal = 0;
            if (IMAGE_SNAP_BY_ORDINAL64(thunk.u1.Ordinal)) {
                ordinal = static_cast<WORD>(IMAGE_ORDINAL64(thunk.u1.Ordinal));
            } else {
                size_t name_off = static_cast<size_t>(thunk.u1.AddressOfData);
                if (name_off + 2 >= image.size()) {
                    if (error) *error = "import name is outside the image";
                    return false;
                }
                func_name = reinterpret_cast<const char*>(image.data() + name_off + 2);
                if (strnlen(func_name, image.size() - (name_off + 2)) == image.size() - (name_off + 2)) {
                    if (error) *error = "unterminated import function name";
                    return false;
                }
            }

            uintptr_t resolved = 0;
            std::string why;
            if (!resolve_import(remote, import_dll, func_name, ordinal, &resolved, loaded_local, &why)) {
                if (error) *error = why;
                return false;
            }
            uint64_t value = static_cast<uint64_t>(resolved);
            std::memcpy(image.data() + iat_off, &value, sizeof(value));
        }
        desc_off += sizeof(IMAGE_IMPORT_DESCRIPTOR);
    }
    return true;
}

}  // namespace

bool enable_debug_privilege(std::string* warning) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        if (warning) *warning = "OpenProcessToken failed (" + win_error_text(GetLastError()) + ")";
        return false;
    }
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        if (warning) *warning = "LookupPrivilegeValue(SeDebugPrivilege) failed";
        CloseHandle(token);
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    DWORD err = GetLastError();
    CloseHandle(token);
    if (!ok || err == ERROR_NOT_ALL_ASSIGNED) {
        if (warning) *warning = "SeDebugPrivilege is not available; trying with the current token";
        return false;
    }
    return true;
}

std::vector<DWORD> find_processes(const std::wstring& exe_name) {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const DWORD self = GetCurrentProcessId();
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != self && _wcsicmp(pe.szExeFile, exe_name.c_str()) == 0) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

DWORD find_process(const std::wstring& exe_name) {
    std::vector<DWORD> pids = find_processes(exe_name);
    // Prefer an older process if more than one exists.
    return pids.empty() ? 0 : pids.front();
}

bool read_file_bytes(const std::wstring& path, std::vector<unsigned char>* out, std::string* error) {
    out->clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = "cannot open the DLL file (" + win_error_text(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024) {
        if (error) *error = "DLL file is empty or too large";
        CloseHandle(h);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < out->size()) {
        DWORD got = 0;
        DWORD want = static_cast<DWORD>(std::min<size_t>(out->size() - done, 0x100000));
        if (!ReadFile(h, out->data() + done, want, &got, nullptr) || got == 0) {
            if (error) *error = "cannot read the DLL file";
            CloseHandle(h);
            return false;
        }
        done += got;
    }
    CloseHandle(h);
    return true;
}

std::wstring executable_directory() {
    wchar_t path[MAX_PATH + 2] = {};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path, n);
    size_t p = s.find_last_of(L"\\/");
    return p == std::wstring::npos ? L"." : s.substr(0, p);
}

bool manual_map(DWORD pid, const std::vector<unsigned char>& dll, std::string* error) {
    if (dll.size() < sizeof(IMAGE_DOS_HEADER)) {
        if (error) *error = "file is too small to be a PE image";
        return false;
    }
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(dll.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > dll.size()) {
        if (error) *error = "not a valid PE file";
        return false;
    }
    const IMAGE_NT_HEADERS64* nt =
        reinterpret_cast<const IMAGE_NT_HEADERS64*>(dll.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (error) *error = "VxDll.dll is not a 64-bit PE image";
        return false;
    }

    const uint32_t image_size = nt->OptionalHeader.SizeOfImage;
    const uint32_t headers_size = nt->OptionalHeader.SizeOfHeaders;
    if (image_size < headers_size || image_size > 256u * 1024u * 1024u) {
        if (error) *error = "DLL has an invalid SizeOfImage";
        return false;
    }

    std::vector<unsigned char> image(image_size, 0);
    if (headers_size > dll.size()) {
        if (error) *error = "DLL headers are truncated";
        return false;
    }
    std::memcpy(image.data(), dll.data(), headers_size);

    const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const IMAGE_SECTION_HEADER& s = sections[i];
        if (s.SizeOfRawData == 0) continue;
        if (s.VirtualAddress >= image_size ||
            static_cast<uint64_t>(s.PointerToRawData) + s.SizeOfRawData > dll.size()) {
            if (error) *error = "DLL section data is outside the file";
            return false;
        }
        size_t copy = std::min<size_t>(s.SizeOfRawData, image_size - s.VirtualAddress);
        std::memcpy(image.data() + s.VirtualAddress, dll.data() + s.PointerToRawData, copy);
    }

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                     PROCESS_VM_WRITE | PROCESS_VM_READ | PROCESS_SYNCHRONIZE,
                                 FALSE, pid);
    if (!process) {
        if (error) {
            *error = "OpenProcess failed for PID " + std::to_string(pid) + " (" +
                     win_error_text(GetLastError()) + "). Vortex may be elevated or protected.";
        }
        return false;
    }

    std::vector<RemoteModule> remote;
    if (!remote_modules(process, &remote)) {
        if (error) *error = "cannot list modules in the target process (" + win_error_text(GetLastError()) + ")";
        CloseHandle(process);
        return false;
    }

    const uintptr_t preferred = static_cast<uintptr_t>(nt->OptionalHeader.ImageBase);
    uintptr_t remote_base = 0;

    // Try the preferred base first so relocations are usually unnecessary.
    void* try_base = VirtualAllocEx(process, reinterpret_cast<LPVOID>(preferred), image_size,
                                    MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (try_base) {
        remote_base = reinterpret_cast<uintptr_t>(try_base);
    } else {
        try_base = VirtualAllocEx(process, nullptr, image_size, MEM_COMMIT | MEM_RESERVE,
                                  PAGE_EXECUTE_READWRITE);
        if (!try_base) {
            if (error) *error = "VirtualAllocEx failed (" + win_error_text(GetLastError()) + ")";
            CloseHandle(process);
            return false;
        }
        remote_base = reinterpret_cast<uintptr_t>(try_base);
    }

    bool ok = apply_relocations(image, remote_base, preferred, error);
    std::vector<HMODULE> loaded_local;
    if (ok) ok = resolve_imports(image, remote, &loaded_local, error);
    for (HMODULE m : loaded_local) FreeLibrary(m);
    if (!ok) {
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    if (!WriteProcessMemory(process, reinterpret_cast<LPVOID>(remote_base), image.data(), image.size(), nullptr)) {
        if (error) *error = "WriteProcessMemory(image) failed (" + win_error_text(GetLastError()) + ")";
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    // Remote stub: rcx = hModule (thread parameter), rdx = DLL_PROCESS_ATTACH,
    // r8 = nullptr, then tail-jump to the DLL entry point.  rsp alignment at a
    // fresh thread entry is the same as at a normal function entry, so a
    // tail-jump keeps the ABI correct.
    uint8_t stub[22] = {
        0x48, 0xC7, 0xC2, 0x01, 0x00, 0x00, 0x00,  // mov rdx, 1
        0x45, 0x31, 0xC0,                          // xor r8d, r8d
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,        // mov rax, imm64
        0xFF, 0xE0                                 // jmp rax
    };
    uint64_t entry = static_cast<uint64_t>(remote_base) + nt->OptionalHeader.AddressOfEntryPoint;
    std::memcpy(stub + 12, &entry, sizeof(entry));

    void* remote_stub = VirtualAllocEx(process, nullptr, sizeof(stub), MEM_COMMIT | MEM_RESERVE,
                                       PAGE_EXECUTE_READWRITE);
    if (!remote_stub) {
        if (error) *error = "VirtualAllocEx(stub) failed (" + win_error_text(GetLastError()) + ")";
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }
    if (!WriteProcessMemory(process, remote_stub, stub, sizeof(stub), nullptr)) {
        if (error) *error = "WriteProcessMemory(stub) failed (" + win_error_text(GetLastError()) + ")";
        VirtualFreeEx(process, remote_stub, 0, MEM_RELEASE);
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    FlushInstructionCache(process, reinterpret_cast<LPCVOID>(remote_base), image_size);
    FlushInstructionCache(process, remote_stub, sizeof(stub));

    HANDLE thread = CreateRemoteThread(process, nullptr, 0,
                                       reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_stub),
                                       reinterpret_cast<LPVOID>(remote_base), 0, nullptr);
    if (!thread) {
        if (error) *error = "CreateRemoteThread failed (" + win_error_text(GetLastError()) + ")";
        VirtualFreeEx(process, remote_stub, 0, MEM_RELEASE);
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    DWORD wait = WaitForSingleObject(thread, 15000);
    DWORD exit_code = 0;
    bool got_exit = GetExitCodeThread(thread, &exit_code) != 0;
    CloseHandle(thread);
    VirtualFreeEx(process, remote_stub, 0, MEM_RELEASE);

    if (wait == WAIT_TIMEOUT) {
        if (error) *error = "DLL entry point did not return within 15 seconds";
        ok = false;
    } else if (wait != WAIT_OBJECT_0 || !got_exit || exit_code == 0) {
        if (error) *error = "DLL entry point returned FALSE (DllMain failed)";
        ok = false;
    }

    if (!ok) {
        VirtualFreeEx(process, reinterpret_cast<LPVOID>(remote_base), 0, MEM_RELEASE);
    }
    CloseHandle(process);
    return ok;
}

}  // namespace vxinject
