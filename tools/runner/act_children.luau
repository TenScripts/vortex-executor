local ws = game:GetService("Workspace")
local kids = ws:GetChildren()
local names = {}
for i = 1, #kids do names[#names + 1] = kids[i].Name end
print("workspace_children", #kids, table.concat(names, ","))
