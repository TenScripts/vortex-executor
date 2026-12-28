#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace vxinject {

// Turns on SeDebugPrivilege for this process.  Failure is not fatal: the
// process may still be openable as the same user.
bool enable_debug_privilege(std::string* warning);

DWORD find_process(const std::wstring& exe_name);
std::vector<DWORD> find_processes(const std::wstring& exe_name);

bool read_file_bytes(const std::wstring& path, std::vector<unsigned char>* out, std::string* error);
std::wstring executable_directory();

// Reflectively maps an x64 DLL into pid.  Handles image sections, DIR64
// relocations and imports resolved from modules already loaded in the target.
// The DLL entry point runs once on a temporary remote thread; it must return
// TRUE.  No LoadLibrary call is made in the target process.
bool manual_map(DWORD pid, const std::vector<unsigned char>& dll, std::string* error);

}  // namespace vxinject
