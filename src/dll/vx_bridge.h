#pragma once

// Real-game bridge for VxDll.dll.  All functions are safe to call from the
// worker thread.  They never crash the host on a bad pointer.

#define _WIN32_WINNT 0x0A00
#include <windows.h>

#include <string>
#include <vector>

namespace vxb {

struct ScanResult {
    void* module_base = nullptr;
    size_t module_size = 0;
    void* lua_state_candidate = nullptr;
    int lua_state_confidence = 0;  // 0..100
    void* game_ptr = nullptr;
    int game_confidence = 0;
    void* players_ptr = nullptr;
    int players_confidence = 0;
    void* local_player_ptr = nullptr;
    int local_player_confidence = 0;
    void* character_ptr = nullptr;
    int character_confidence = 0;
    void* humanoid_ptr = nullptr;
    int humanoid_confidence = 0;
    double walkspeed = 0.0;
    bool walkspeed_ok = false;
    int walkspeed_confidence = 0;
    std::string reason;
    std::string evidence;  // multi-line detail
};

// Run a safe scan and return the result.  Does not modify Vortex memory.
ScanResult scan();

// Dump the live Lua state (registry, globals, string table, guard function).
std::string dump_lua();

// Format a scan result as a diagnostic log.
std::string format_diag(const ScanResult& r, unsigned long pid);

// Write the diagnostic log to <dir>\diag.txt (clearing it first).
void write_diag(const std::wstring& dir, const ScanResult& r, unsigned long pid);

// Returns true if <dir>\diag.trigger exists (and deletes it).
bool consume_diag_trigger(const std::wstring& dir);

// Returns true if <dir>\dump_lua.trigger exists (and deletes it).
bool consume_dump_lua_trigger(const std::wstring& dir);

}  // namespace vxb