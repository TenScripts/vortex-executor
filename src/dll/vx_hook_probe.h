#pragma once

// Small probe helpers for the instance-access guard hook.
// Uses only its own internals (memory reads via ReadProcessMemory).

#include <string>
#include <windows.h>

namespace vxb {

// Call the guard hook entry point (module_base + 0x2321420) three times
// with instance = nullptr, 0x10, and a pointer to a 64-byte buffer
// (first dword = 1).  Appends result lines to out.  Returns true always.
bool hook_self_test(std::string& out);

// Return a hex string of the 24 bytes at module_base + 0x2321420 right now.
std::string hook_patch_bytes();

}  // namespace vxb
