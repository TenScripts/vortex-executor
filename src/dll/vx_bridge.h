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

// Returns true if <dir>\dump_hook.trigger exists (and deletes it).
bool consume_dump_hook_trigger(const std::wstring& dir);

// Hook the instance-access guard at module_base + 0x2321420.  Returns true on success.
bool install_instance_hook(uintptr_t module_base);
bool uninstall_instance_hook();
bool instance_hook_installed();
void set_instance_hook_enabled(bool on);
bool instance_hook_enabled();
// Write the hook buffer address metadata to <dir>\hook_meta.txt so VxRun can read it.
void publish_hook_meta(const std::wstring& dir);
// Format the captured hook entries (counts per type code + up to 200 entries).
std::string dump_hook();
// Consume <dir>\hook.enable / hook.disable triggers.  Returns 1 if enabled, -1 if disabled, 0 if none.
int consume_hook_toggle(const std::wstring& dir);
// Scan the module for references to the guard jump table (RVA 0x54a1640).
std::string scan_jump_table_xrefs(uintptr_t module_base, size_t module_size);

// Property getter hook at module_base + 0x23ffd00 (rcx=instance, rdx=descriptor, r8=arg3).
bool install_property_hook(uintptr_t module_base);
bool uninstall_property_hook();
bool property_hook_installed();
void set_property_hook_enabled(bool on);
bool property_hook_enabled();

// Sample RIP of every thread of this process: samples times, interval_ms apart.
// Writes <dir>\rip_histogram.txt with the top 40 module RVAs.
void sample_rip_histogram(const std::wstring& dir, unsigned samples, unsigned interval_ms);

// Scan live process memory for BasePart/class instances and read fields.
std::string world_probe(const std::wstring& dir);
std::string dump_parts(const std::wstring& dir);

// Returns true if <dir>\dump_parts.trigger exists (and deletes it).
bool consume_dump_parts_trigger(const std::wstring& dir);

}  // namespace vxb
