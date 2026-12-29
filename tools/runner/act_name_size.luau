local ws = game:GetService("Workspace")
local p = ws:FindFirstChild("TestPart")
if not p then
  p = Instance.new("Part")
  p.Name = "TestPart"
  p.Parent = ws
end
p.Size = {4, 1, 2}
print("part_name", p.Name, "part_size", p.Size[1], p.Size[2], p.Size[3])
