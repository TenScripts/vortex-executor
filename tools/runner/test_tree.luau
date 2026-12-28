local P = game:GetService("Players")
print("Players", P.Name, P.ClassName)
local lp = P.LocalPlayer
print("LocalPlayer", lp and lp.Name, lp and lp.UserId)
local ch = lp and lp.Character
print("Character", ch and ch.Name)
local hum = ch and ch:FindFirstChild("Humanoid")
print("Humanoid", hum and hum.ClassName)
print("WalkSpeed before", hum and hum.WalkSpeed)
if hum then hum.WalkSpeed = 50 end
print("WalkSpeed after", hum and hum.WalkSpeed)
print("Workspace children", #game.Workspace:GetChildren())
