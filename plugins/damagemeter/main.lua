-- Damage meter: how much damage you deal to elites and bosses, how fast, and when they will be dead.
--
-- The reader publishes the exact life of champions, rares and bosses, so the damage is measured from how that
-- life falls from one snapshot to the next (healing, health link and regeneration are ignored). Trash is not
-- counted: its life is not read. A fight starts with the first damage and ends when nothing was hurt for a few
-- seconds. The numbers show in the "DPS" dock panel and, optionally, as a line on the screen.
--
-- Copies of a monster (an Illusionist's illusions, a guardian's clones: actor.illusion, API 12) are ignored; they
-- have life of their own and vanish with it. On a host older than API 12 they are counted like any elite.
--
-- Caveats: damage that kills is counted from the monster's last known life (overkill cannot be seen); damage
-- shared by Health Link shows on every linked monster; a monster that leaves the reader's range while hurt is
-- not counted as a kill unless it was almost dead.

local draw = d3hud.require("draw")
local fmt = d3hud.require("fmt")

d3hud.setting{ key = "window", type = "float", default = 5, min = 1, max = 15, label = "DPS window (s)",
    tooltip = "The current DPS is the damage of this many seconds, divided by them." }
d3hud.setting{ key = "ttk_window", type = "float", default = 30, min = 5, max = 120, label = "Prediction window (s)",
    tooltip = "The predicted time to kill uses the average DPS of this many seconds (or of the whole fight, if shorter), so it does not jump with every burst or pause." }
d3hud.setting{ key = "idle", type = "float", default = 4, min = 1, max = 15, label = "A fight ends after no damage for (s)" }
d3hud.setting{ key = "ttk", type = "bool", default = true, label = "Predict the time to kill the elites on the screen" }
d3hud.setting{ key = "hud", type = "bool", default = true, label = "Show the DPS on the screen",
    tooltip = "Move it and change its colours with the buttons below (the box on the screen)." }
d3hud.setting{ key = "hud_scale", type = "float", default = 1.0, min = 0.5, max = 3.0, label = "Size" }
d3hud.setting{ key = "best_dps", type = "float", default = 0, hidden = true }
d3hud.setting{ key = "best_total", type = "float", default = 0, hidden = true }

local KIND = d3hud.kind
local TRACKED = { [KIND.champion] = true, [KIND.rare] = true, [KIND.boss] = true }
local SHOW_LAST = 8   -- seconds the summary of a finished fight stays on the screen
local KILL_FRACTION = 0.15  -- an elite that vanishes below this much life, right after being hurt, was killed
local MAX_GAP = 5     -- a longer pause between snapshots restarts the measuring (reader stopped, game paused)
local BIG_STEP = 0.25   -- a loss of this share of an elite's life in one snapshot is logged (the log keeps what it was)
local odd_logged = 0    -- how many such lines were written: at most 20 per session, so a fight cannot flood the log

local seen = {}       -- id -> { hp, max, name, frac, hurt = time of the last damage }
-- The damage of the last seconds, oldest first: damage[first..last] = { t, dmg }, one entry per snapshot. Each window over it
-- (current DPS, peak, prediction) moves along and keeps its own sum. Adding up the list again for every snapshot took longer
-- and longer the longer a fight went on.
local damage, first, last = {}, 1, 0
local windows = {}    -- name -> { seconds, from, to, sum }: damage[from..to] is in the sum
local open            -- the entry of the snapshot being worked on
local fight           -- { start, last, total, kills, peak, target = {name, max} } while one is going
local last_fight      -- the summary of the last finished fight (+ ended = when)
local history = {}    -- finished fights of this session, newest last
local last_t
local state = { dps = 0, remaining = 0, elites = 0, ttk = nil }  -- what the screen and the panel show

local function add_damage(t, dmg, name, max)
    if not fight then fight = { start = t, last = t, total = 0, kills = 0, peak = 0 } end
    fight.total = fight.total + dmg
    fight.last = t
    if open then
        open.dmg = open.dmg + dmg
    else
        open = { t = t, dmg = dmg }
        last = last + 1
        damage[last] = open
    end
    if not fight.target or max > fight.target.max then fight.target = { name = name, max = max } end
end

local function forget_damage() damage, first, last, windows = {}, 1, 0, {} end

-- the damage of the last `seconds`; call it once per snapshot for every window
local function damage_within(name, seconds, t)
    local w = windows[name]
    if not w or w.seconds ~= seconds then  -- new, or the user has just changed its length
        w = { seconds = seconds, from = first, to = first - 1, sum = 0 }
        windows[name] = w
    end
    while w.to < last do
        w.to = w.to + 1
        w.sum = w.sum + damage[w.to].dmg
    end
    while w.from <= w.to and damage[w.from].t <= t - seconds do
        w.sum = w.sum - damage[w.from].dmg
        w.from = w.from + 1
    end
    if w.from > w.to then w.sum = 0 end  -- empty is 0, not what rounding has left
    return w.sum
end

local function finish(t)
    local dur = math.max(fight.last - fight.start, 0.5)
    local summary = { total = fight.total, dur = dur, dps = fight.total / dur, peak = fight.peak, kills = fight.kills,
                      name = fight.target and fmt.pretty(fight.target.name) or "?", ended = t }
    history[#history + 1] = summary
    if #history > 12 then table.remove(history, 1) end
    last_fight = summary
    if summary.dps > d3hud.get("best_dps") then d3hud.set("best_dps", summary.dps) end
    if summary.total > d3hud.get("best_total") then d3hud.set("best_total", summary.total) end
    fight = nil
end

local function update()
    local f = d3hud.frame()
    local t = f.time_ms / 1000
    if last_t and (t < last_t or t - last_t > MAX_GAP) then
        seen, fight = {}, nil
        forget_damage()
    end
    last_t = t
    open = nil

    local current, remaining, elites = {}, 0, 0
    for _, a in ipairs(d3hud.actors()) do
        if a.illusion then
            -- a copy of another monster (an Illusionist's illusion, a guardian's clone): its life is no target, and it
            -- vanishes with whatever life it has left, which would otherwise count as damage
            seen[a.id] = nil
        elseif TRACKED[a.kind] and a.hp >= 0 and a.hp_max > 0 then
            current[a.id] = true
            local s = seen[a.id]
            if s then
                local lost = s.hp - a.hp_current
                if lost > 0 and lost <= s.max * 1.01 then
                    add_damage(t, lost, a.display_name or a.name, a.hp_max)
                    s.hurt = t
                    -- a big loss in one step is worth a line in the log: it is how a copy or a phase change shows up
                    if lost > s.max * BIG_STEP and odd_logged < 20 then
                        odd_logged = odd_logged + 1
                        d3hud.log(string.format("big step: %s (id %s, %s) lost %.3g of %.3g life in one snapshot (%.0f%%), now %.3g",
                            tostring(a.display_name or a.name), tostring(a.id), tostring(a.kind_name), lost, s.max,
                            100 * lost / s.max, a.hp_current))
                    end
                end
                s.hp, s.max, s.frac, s.name = a.hp_current, a.hp_max, a.hp, a.display_name or a.name
            else
                seen[a.id] = { hp = a.hp_current, max = a.hp_max, frac = a.hp, name = a.display_name or a.name, hurt = -1e9 }
            end
            if a.hp > 0 and d3hud.world_to_screen(a.x, a.y, a.height) then  -- alive and on the screen
                remaining = remaining + a.hp_current
                elites = elites + 1
            end
        end
    end

    -- an elite that is gone: killed if it was almost dead and had just been hurt; its last life is the final blow
    for id, s in pairs(seen) do
        if not current[id] then
            if s.frac <= KILL_FRACTION and t - s.hurt < 2 then
                if s.hp > 0 then
                    add_damage(t, s.hp, s.name, s.max)
                    if s.hp > s.max * BIG_STEP and odd_logged < 20 then
                        odd_logged = odd_logged + 1
                        d3hud.log(string.format("big kill: %s (id %s) left with %.3g of %.3g life and counted as dead", tostring(s.name),
                            tostring(id), s.hp, s.max))
                    end
                end
                if fight then fight.kills = fight.kills + 1 end
            end
            seen[id] = nil
        end
    end

    local window, tw = d3hud.get("window"), d3hud.get("ttk_window")
    local sum, sum1, tsum = damage_within("dps", window, t), damage_within("peak", 1, t), damage_within("ttk", tw, t)
    local oldest = t - math.max(15, tw)  -- as far back as a window can reach when the user makes it longer
    while first <= last and damage[first].t < oldest do
        damage[first] = nil
        first = first + 1
    end
    if fight then
        fight.peak = math.max(fight.peak, sum1)
        state.dps = sum / math.max(1, math.min(window, t - fight.start))
        if t - fight.last > d3hud.get("idle") then
            finish(t)
            state.dps = 0
        end
    else
        state.dps = 0
    end
    state.remaining, state.elites = remaining, elites

    -- the prediction uses a long average, not the short DPS window, and the DPS is smoothed on top so that it
    -- moves slowly; the pauses between packs count too (they are part of how fast the fight goes)
    local ttk_dps = 0
    if fight then
        ttk_dps = tsum / math.max(1, math.min(tw, t - fight.start))
        local k = 1 - math.exp(-(t - (state.smooth_t or t)) / 4)
        state.smooth_dps = state.smooth_dps and (state.smooth_dps + (ttk_dps - state.smooth_dps) * k) or ttk_dps
        state.smooth_t = t
    else
        state.smooth_dps, state.smooth_t = nil, nil
    end
    local pdps = state.smooth_dps or 0
    state.ttk = (d3hud.get("ttk") and fight and pdps > 0 and remaining > 0) and remaining / pdps or nil
    state.t = t
end

d3hud.on("snapshot", update)

local function lines()
    local out = {}
    if fight then
        out[#out + 1] = string.format("DPS %s/s   peak %s/s   this fight %s in %s", fmt.big(state.dps), fmt.big(fight.peak),
            fmt.big(fight.total), fmt.dur(math.max(fight.last - fight.start, 0)))
        if state.ttk then
            out[#out + 1] = string.format("%d elite%s on the screen: %s of life left, about %s to go", state.elites,
                state.elites == 1 and "" or "s", fmt.big(state.remaining), fmt.dur(state.ttk))
        end
    elseif last_fight and state.t and state.t - last_fight.ended < SHOW_LAST then
        out[#out + 1] = string.format("%s: %s in %s (%s/s)%s", last_fight.name, fmt.big(last_fight.total), fmt.dur(last_fight.dur),
            fmt.big(last_fight.dps), last_fight.kills > 0 and string.format(", %d killed", last_fight.kills) or "")
    end
    return out
end

-- the DPS lines on the screen: a box the user can move (Settings > Plugins) and give another look
d3hud.box{
    id = "dps", title = "DPS", x = 0.40, y = 0.12,
    draw = function(x, y)
        if not d3hud.get("hud") then return end
        local out = lines()
        if #out == 0 then return end
        local scale = d3hud.get("hud_scale")
        local top, width = y, 0
        for _, text in ipairs(out) do
            local w, h = d3hud.text_size(text, scale)
            draw.shadowed(x, y, draw.WHITE, text, scale)
            width = math.max(width, w)
            y = y + h + 2
        end
        return width, y - top - 2
    end,
}

-- the dock panel: "DPS"
d3hud.panel{
    id = "dps", title = "DPS",
    draw = function(ui)
        if not fight then ui.text_disabled("no fight right now") end
        for _, text in ipairs(lines()) do ui.text(text) end
        ui.separator_text("Records")
        ui.text(string.format("best DPS %s/s     most damage in a fight %s", fmt.big(d3hud.get("best_dps")),
            fmt.big(d3hud.get("best_total"))))
        ui.separator_text("Fights this session")
        if #history == 0 then ui.text_disabled("none yet") end
        for i = #history, 1, -1 do
            local h = history[i]
            ui.text(string.format("%s   %s in %s   %s/s   peak %s/s%s", h.name, fmt.big(h.total), fmt.dur(h.dur), fmt.big(h.dps),
                fmt.big(h.peak), h.kills > 0 and string.format("   %d killed", h.kills) or ""))
        end
        if ui.button("clear the session") then history, last_fight = {}, nil end
        ui.same_line()
        if ui.button("reset the records") then
            d3hud.set("best_dps", 0)
            d3hud.set("best_total", 0)
        end
    end,
}
