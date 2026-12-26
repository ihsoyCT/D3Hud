-- Necromancer: a ring around every corpse your skills can use (Corpse Explosion, Corpse Lance, Devour, Revive).
--
-- These are not the dead monsters themselves: the game drops an actor of its own for each usable corpse
-- (`P6_Necro_Corpse_Flesh`, kind ground_effect, found with `D3Hud.Reader --nearby`) and removes it the moment the corpse is
-- used, so every one in the list can still be used.

local draw = d3hud.require("draw")

d3hud.setting{ key = "color", type = "color", default = 0x40FFB0, label = "Colour" }
d3hud.setting{ key = "opacity", type = "int", default = 220, min = 20, max = 255, label = "Opacity (0..255)" }
d3hud.setting{ key = "radius", type = "float", default = 2.5, min = 0.5, max = 15, label = "Ring radius (game units)" }
d3hud.setting{ key = "thickness", type = "float", default = 2.5, min = 1, max = 8, label = "Line thickness (px)" }
d3hud.setting{ key = "hide_on_map", type = "bool", default = true, label = "Hide while the big map is open" }

local CORPSE = "p6_necro_corpse_flesh"
local NECROMANCER = 5  -- d3hud.player().class_id
local SEGMENTS = 16
local COS, SIN = {}, {}
for i = 0, SEGMENTS do
    COS[i], SIN[i] = math.cos(i * 2 * math.pi / SEGMENTS), math.sin(i * 2 * math.pi / SEGMENTS)
end

local corpses = {}  -- this snapshot's: { x, y, height }

d3hud.on("snapshot", function()
    corpses = {}
    -- another player's Necromancer leaves corpses too, which are of no use to any other class (class 0: not known)
    local player = d3hud.player()
    if player and player.class_id ~= NECROMANCER and player.class_id ~= 0 then return end
    for _, a in ipairs(d3hud.actors()) do
        if a.kind == d3hud.kind.ground_effect and string.lower(a.name) == CORPSE then
            corpses[#corpses + 1] = { x = a.x, y = a.y, height = a.height }
        end
    end
end)

d3hud.on("frame", function()
    if #corpses == 0 then return end
    if d3hud.get("hide_on_map") and d3hud.frame().ui.big_map then return end
    local argb = draw.argb(d3hud.get("color"), d3hud.get("opacity"))
    local radius, thick = d3hud.get("radius"), d3hud.get("thickness")
    for _, c in ipairs(corpses) do
        local px, py
        for i = 0, SEGMENTS do
            local sx, sy = d3hud.world_to_screen(c.x + COS[i] * radius, c.y + SIN[i] * radius, c.height)
            if sx and px then d3hud.draw_line(px, py, sx, sy, argb, thick) end
            px, py = sx, sy  -- nil off the screen: the next segment is not joined to it
        end
    end
end)
