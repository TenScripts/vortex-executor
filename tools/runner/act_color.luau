local ws = game:GetService("Workspace")
local p = ws:FindFirstChild("TestPart")
if p then
  p.Color = {0.8, 0.2, 0.1}
  print("part_color", p.Name, p.Color[1], p.Color[2], p.Color[3])
else
  print("part_missing")
end
