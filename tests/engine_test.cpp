// Host test for the engine code that is also linked into VxDll.dll.
// It runs on Linux (local/CI) and on Windows (CI) without a GPU.

#include "vx_engine.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

int g_failures = 0;

void check(bool condition, const char* what, const std::string& detail = std::string()) {
    if (condition) {
        std::printf("  PASS  %s\n", what);
    } else {
        ++g_failures;
        std::printf("  FAIL  %s\n", what);
        if (!detail.empty()) std::printf("        got: %s\n", detail.c_str());
    }
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

std::string one_line(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    if (out.size() > 900) out = out.substr(0, 900) + "...";
    return out;
}

}  // namespace

int main() {
    vx::Engine engine;
    std::string init_error;
    if (!engine.init(&init_error)) {
        std::printf("FAILED to initialize engine: %s\n", init_error.c_str());
        return 2;
    }

    {
        std::printf("test: basic executor globals\n");
        const char* script = R"VX(
print("hello")
warn("careful", 42)
local name, ver = identifyexecutor()
print("executor", name, ver)
getgenv().shared_value = 10
print("shared", getgenv().shared_value)
local loader = loadstring("return 6 * 7")
print("loadstring", loader())
print("typeof", typeof(loader), type(game), type(Instance.new))
)VX";
        auto r = engine.execute(script);
        check(r.ok, "script returns no error", one_line(r.output));
        check(contains(r.output, "hello\n"), "print writes the message", one_line(r.output));
        check(contains(r.output, "[WARN] careful 42\n"), "warn writes a warning line", one_line(r.output));
        check(contains(r.output, "executor Vortex 0.12.0\n"), "identifyexecutor returns name and version", one_line(r.output));
        check(contains(r.output, "shared 10\n"), "getgenv returns a writable shared table", one_line(r.output));
        check(contains(r.output, "loadstring 42\n"), "loadstring compiles and returns a function", one_line(r.output));
        check(contains(r.output, "typeof function table function\n"), "globals have the expected types", one_line(r.output));
    }

    {
        std::printf("test: getgenv persists between runs\n");
        auto r = engine.execute("print(\"again\", getgenv().shared_value)");
        check(r.ok, "second run succeeds", one_line(r.output));
        check(contains(r.output, "again 10\n"), "value from the first run is still present", one_line(r.output));
    }

    {
        std::printf("test: game, services and Instance\n");
        const char* script = R"VX(
local Players = game:GetService("Players")
print("service", Players.Name, Players.ClassName, Players == game:GetService("Players"))
local list = Players:GetPlayers()
print("players", #list, list[1] and list[1].Name, list[1] and list[1].UserId)
print("localplayer", Players.LocalPlayer and Players.LocalPlayer.Name)
local ws = game:GetService("Workspace")
local part = Instance.new("Part")
part.Name = "VortexPart"
part.Size = "mock"
part.Parent = ws
print("part", part.Name, part.ClassName, part.Parent.Name, part:IsA("Part"), part:IsA("BasePart"), part:IsA("Instance"))
print("full", part:GetFullName())
print("find", ws:FindFirstChild("VortexPart") == part, game:FindFirstChild("VortexPart", true) == part)
local folder = Instance.new("Folder", ws)
local child = Instance.new("Part")
child.Name = "Child"
child.Parent = folder
print("desc", #ws:GetChildren(), #ws:GetDescendants(), folder:FindFirstChild("Child") == child)
local c = folder:Clone()
print("clone", c.Name, c:GetChildren()[1] and c:GetChildren()[1].Name, c:GetChildren()[1] ~= child)
child.Parent = nil
print("detach", #folder:GetChildren(), child.Parent == nil)
part:Destroy()
print("destroy", ws:FindFirstChild("VortexPart") == nil)
local custom = game:GetService("RunService")
print("otherservice", custom.Name, custom.ClassName, game:GetService("RunService") == custom)
print("tostring", tostring(part), tostring(Players))
)VX";
        auto r = engine.execute(script);
        check(r.ok, "game script succeeds", one_line(r.output));
        check(contains(r.output, "service Players Players true\n"), "GetService returns one cached Players service", one_line(r.output));
        check(contains(r.output, "players 1 LocalPlayer 1\n"), "Players:GetPlayers returns the mock player", one_line(r.output));
        check(contains(r.output, "localplayer LocalPlayer\n"), "Players.LocalPlayer points at the player", one_line(r.output));
        check(contains(r.output, "part VortexPart Part Workspace true true true\n"), "Instance.new creates a usable Part", one_line(r.output));
        check(contains(r.output, "full Workspace.VortexPart\n"), "parenting updates GetFullName", one_line(r.output));
        check(contains(r.output, "find true true\n"), "FindFirstChild works with and without recursion", one_line(r.output));
        check(contains(r.output, "desc 2 3 true\n"), "GetChildren and GetDescendants update", one_line(r.output));
        check(contains(r.output, "clone Folder Child true\n"), "Clone copies children", one_line(r.output));
        check(contains(r.output, "detach 0 true\n"), "setting Parent to nil detaches", one_line(r.output));
        check(contains(r.output, "destroy true\n"), "Destroy detaches from the parent", one_line(r.output));
        check(contains(r.output, "otherservice RunService RunService true\n"), "unknown services are cached instances", one_line(r.output));
        check(contains(r.output, "tostring VortexPart Players\n"), "__tostring uses the instance name", one_line(r.output));
    }

    {
        std::printf("test: runtime errors are contained\n");
        auto r = engine.execute("print(\"before\")\nerror(\"boom\")\nprint(\"after\")");
        check(!r.ok, "error() makes the run fail", one_line(r.output));
        check(contains(r.output, "before\n"), "output before the error is kept", one_line(r.output));
        check(contains(r.output, "[error]") && contains(r.output, "boom"), "error text is reported", one_line(r.output));
        check(!contains(r.output, "after\n"), "statements after the error do not run", one_line(r.output));

        auto r2 = engine.execute("print(\"still alive\")");
        check(r2.ok && contains(r2.output, "still alive\n"), "next run works after a runtime error", one_line(r2.output));
    }

    {
        std::printf("test: syntax and loadstring errors are contained\n");
        auto r = engine.execute("this is not luau !!!");
        check(!r.ok, "syntax error fails the run", one_line(r.output));
        check(contains(r.output, "[error]"), "syntax error is reported", one_line(r.output));

        auto r2 = engine.execute(R"VX(
local fn, err = loadstring("return )")
print("load", fn, type(err))
print("ok", err ~= nil and #err > 0)
)VX");
        check(r2.ok, "loadstring with bad source returns nil and an error", one_line(r2.output));
        check(contains(r2.output, "load\tfunction") == false, "bad chunk does not return a function", one_line(r2.output));
        check(contains(r2.output, "load nil string\nok true"), "loadstring returns nil and an error string", one_line(r2.output));

        auto r3 = engine.execute("error({})");
        check(!r3.ok && contains(r3.output, "[error]"), "non-string error objects are contained", one_line(r3.output));

        auto r4 = engine.execute("print(\"after bad chunks\")");
        check(r4.ok && contains(r4.output, "after bad chunks\n"), "engine still runs after bad chunks", one_line(r4.output));
    }

    {
        std::printf("test: repeated runs with alternating errors\n");
        bool all_ok = true;
        for (int i = 0; i < 60; ++i) {
            if (i % 2 == 0) {
                auto r = engine.execute("print(\"run " + std::to_string(i) + "\")");
                if (!r.ok || !contains(r.output, "run " + std::to_string(i))) all_ok = false;
            } else {
                auto r = engine.execute("error(\"expected error " + std::to_string(i) + "\")");
                if (r.ok || !contains(r.output, "expected error " + std::to_string(i))) all_ok = false;
            }
        }
        check(all_ok, "60 alternating good and bad runs all behave");
        auto r = engine.execute("print(\"final\")");
        check(r.ok && contains(r.output, "final\n"), "engine is stable after 60 runs", one_line(r.output));
    }

    {
        std::printf("test: runaway loop timeout\n");
        auto start = std::chrono::steady_clock::now();
        auto r = engine.execute("while true do end", "=timeout", 250);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();
        check(!r.ok, "infinite loop fails instead of hanging", one_line(r.output));
        check(r.timed_out || contains(r.output, "timed out"), "timeout is reported", one_line(r.output));
        check(ms < 4000, "timeout interrupts the script promptly");

        auto r2 = engine.execute("print(\"recovered\")");
        check(r2.ok && contains(r2.output, "recovered\n"), "engine works after a timeout", one_line(r2.output));
    }

    {
        std::printf("test: blocked process-escape functions\n");
        auto r = engine.execute(R"VX(
print("io", io, "os.exit", os.exit, "dofile", dofile, "require", require)
print("clock", type(os.clock), "time", type(os.time))
)VX");
        check(r.ok, "inspection of removed globals succeeds", one_line(r.output));
        check(contains(r.output, "io nil os.exit nil dofile nil require nil\n"), "unsafe libraries are removed", one_line(r.output));
        check(contains(r.output, "clock function time function\n"), "safe os helpers stay available", one_line(r.output));
    }

    engine.shutdown();
    std::printf(g_failures == 0 ? "ALL ENGINE TESTS PASSED\n" : "ENGINE TESTS FAILED: %d\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
