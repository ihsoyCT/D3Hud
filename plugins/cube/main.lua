-- Kanai's Cube: the powers that are active right now (weapon, armor, jewelry and, when you have unlocked it, the
-- universal slot) in a box on the screen that shows only while the inventory is open.
--
-- The reader finds them in the game's memory (core/Cube.h) and updates them about once a second, so changing a power in
-- the cube shows up within a second or two. An empty fourth slot is not shown (it may not be unlocked yet).

local draw = d3hud.require("draw")

if not d3hud.cube then
    d3hud.log("this host is too old for the cube (needs API 13)", "error")
    return
end

d3hud.setting{ key = "inv_box", type = "bool", default = true, label = "Show the box while the inventory is open",
    tooltip = "Move it and change its colours with the buttons below (the box on the screen)." }
d3hud.setting{ key = "scale", type = "float", default = 1.3, min = 0.7, max = 3.0, label = "Box size" }

local SLOTS = { { "weapon", "Weapon" }, { "armor", "Armor" }, { "jewelry", "Jewelry" }, { "universal", "Universal" } }
local TITLE_RGB, LABEL_RGB, NAME_RGB, EMPTY_RGB = 0xE8C070, 0xB8B0A0, 0xFF8C19, 0x807868  -- legendary orange for the names

d3hud.box{
    id = "cube", title = "Kanai's Cube (inventory)", x = 0.03, y = 0.12,
    draw = function(x, y)
        if not draw.inventory_shown("inv_box") then return end
        local c = d3hud.cube()
        if not c then return end
        local scale = d3hud.get("scale")
        local small = scale * 0.8
        local top = y
        local line_h = draw.line_height(scale)
        local widest = 0

        draw.shadowed(x, y, draw.argb(TITLE_RGB, 255), "Kanai's Cube", small)
        widest = d3hud.text_size("Kanai's Cube", small)
        y = y + line_h + 2

        -- the label column, then the names; the universal slot only once something is in it
        local label_w = 0
        local rows = {}
        for _, slot in ipairs(SLOTS) do
            local name = c[slot[1]]
            if name or slot[1] ~= "universal" then
                rows[#rows + 1] = { label = slot[2], name = name }
                label_w = math.max(label_w, (d3hud.text_size(slot[2], small)))
            end
        end
        local gap = 10 * scale
        for _, row in ipairs(rows) do
            draw.shadowed(x, y + 1, draw.argb(LABEL_RGB, 255), row.label, small)
            local text = row.name or "-"
            draw.shadowed(x + label_w + gap, y, draw.argb(row.name and NAME_RGB or EMPTY_RGB, 255), text, scale)
            widest = math.max(widest, label_w + gap + d3hud.text_size(text, scale))
            y = y + line_h + 2
        end
        return widest, y - top - 2
    end,
}
