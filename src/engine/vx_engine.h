#pragma once

#include <cstdint>
#include <string>

namespace vx {

struct ExecResult {
    bool ok = false;
    std::string output;
    bool timed_out = false;
    double elapsed_ms = 0.0;
};

// One persistent Luau state with the executor globals installed.  It does not
// touch the Vortex engine's own Lua state, so Vortex's read-only tables and
// game threads are never modified.
class Engine {
public:
    struct Impl;  // opaque implementation detail

    Engine();
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool init(std::string* error);
    void shutdown();
    bool initialized() const;

    // Runs one source chunk.  The default timeout stops runaway loops without
    // killing the worker thread or the host process.  A call is serialized.
    ExecResult execute(const std::string& source,
                       const std::string& chunk_name = "=vortex",
                       int timeout_ms = 15000);

private:
    Impl* impl_ = nullptr;
};

}  // namespace vx
