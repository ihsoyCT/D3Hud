-- Paragon experience gained, worked out from the two numbers the game has: the paragon level and the experience that is
-- still missing for the next one.
local paragon = {}

-- The reader copies the numbers one after the other while the game changes them, so a reading can be wrong for a moment: the
-- new level with the old experience, half of a large number, something that is not there. A reading counts once those after
-- it have agreed with it for this long.
local SETTLE_MS = 500

-- local gained = paragon.counter(), then for every snapshot: total = gained(d3hud.player()), the experience gained since
-- the first call (up to about a second ago). A nil player (none is read right now) is fine.
--
-- Within a level the gain is what the missing experience fell by. With a new level the rest of the old one was gained, and
-- what already went into the new one. How much a level takes is not known, but a higher level never takes less than a lower
-- one, so it takes at least the most that was ever missing. The total is therefore never too high, and only a little too
-- low: mostly when a lot of experience comes at once before the first level-up it sees.
function paragon.counter()
    local total = 0
    local level, missing                    -- the last reading that counts
    local lost = false                      -- nobody was read since then
    local next_level, next_missing, since   -- the one that counts next, if nothing disagrees with it
    local least, least_level = 0, 0         -- a level from least_level on takes at least this much

    local function count(l, m)
        if l == level and m <= missing then
            total = total + missing - m
        elseif level then
            local up = l - level
            -- many levels at once are a big reward; after a pause they are another character (season, hardcore)
            if up > 0 and (up <= 3 or not lost) then
                total = total + missing + (up - 1) * least + math.max(0, least - m)
            end
        end
        level, missing, lost = l, m, false
        if m > least or l < least_level then least, least_level = m, l end
    end

    return function(p)
        local l, m = 0, 0
        if p then l, m = p.paragon, p.paragon_xp_to_next end
        if l <= 0 or m <= 0 then  -- nobody there, or not all of it was read
            next_level, lost = nil, true
            return total
        end
        local now = d3hud.frame().time_ms
        if l ~= next_level or m > next_missing or now < since then
            next_level, next_missing, since = l, m, now  -- disagrees with the one before, which is forgotten
        elseif now - since >= SETTLE_MS then
            count(next_level, next_missing)
            next_missing, since = m, now
        end
        return total
    end
end

return paragon
