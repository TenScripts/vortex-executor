local Players = game:GetService("Players")
local ws = game:GetService("Workspace")
local lp = Players.LocalPlayer
local ch = lp and lp.Character
local hum = ch and ch:FindFirstChild("Humanoid")
local t0 = os.clock()
local n = 0
local parts = 0
local colors = 0
while os.clock() - t0 < 58 do
    n += 1
    pcall(function()
        local kids = ws:GetChildren()
        parts += #kids
        for i = 1, #kids do
            local k = kids[i]
            local _ = k.Name
            local _ = k.ClassName
            pcall(function() local _ = k.Size end)
        end
    end)
    pcall(function()
        local kids = ws:GetChildren()
        if #kids > 0 then
            local p = kids[(n % #kids) + 1]
            if p then
                pcall(function() p.Color = Color3.fromRGB((n * 37) % 255, 0, 0) colors += 1 end)
            end
        end
    end)
    pcall(function()
        if hum then
            local _ = hum.WalkSpeed
            hum.WalkSpeed = 16 + (n % 8)
        end
    end)
end
print("activity_done", n, "parts_seen", parts, "colors", colors, "workspace_children", #ws:GetChildren())
