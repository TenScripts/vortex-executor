#pragma once

// Fixed struct offsets for Vortex 0.12.0.  These are version-specific and do
// not come from a pattern.  Keep one block per Vortex version.  Re-verify each
// value when the target build changes.

#include <cstdint>

namespace vxb {
namespace vortex_0_12_0 {

// lua_State.  lua_newstate allocates one block of 0x20250 bytes.  The returned
// lua_State* is the block start, L.  Evidence: disassembly at RVA 0x5322f90.
constexpr std::uint32_t kLuaStateTypeStatusWord = 0x00;  // mov word ptr [L], 0x0909
constexpr std::uint32_t kLuaStateStatus = 0x03;          // checked by lua_resume
constexpr std::uint32_t kLuaStateTop = 0x08;
constexpr std::uint32_t kLuaStateBase = 0x10;
constexpr std::uint32_t kLuaStateGlobal = 0x18;          // mov [L+0x18], L+0x90
constexpr std::uint32_t kLuaStateCi = 0x20;              // checked by lua_resume
constexpr std::uint32_t kLuaStateBaseCi = 0x40;          // checked by lua_resume
constexpr std::uint32_t kLuaStateNCcalls = 0x50;         // copied from argument
constexpr std::uint32_t kLuaStateThreadMetadata = 0x78;  // earlier probe note
constexpr std::uint32_t kLuaStateHeaderSize = 0x90;

// global_State lives inside the same block at L + 0x90.
constexpr std::uint32_t kGlobalStateOffsetFromLuaState = 0x90;
constexpr std::uint32_t kGlobalStateMainThread = 0x308;  // L+0x398 = main thread
constexpr std::uint32_t kGlobalStateHashSeed = 0x10;     // L+0xa0 = 0x9e3779b9
constexpr std::uint32_t kGlobalStateAllocSizeField1 = 0x58;     // L+0xe8 = 0x20250
constexpr std::uint32_t kGlobalStateAllocSizeField2 = 0x17468;  // L+0x174f8 = 0x20250
constexpr std::uint32_t kGlobalStateInitialField = 0x648;       // L+0x6d8 = 1

// Allocation block fields.
constexpr std::uint32_t kNewStateAllocSize = 0x20250;
constexpr std::uint32_t kAllocFunction = 0xb0;  // L+0xb0 = first argument
constexpr std::uint32_t kAllocUserData = 0xb8;  // L+0xb8 = second argument
constexpr std::uint32_t kZeroedFieldStart1 = 0x6f8;
constexpr std::uint32_t kZeroedFieldStart2 = 0x768;
constexpr std::uint32_t kZeroedFieldStart3 = 0x20188;

// Luau resume helpers that are not the public lua_resume entry.
constexpr std::uint32_t kLuaResumeHelperA = 0x53260c0;
constexpr std::uint32_t kLuaResumeHelperB = 0x53265d0;

// Instance field offsets (Name, ClassName, Parent, Children, Humanoid.WalkSpeed)
// are NOT verified yet.  Do not use guessed values on a live process.
constexpr bool kInstanceFieldOffsetsVerified = false;

}  // namespace vortex_0_12_0
}  // namespace vxb
