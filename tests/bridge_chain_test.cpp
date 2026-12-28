#include "vx_engine.h"
#include <cstdio>
#include <string>

int main() {
  vx::Engine e; std::string err;
  if (!e.init(&err)) { std::printf("init fail: %s\n", err.c_str()); return 2; }
  int fails = 0;
  auto check = [&](bool c, const char* w){ if(c) std::printf("  PASS  %s\n",w); else { ++fails; std::printf("  FAIL  %s\n",w);} };
  const char* s = R"VX(
local P = game:GetService("Players")
local lp = P.LocalPlayer
local ch = lp.Character
local hum = ch:FindFirstChild("Humanoid")
print("ws_before", hum.WalkSpeed)
hum.WalkSpeed = 50
print("ws_after", hum.WalkSpeed)
print("children", #ch:GetChildren())
print("find", ch:FindFirstChild("Humanoid") == hum)
print("svc", game:GetService("Players") == P)
)VX";
  auto r = e.execute(s);
  std::string o = r.output;
  check(r.ok, "script runs");
  check(o.find("ws_before") != std::string::npos, "read WalkSpeed");
  check(o.find("ws_after 50") != std::string::npos, "write WalkSpeed + read back");
  check(o.find("children") != std::string::npos, "GetChildren");
  check(o.find("find true") != std::string::npos, "FindFirstChild");
  check(o.find("svc true") != std::string::npos, "GetService(Players)");
  e.shutdown();
  std::printf(fails==0 ? "ALL BRIDGE CHAIN TESTS PASSED\n" : "BRIDGE CHAIN TESTS FAILED: %d\n", fails);
  return fails==0 ? 0 : 1;
}
