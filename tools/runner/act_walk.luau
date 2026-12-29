local P = game:GetService("Players")
local lp = P.LocalPlayer
local hum = lp and lp.Character and lp.Character:FindFirstChild("Humanoid")
if hum then
  hum.WalkSpeed = 24
  print("walkspeed_set", hum.WalkSpeed)
else
  print("humanoid_missing")
end
