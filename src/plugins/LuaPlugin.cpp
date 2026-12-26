#include "LuaPlugin.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>

// Lua is compiled as C++ (CMakeLists.txt): its errors are C++ exceptions, so destructors run when a Lua error
// passes through our bindings (with a C build the error is a longjmp, which skips them and crashed here).
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#pragma warning(push, 0)
#include "lstate.h"  // lua_State::allowhook, see BudgetHook
#pragma warning(pop)

#include "MonsterAffixes.h"
#include "Paths.h"
#include "PlayerData.h"
#include "Wallet.h"

namespace d3hud {

namespace {

const std::string* g_current = nullptr;

// Marks plugin code as running for the length of a scope.
struct PluginScope {
    explicit PluginScope(const std::string* name) : prev(g_current) { g_current = name; }
    ~PluginScope() { g_current = prev; }
    PluginScope(const PluginScope&) = delete;
    PluginScope& operator=(const PluginScope&) = delete;
    const std::string* prev;
};

constexpr size_t kMaxScriptBytes = 1u << 20;
constexpr size_t kManifestMemory = 1u << 20;  // Lua heap for plugin.lua
constexpr size_t kMaxText = 4096;             // the longest text of a setting or an input field
constexpr int kBudgetStep = 1000;             // instructions from one look at the budget to the next

bool ReadScript(const std::filesystem::path& path, std::string& out) {
    File f = OpenFile(path, L"rb");
    if (f == nullptr) return false;
    char buf[4096];
    out.clear();
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) {
        out.append(buf, n);
        if (out.size() > kMaxScriptBytes) return false;
    }
    return true;
}

struct EventName {
    const char* name;
    d3h_event_type type;
};
constexpr EventName kEvents[] = {
    {"frame", D3H_EVENT_FRAME},
    {"snapshot", D3H_EVENT_SNAPSHOT},
    {"drop", D3H_EVENT_DROP},
    {"inventory_open", D3H_EVENT_INVENTORY_OPEN},
    {"inventory_close", D3H_EVENT_INVENTORY_CLOSE},
    {"world_change", D3H_EVENT_WORLD_CHANGE},
    {"item_hover", D3H_EVENT_ITEM_HOVER},
    {"hotkey", D3H_EVENT_HOTKEY},
    {"setting_changed", D3H_EVENT_SETTING_CHANGED},
};

constexpr const char* kSettingTypes[] = {"bool", "int", "float", "color", "string", "choice", nullptr};

}  // namespace

const std::string* CurrentPluginName() { return g_current; }

// The Lua heap with a hard cap, so a runaway script cannot eat the overlay's memory.
static void* LuaAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* h = static_cast<LuaHeap*>(ud);
    if (ptr == nullptr) osize = 0;
    if (nsize == 0) {
        if (ptr != nullptr) {
            h->used -= osize;
            free(ptr);
        }
        return nullptr;
    }
    if (h->used - osize + nsize > h->limit) return nullptr;
    void* p = realloc(ptr, nsize);
    if (p != nullptr) h->used = h->used - osize + nsize;
    return p;
}

// ---- the d3hud.* functions -------------------------------------------------------------------

struct LuaBinding {
    static LuaPlugin* Self(lua_State* L) { return static_cast<LuaPlugin*>(lua_touserdata(L, lua_upvalueindex(1))); }

    // Runs every kBudgetStep instructions on whatever thread of the plugin is busy: a new coroutine inherits the hook, and the
    // extra space that leads to the plugin. So all of them together have one budget.
    static void BudgetHook(lua_State* L, lua_Debug*) {
        LuaPlugin* p = *static_cast<LuaPlugin**>(lua_getextraspace(L));
        p->spent_ += lua_gethookcount(L);
        if (p->spent_ < LuaPlugin::kInstructionBudget) return;
        // Used up: every further instruction is one too many, or a pcall of the plugin's own could catch the error and go on.
        lua_sethook(L, BudgetHook, LUA_MASKCOUNT, 1);
        // Lua calls no hook while one runs, and this one does not return: without this the handler of an xpcall, or the
        // __close of a coroutine that dies of the error, would run without any budget.
        L->allowhook = 1;
        luaL_error(L, "script used too many instructions (endless loop?)");
    }

    // setmetatable (the original is the upvalue) without finalizers: Lua runs those with hooks off, so nothing could stop one.
    static int SetMetatable(lua_State* L) {
        if (lua_istable(L, 2)) {
            lua_pushliteral(L, "__gc");
            if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "__gc is not available to plugins");
            lua_pop(L, 1);
        }
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
        return lua_gettop(L);
    }

    static void SetNum(lua_State* L, const char* k, double v) {
        lua_pushnumber(L, v);
        lua_setfield(L, -2, k);
    }
    static void SetBool(lua_State* L, const char* k, bool v) {
        lua_pushboolean(L, v);
        lua_setfield(L, -2, k);
    }
    static void SetStr(lua_State* L, const char* k, const char* v) {
        lua_pushstring(L, v);
        lua_setfield(L, -2, k);
    }

    static int Log(lua_State* L) {
        const char* msg = luaL_checkstring(L, 1);
        static const char* const levels[] = {"info", "warn", "error", nullptr};
        const int level = luaL_checkoption(L, 2, "info", levels);
        Self(L)->host_.log(level, msg);
        return 0;
    }

    static int Frame(lua_State* L) {
        d3h_frame f{};
        f.size = sizeof(f);
        Self(L)->host_.get_frame(&f);
        lua_createtable(L, 0, 20);
        SetNum(L, "frame_index", static_cast<double>(f.frame_index));
        SetNum(L, "time_ms", f.time_ms);
        SetNum(L, "player_x", f.player_pos.x);
        SetNum(L, "player_y", f.player_pos.y);
        SetNum(L, "player_heading", f.player_heading);
        SetNum(L, "world_sno", f.world_sno);
        SetNum(L, "actor_count", f.actor_count);
        SetNum(L, "item_count", f.item_count);
        SetNum(L, "effect_count", f.effect_count);
        SetNum(L, "skill_count", f.skill_count);
        SetNum(L, "passive_count", f.passive_count);
        SetNum(L, "hovered_item", f.hovered_item >= 0 ? f.hovered_item + 1 : 0);  // 1-based, 0 = none
        SetNum(L, "screen_w", f.screen_w);
        SetNum(L, "screen_h", f.screen_h);
        SetNum(L, "rift_progress", f.rift_progress);
        SetNum(L, "rift_timer_fraction", f.rift_timer_fraction);
        SetNum(L, "stash_tab", f.stash_tab);
        lua_createtable(L, 0, 8);
        SetBool(L, "inventory", (f.ui_flags & D3H_UI_INVENTORY) != 0);
        SetBool(L, "stash", (f.ui_flags & D3H_UI_STASH) != 0);
        SetBool(L, "salvage", (f.ui_flags & D3H_UI_SALVAGE) != 0);
        SetBool(L, "big_map", (f.ui_flags & D3H_UI_BIG_MAP) != 0);
        SetBool(L, "minimap", (f.ui_flags & D3H_UI_MINIMAP) != 0);
        SetBool(L, "rift", (f.ui_flags & D3H_UI_RIFT) != 0);
        SetBool(L, "greater_rift", (f.ui_flags & D3H_UI_GREATER_RIFT) != 0);
        lua_setfield(L, -2, "ui");
        return 1;
    }

    static const char* KindName(int32_t k) {
        static const char* const names[] = {"player", "trash", "champion", "rare", "minion", "boss", "pylon", "shrine",
                                            "chest", "globe", "ground_item", "portal", "pylon_spawn", "rift_orb",
                                            "rift_orb_tiered", "ground_effect"};
        return k >= 0 && k < static_cast<int32_t>(std::size(names)) ? names[k] : "unknown";
    }

    // The actor as a Lua table: everything the snapshot knows about it.
    static void PushActor(lua_State* L, const d3h_actor& a, const d3h_frame& f) {
        lua_createtable(L, 0, 26);
        SetNum(L, "id", static_cast<double>(a.id));
        SetNum(L, "x", a.pos.x);
        SetNum(L, "y", a.pos.y);
        SetNum(L, "dist", std::hypot(a.pos.x - f.player_pos.x, a.pos.y - f.player_pos.y));  // world units from the player
        SetNum(L, "heading", a.heading);
        SetNum(L, "height", a.height_above_player);  // above the player's feet, for world_to_screen (API 14)
        SetNum(L, "hp", a.hp_fraction);  // 0..1, -1 = not read
        SetNum(L, "hp_current", a.hp_current);
        SetNum(L, "hp_max", a.hp_max);
        SetNum(L, "kind", a.kind);
        SetStr(L, "kind_name", KindName(a.kind));
        SetNum(L, "rarity", a.rarity);
        SetNum(L, "flags", a.flags);
        SetBool(L, "ancient", (a.flags & D3H_FLAG_ANCIENT) != 0);
        SetBool(L, "primal", (a.flags & D3H_FLAG_PRIMAL) != 0);
        SetBool(L, "bonus", (a.flags & D3H_FLAG_BONUS) != 0);
        SetBool(L, "unidentified", (a.flags & D3H_FLAG_UNIDENTIFIED) != 0);
        SetBool(L, "used", (a.flags & D3H_FLAG_USED) != 0);  // pylon / shrine already clicked
        SetBool(L, "illusion", (a.flags & D3H_FLAG_ILLUSION) != 0);  // elite or boss that is only a copy (API 12)
        SetStr(L, "name", a.name);
        SetStr(L, "display_name", a.display_name[0] != '\0' ? a.display_name : a.name);
        SetStr(L, "type_name", a.type_name[0] != '\0' ? a.type_name : a.name);  // the monster type, also for a rare (API 11)  // the English name ("Risen"); the internal name when unknown (API 11)
        SetNum(L, "affix_mask", a.affix_mask);
        lua_createtable(L, 0, 0);  // affixes: keys ("molten"), in the order of d3hud.affixes
        lua_createtable(L, 0, 0);  // affix_names: as the game shows them
        int n = 0;
        for (size_t i = 0; i < kMonsterAffixCount; ++i) {
            if ((a.affix_mask & (1u << i)) == 0) continue;
            lua_pushstring(L, kMonsterAffixes[i].name);
            lua_rawseti(L, -2, ++n);
            lua_pushstring(L, kMonsterAffixes[i].key);
            lua_rawseti(L, -3, n);
        }
        // lua_setfield resolves its index before it pops the value: stack is [actor, affixes, affix_names],
        // so -3 is the actor, and after the pop (-2) it is the actor again
        lua_setfield(L, -3, "affix_names");
        lua_setfield(L, -2, "affixes");
    }

    // d3hud.actor(i) -> table or nil (1-based)
    static int Actor(lua_State* L) {
        const lua_Integer i = luaL_checkinteger(L, 1);
        d3h_actor a{};
        a.size = sizeof(a);
        d3h_frame f{};
        f.size = sizeof(f);
        if (i < 1 || !Self(L)->host_.get_actor(static_cast<uint32_t>(i - 1), &a)) return 0;
        Self(L)->host_.get_frame(&f);
        PushActor(L, a, f);
        return 1;
    }

    // d3hud.actors() -> array of actor tables: every actor of the current snapshot
    static int Actors(lua_State* L) {
        const d3h_host& h = Self(L)->host_;
        d3h_frame f{};
        f.size = sizeof(f);
        h.get_frame(&f);
        lua_createtable(L, static_cast<int>(f.actor_count), 0);
        for (uint32_t i = 0; i < f.actor_count; ++i) {
            d3h_actor a{};
            a.size = sizeof(a);
            if (!h.get_actor(i, &a)) break;
            PushActor(L, a, f);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
        }
        return 1;
    }

    // d3hud.effects() -> array of the player's running buffs and cooldowns:
    //   { sno, name, code, kind = "buff" | "cooldown", stacks, duration, remaining, elapsed, fraction, timed }
    // seconds of game time; fraction = remaining / duration (1 just started, 0 about to end); `timed` is false
    // while the host does not know the game clock yet (remaining / elapsed / fraction are then 0).
    static int Effects(lua_State* L) {
        const d3h_host& h = Self(L)->host_;
        d3h_frame f{};
        f.size = sizeof(f);
        h.get_frame(&f);
        lua_createtable(L, static_cast<int>(f.effect_count), 0);
        for (uint32_t i = 0; i < f.effect_count; ++i) {
            d3h_effect e{};
            e.size = sizeof(e);
            if (!h.get_effect(i, &e)) break;
            lua_createtable(L, 0, 10);
            lua_pushinteger(L, e.sno);  // integers print as such ("266258", not "266258.0")
            lua_setfield(L, -2, "sno");
            SetStr(L, "name", e.name);
            SetStr(L, "code", e.code);
            SetStr(L, "kind", e.kind == D3H_EFFECT_COOLDOWN ? "cooldown" : "buff");
            lua_pushinteger(L, e.stacks);
            lua_setfield(L, -2, "stacks");
            lua_pushinteger(L, e.slot);
            lua_setfield(L, -2, "slot");
            SetNum(L, "duration", e.duration);
            SetNum(L, "remaining", e.remaining);
            SetNum(L, "elapsed", e.elapsed);
            SetNum(L, "fraction", e.duration > 0.f ? e.remaining / e.duration : 0.0);
            SetBool(L, "timed", e.timed != 0);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
        }
        return 1;
    }

    // d3hud.wallet() -> { gold, blood_shards, reusable_parts, arcane_dust, veiled_crystal, deaths_breath, forgotten_soul,
    // khanduran_rune, caldeum_nightshade, arreat_war_tapestry, corrupted_angel_flesh, westmarch_holy_water,
    // primordial_ashes, greater_rift_keystone, vial_of_putridness, idol_of_terror, heart_of_fright, leorics_regret } (whole numbers), or nil while the reader has not found the counters.
    static int Wallet(lua_State* L) {
        d3h_wallet w{};
        w.size = sizeof(w);
        if (!Self(L)->host_.get_wallet(&w) || !w.valid) return 0;
        lua_createtable(L, 0, 2 + static_cast<int>(w.material_count));
        lua_pushinteger(L, static_cast<lua_Integer>(w.gold));
        lua_setfield(L, -2, "gold");
        lua_pushinteger(L, w.blood_shards);
        lua_setfield(L, -2, "blood_shards");
        for (uint32_t i = 0; i < w.material_count && i < D3H_MATERIAL_SLOTS; ++i) {
            lua_pushinteger(L, w.materials[i]);
            lua_setfield(L, -2, MaterialKey(static_cast<int>(i)));
        }
        return 1;
    }

    // d3hud.cube() -> { weapon, armor, jewelry, universal (the item names of the powers active in Kanai's Cube; a key is
    // absent for an empty slot), count (how many are filled) }, or nil while the reader has not found the cube data.
    static int Cube(lua_State* L) {
        d3h_cube c{};
        c.size = sizeof(c);
        if (!Self(L)->host_.get_cube(&c) || !c.valid) return 0;
        static const char* const kSlot[D3H_CUBE_SLOTS] = {"weapon", "armor", "jewelry", "universal"};
        lua_createtable(L, 0, D3H_CUBE_SLOTS + 1);
        int count = 0;
        for (int i = 0; i < D3H_CUBE_SLOTS; ++i) {
            if (c.gbid[i] == 0xFFFFFFFFu) continue;
            ++count;
            char fallback[D3H_NAME_LEN];
            snprintf(fallback, sizeof(fallback), "Item %08X", c.gbid[i]);  // a name the table does not know
            SetStr(L, kSlot[i], c.name[i][0] ? c.name[i] : fallback);
        }
        SetNum(L, "count", count);
        return 1;
    }

    // d3hud.player() -> the player's own numbers, or nil while the reader has not read them:
    //   { class, class_id, level, paragon, paragon_points, highest_solo_rift, highest_unlocked_rift, last_rift_level,
    //     life, life_max, life_regen, resources = { { type, name, current, max, regen }, ... } (one per resource the class has),
    //     xp_to_next, paragon_xp_to_next (what is still missing: falls while you play), strength, dexterity, intelligence,
    //     vitality, armor, resist_all, resist = { physical, fire, lightning, cold, poison, arcane }, attack_speed,
    //     move_speed (1.65 = 65% faster), cooldown_reduction (0.32 = 32%), gold_find, magic_find }
    static int Player(lua_State* L) {
        d3h_player p{};
        p.size = sizeof(p);
        if (!Self(L)->host_.get_player(&p) || !p.valid) return 0;
        lua_createtable(L, 0, 36);
        SetStr(L, "class", HeroClassName(static_cast<HeroClass>(p.hero_class)));
        SetNum(L, "class_id", p.hero_class);
        SetNum(L, "level", p.level);
        SetNum(L, "paragon", p.paragon_level);
        SetNum(L, "paragon_points", p.paragon_points_free);
        SetNum(L, "highest_solo_rift", p.highest_solo_rift);
        SetNum(L, "highest_unlocked_rift", p.highest_unlocked_rift);
        SetNum(L, "last_rift_level", p.last_rift_level);
        SetNum(L, "life", p.life);
        SetNum(L, "life_max", p.life_max);
        SetNum(L, "life_regen", p.life_regen);
        lua_createtable(L, 2, 0);
        int n = 0;
        for (int i = 0; i < 2; ++i) {
            if (p.resource_type[i] == 255) continue;
            lua_createtable(L, 0, 5);
            SetNum(L, "type", p.resource_type[i]);
            SetStr(L, "name", ResourceName(p.resource_type[i]).c_str());
            SetNum(L, "current", p.resource[i]);
            SetNum(L, "max", p.resource_max[i]);
            SetNum(L, "regen", p.resource_regen[i]);
            lua_rawseti(L, -2, ++n);
        }
        lua_setfield(L, -2, "resources");
        SetNum(L, "xp_to_next", p.xp_to_next);
        SetNum(L, "paragon_xp_to_next", p.paragon_xp_to_next);
        SetNum(L, "strength", p.strength);
        SetNum(L, "dexterity", p.dexterity);
        SetNum(L, "intelligence", p.intelligence);
        SetNum(L, "vitality", p.vitality);
        SetNum(L, "armor", p.armor);
        SetNum(L, "resist_all", p.resist_all);
        static const char* const kTypes[6] = {"physical", "fire", "lightning", "cold", "poison", "arcane"};
        lua_createtable(L, 0, 6);
        for (int i = 0; i < 6; ++i) SetNum(L, kTypes[i], p.resist[i]);
        lua_setfield(L, -2, "resist");
        SetNum(L, "attack_speed", p.attack_speed);
        SetNum(L, "move_speed", p.move_speed);
        SetNum(L, "cooldown_reduction", p.cooldown_reduction);
        SetNum(L, "gold_find", p.gold_find);
        SetNum(L, "magic_find", p.magic_find);
        SetNum(L, "deaths", p.deaths);
        return 1;
    }

    // The game's resource ids that were seen live (Demon Hunter); others are named by number.
    static std::string ResourceName(int type) {
        if (type == 5) return "Hatred";
        if (type == 6) return "Discipline";
        return "Resource " + std::to_string(type);
    }

    // d3hud.skills() -> array of the equipped skills, actives and passives:
    //   { sno, name, code, rune (0 none, 1..5), rune_letter ("" or "A".."E"), passive, on_cooldown, cooldown_duration,
    //     cooldown_remaining, timed } (seconds of game time; the action bar slot is not known)
    static int Skills(lua_State* L) {
        const d3h_host& h = Self(L)->host_;
        d3h_frame f{};
        f.size = sizeof(f);
        h.get_frame(&f);
        lua_createtable(L, static_cast<int>(f.skill_count), 0);
        for (uint32_t i = 0; i < f.skill_count; ++i) {
            d3h_skill k{};
            k.size = sizeof(k);
            if (!h.get_skill(i, &k)) break;
            lua_createtable(L, 0, 10);
            lua_pushinteger(L, k.sno);
            lua_setfield(L, -2, "sno");
            SetStr(L, "name", k.name);
            SetStr(L, "code", k.code);
            lua_pushinteger(L, k.rune);
            lua_setfield(L, -2, "rune");
            const char letter[2] = {k.rune >= 1 && k.rune <= 5 ? static_cast<char>('A' + k.rune - 1) : '\0', '\0'};
            SetStr(L, "rune_letter", letter);
            SetBool(L, "passive", k.passive != 0);
            SetBool(L, "on_cooldown", k.on_cooldown != 0);
            SetNum(L, "cooldown_duration", k.cooldown_duration);
            SetNum(L, "cooldown_remaining", k.cooldown_remaining);
            SetBool(L, "timed", k.timed != 0);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
        }
        return 1;
    }

    // d3hud.passives() -> array of the powers on the character without a timer (passive skills, legendary item and gem powers,
    // set bonuses, event buffs): { sno, name, code, slot, stacks }. A power can appear once per icon slot; stacks are in the
    // slot that holds them (Squirt's Necklace keeps 10 in slot 5).
    static int Passives(lua_State* L) {
        const d3h_host& h = Self(L)->host_;
        d3h_frame f{};
        f.size = sizeof(f);
        h.get_frame(&f);
        lua_createtable(L, static_cast<int>(f.passive_count), 0);
        for (uint32_t i = 0; i < f.passive_count; ++i) {
            d3h_passive k{};
            k.size = sizeof(k);
            if (!h.get_passive(i, &k)) break;
            lua_createtable(L, 0, 5);
            lua_pushinteger(L, k.sno);
            lua_setfield(L, -2, "sno");
            SetStr(L, "name", k.name);
            SetStr(L, "code", k.code);
            lua_pushinteger(L, k.slot);
            lua_setfield(L, -2, "slot");
            lua_pushinteger(L, k.stacks);
            lua_setfield(L, -2, "stacks");
            lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
        }
        return 1;
    }

    // d3hud.health() -> how well the reader sees the game: { ok, actors, records, attributes, inventory, player, ui, scenes,
    // wallet (each "unknown" | "ok" | "degraded" | "missing"), actors_seen, actors_dropped, items_dropped,
    // monsters_unresolved, items_unresolved, ui_missing, ticks_per_second }; ok = nothing is degraded or missing.
    static int Health(lua_State* L) {
        d3h_health h{};
        h.size = sizeof(h);
        if (!Self(L)->host_.get_health(&h)) return 0;
        static const char* const kSources[D3H_HEALTH_SOURCES] = {"actors",   "records", "attributes", "inventory",
                                                                 "player",   "ui",      "scenes",     "wallet"};
        static const char* const kStates[4] = {"unknown", "ok", "degraded", "missing"};
        lua_createtable(L, 0, 16);
        bool ok = true;
        for (int i = 0; i < D3H_HEALTH_SOURCES; ++i) {
            const int st = h.state[i] >= 0 && h.state[i] < 4 ? h.state[i] : 0;
            ok = ok && st <= 1;
            SetStr(L, kSources[i], kStates[st]);
        }
        SetBool(L, "ok", ok);
        SetNum(L, "actors_seen", h.actors_seen);
        SetNum(L, "actors_dropped", h.actors_dropped);
        SetNum(L, "items_dropped", h.items_dropped);
        SetNum(L, "monsters_unresolved", h.monsters_unresolved);
        SetNum(L, "items_unresolved", h.items_unresolved);
        SetNum(L, "ui_missing", h.ui_missing);
        SetNum(L, "ticks_per_second", h.ticks_per_second);
        return 1;
    }

    static int Item(lua_State* L) {
        const lua_Integer i = luaL_checkinteger(L, 1);
        d3h_item it{};
        it.size = sizeof(it);
        if (i < 1 || !Self(L)->host_.get_item(static_cast<uint32_t>(i - 1), &it)) return 0;
        lua_createtable(L, 0, 14);
        SetNum(L, "id", static_cast<double>(it.id));
        SetNum(L, "sno", it.sno);
        SetNum(L, "rarity", it.rarity);
        SetNum(L, "verdict", it.verdict);
        SetNum(L, "flags", it.flags);
        SetNum(L, "location", it.location);
        SetNum(L, "grid_x", it.grid_x);
        SetNum(L, "grid_y", it.grid_y);
        SetNum(L, "height", it.height);
        SetNum(L, "augment_rank", it.augment_rank);
        SetNum(L, "stack", it.stack);
        SetStr(L, "name", it.name);
        SetStr(L, "type_name", it.type_name);
        return 1;
    }

    // d3hud.world_to_screen(x, y [, height]) -> sx, sy  (nil when off screen)
    static int WorldToScreenFn(lua_State* L) {
        const d3h_vec2 w{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
        d3h_vec2 out{};
        if (!Self(L)->host_.world_to_screen(w, static_cast<float>(luaL_optnumber(L, 3, 0.0)), &out)) return 0;
        lua_pushnumber(L, out.x);
        lua_pushnumber(L, out.y);
        return 2;
    }

    // d3hud.text_size(text [, scale]) -> width, height in pixels
    static int TextSize(lua_State* L) {
        const d3h_vec2 v = Self(L)->host_.text_size(luaL_checkstring(L, 1), static_cast<float>(luaL_optnumber(L, 2, 1.0)));
        lua_pushnumber(L, v.x);
        lua_pushnumber(L, v.y);
        return 2;
    }

    static int DrawText(lua_State* L) {
        const d3h_vec2 pos{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
        const auto color = static_cast<d3h_color>(luaL_checkinteger(L, 3));
        const char* text = luaL_checkstring(L, 4);
        const float scale = static_cast<float>(luaL_optnumber(L, 5, 1.0));
        Self(L)->host_.draw_text(D3H_LAYER_OVERLAY, pos, color, text, scale);
        return 0;
    }

    // d3hud.require("draw"): a shared library from plugins/lib/draw.lua, run once per plugin in the plugin's
    // sandbox. Only plain names: no paths, so a plugin cannot load anything but the shipped libraries.
    static int Require(lua_State* L) {
        LuaPlugin* p = Self(L);
        const char* name = luaL_checkstring(L, 1);
        const size_t n = strlen(name);
        if (n == 0 || n > 32 || strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_") != n)
            return luaL_error(L, "library names are lowercase letters, digits and '_'");
        lua_rawgeti(L, LUA_REGISTRYINDEX, p->libsRef_);
        lua_getfield(L, -1, name);
        if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) return luaL_error(L, "library '%s' requires itself", name);
        if (!lua_isnil(L, -1)) return 1;  // loaded before
        lua_pop(L, 1);
        // C++ objects must be gone before anything that can raise a Lua error (longjmp skips destructors)
        bool found = false;
        int rc = LUA_OK;
        {
            std::string source;
            found = ReadScript(p->libDir_ / std::filesystem::path(std::string(name) + ".lua"), source);
            if (found) {
                const std::string chunk = std::string("@lib/") + name + ".lua";
                rc = luaL_loadbufferx(L, source.data(), source.size(), chunk.c_str(), "t");
            }
        }
        if (!found) return luaL_error(L, "library '%s' not found", name);
        if (rc != LUA_OK) return lua_error(L);
        lua_rawgeti(L, LUA_REGISTRYINDEX, p->envRef_);
        lua_setupvalue(L, -2, 1);
        lua_pushboolean(L, 0);  // marks "loading", to catch a library that requires itself
        lua_setfield(L, -3, name);
        lua_call(L, 0, 1);  // an error propagates to the caller; the instruction budget of the call applies
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name);
        return 1;
    }

    // d3hud.on("frame", function(ev) ... end)
    static int On(lua_State* L) {
        LuaPlugin* p = Self(L);
        const char* name = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        int type = 0;
        for (const EventName& e : kEvents)
            if (!strcmp(name, e.name)) type = e.type;
        if (type == 0) return luaL_error(L, "unknown event '%s'", name);
        lua_rawgeti(L, LUA_REGISTRYINDEX, p->handlersRef_);
        lua_rawgeti(L, -1, type);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_createtable(L, 4, 0);
            lua_pushvalue(L, -1);
            lua_rawseti(L, -3, type);
        }
        lua_pushvalue(L, 2);
        lua_rawseti(L, -2, static_cast<lua_Integer>(lua_rawlen(L, -2)) + 1);
        if (std::find(p->subscribed_.begin(), p->subscribed_.end(), type) == p->subscribed_.end()) {
            p->subscribed_.push_back(type);
            (void)p->TellHost(name, [p, type] {
                p->host_.subscribe(type, &LuaPlugin::EventTrampoline, p);
                return true;  // cannot be refused
            });
        }
        return 0;
    }

    // One call of one event handler; runs protected, because building the event's table needs memory.
    struct EventCall {
        LuaPlugin* plugin;
        const d3h_event* ev;
        lua_Integer handler;
    };
    static int CallHandler(lua_State* L) {
        const EventCall& c = *static_cast<const EventCall*>(lua_touserdata(L, 1));
        lua_rawgeti(L, LUA_REGISTRYINDEX, c.plugin->handlersRef_);
        lua_rawgeti(L, -1, c.ev->type);
        lua_rawgeti(L, -1, c.handler);
        lua_createtable(L, 0, 4);
        for (const EventName& e : kEvents)
            if (e.type == c.ev->type) SetStr(L, "type", e.name);
        SetNum(L, "index", c.ev->index >= 0 ? c.ev->index + 1 : 0);
        SetNum(L, "value", static_cast<double>(c.ev->value));
        if (c.ev->text != nullptr) SetStr(L, "text", c.ev->text);
        lua_call(L, 1, 0);
        return 0;
    }

    static const char* StrField(lua_State* L, int t, const char* k) {
        lua_getfield(L, t, k);
        const char* s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;
        lua_pop(L, 1);  // the string stays alive in the table
        return s;
    }
    static double NumField(lua_State* L, int t, const char* k, double def) {
        lua_getfield(L, t, k);
        const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : lua_isboolean(L, -1) ? lua_toboolean(L, -1) : def;
        lua_pop(L, 1);
        return v;
    }

    // d3hud.setting{ key=, type=, label=, tooltip=, default=, min=, max=, choices={...}, hidden= }
    static int Setting(lua_State* L) {
        LuaPlugin* p = Self(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        const char* key = StrField(L, 1, "key");
        const char* typeName = StrField(L, 1, "type");
        if (key == nullptr || typeName == nullptr) return luaL_error(L, "setting needs key and type");
        int type = 0;
        for (int i = 0; kSettingTypes[i] != nullptr; ++i)
            if (!strcmp(typeName, kSettingTypes[i])) type = i + 1;
        if (type == 0) return luaL_error(L, "setting '%s': unknown type '%s'", key, typeName);
        d3h_setting_desc d{};
        d.size = sizeof(d);
        d.key = key;
        d.type = type;
        d.label = StrField(L, 1, "label");
        d.tooltip = StrField(L, 1, "tooltip");
        d.min = NumField(L, 1, "min", 0);
        d.max = NumField(L, 1, "max", 0);
        d.def = NumField(L, 1, "default", 0);
        if (type == D3H_SETTING_CHOICE) d.def -= 1;  // Lua indexes are 1-based
        d.def_string = StrField(L, 1, "default");
        if (type != D3H_SETTING_STRING) d.def_string = nullptr;
        if (NumField(L, 1, "hidden", 0) != 0) d.flags |= D3H_SETTING_HIDDEN;
        std::string choices;
        if (type == D3H_SETTING_CHOICE) {
            lua_getfield(L, 1, "choices");
            if (lua_istable(L, -1)) {
                for (lua_Integer i = 1;; ++i) {
                    lua_rawgeti(L, -1, i);
                    const char* c = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
                    if (c == nullptr) {
                        lua_pop(L, 1);
                        break;
                    }
                    choices += c;
                    choices += '\0';
                    lua_pop(L, 1);
                }
                d.min = 0;
                d.max = std::max<double>(0, static_cast<double>(std::count(choices.begin(), choices.end(), '\0')) - 1);
            }
            lua_pop(L, 1);
            choices += '\0';
            d.choices = choices.c_str();
        }
        if (!p->host_.define_setting(&d)) return luaL_error(L, "setting '%s' was rejected by the host", key);
        p->settingTypes_[key] = type;
        return 0;
    }

    static int Get(lua_State* L) {
        LuaPlugin* p = Self(L);
        const char* key = luaL_checkstring(L, 1);
        const auto it = p->settingTypes_.find(key);
        if (it == p->settingTypes_.end()) return luaL_error(L, "unknown setting '%s' (define it first)", key);
        const d3h_host& h = p->host_;
        bool ok = false;
        switch (it->second) {
            case D3H_SETTING_BOOL: { d3h_bool v = 0; ok = h.get_bool(key, &v); lua_pushboolean(L, v != 0); break; }
            case D3H_SETTING_INT: { int32_t v = 0; ok = h.get_int(key, &v); lua_pushinteger(L, v); break; }
            case D3H_SETTING_CHOICE: { int32_t v = 0; ok = h.get_int(key, &v); lua_pushinteger(L, v + 1); break; }
            case D3H_SETTING_FLOAT: { float v = 0; ok = h.get_float(key, &v); lua_pushnumber(L, v); break; }
            case D3H_SETTING_COLOR: { d3h_color v = 0; ok = h.get_color(key, &v); lua_pushinteger(L, v); break; }
            default: {
                std::string buf(kMaxText + 1, '\0');
                ok = h.get_string(key, buf.data(), buf.size());
                lua_pushstring(L, buf.c_str());
                break;
            }
        }
        if (!ok) return luaL_error(L, "setting '%s' could not be read", key);
        return 1;
    }

    static int Set(lua_State* L) {
        LuaPlugin* p = Self(L);
        const char* key = luaL_checkstring(L, 1);
        const auto it = p->settingTypes_.find(key);
        if (it == p->settingTypes_.end()) return luaL_error(L, "unknown setting '%s' (define it first)", key);
        switch (it->second) {
            case D3H_SETTING_BOOL: (void)p->host_.set_value(key, lua_toboolean(L, 2) ? 1.0 : 0.0); break;
            case D3H_SETTING_CHOICE: (void)p->host_.set_value(key, luaL_checknumber(L, 2) - 1.0); break;
            case D3H_SETTING_STRING: (void)p->host_.set_string(key, luaL_checkstring(L, 2)); break;
            default: (void)p->host_.set_value(key, luaL_checknumber(L, 2)); break;
        }
        return 0;
    }

    // d3hud.page{ id=, title=, group=, order=, draw=function(ui) ... end }
    static int Page(lua_State* L) {
        LuaPlugin* p = Self(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        const char* id = StrField(L, 1, "id");
        const char* title = StrField(L, 1, "title");
        if (id == nullptr || title == nullptr) return luaL_error(L, "page needs id and title");
        lua_getfield(L, 1, "draw");
        if (!lua_isfunction(L, -1)) return luaL_error(L, "page '%s' needs a draw function", id);
        d3h_page_desc d{};
        d.size = sizeof(d);
        const char* group = StrField(L, 1, "group");
        d.order = static_cast<int32_t>(NumField(L, 1, "order", 1000));
        d.draw = &LuaPlugin::PageTrampoline;
        d.user = KeepDrawFunction(L, p);
        // the strings are copied: Lua's own may be gone when the host is told
        const auto call = [p, d, id = std::string(id), title = std::string(title), group = std::string(group != nullptr ? group : "Plugins")]() mutable {
            d.id = id.c_str();
            d.title = title.c_str();
            d.group = group.c_str();
            return p->host_.register_page(&d) != 0;
        };
        if (!p->TellHost(std::format("page '{}'", id), call)) return luaL_error(L, "page '%s' was rejected by the host", id);
        return 0;
    }

    // The draw function on top of the stack (popped), as the context the host hands back to a trampoline.
    static LuaPlugin::PageCtx* KeepDrawFunction(lua_State* L, LuaPlugin* p) {
        auto ctx = std::make_unique<LuaPlugin::PageCtx>();
        ctx->plugin = p;
        ctx->ref = luaL_ref(L, LUA_REGISTRYINDEX);
        p->pages_.push_back(std::move(ctx));
        return p->pages_.back().get();
    }

    // d3hud.panel{ id=, title=, width=, height=, draw=function(ui) ... end }: a dock panel (hover peek, pin, drag)
    static int Panel(lua_State* L) {
        LuaPlugin* p = Self(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        const char* id = StrField(L, 1, "id");
        const char* title = StrField(L, 1, "title");
        if (id == nullptr || title == nullptr) return luaL_error(L, "panel needs id and title");
        lua_getfield(L, 1, "draw");
        if (!lua_isfunction(L, -1)) return luaL_error(L, "panel '%s' needs a draw function", id);
        d3h_panel_desc d{};
        d.size = sizeof(d);
        d.draw = &LuaPlugin::PageTrampoline;  // a panel draws like a page: draw(ui)
        d.user = KeepDrawFunction(L, p);
        d.default_w = static_cast<float>(NumField(L, 1, "width", 0));
        d.default_h = static_cast<float>(NumField(L, 1, "height", 0));
        const auto call = [p, d, id = std::string(id), title = std::string(title)]() mutable {
            d.id = id.c_str();
            d.title = title.c_str();
            return p->host_.register_panel(&d) != 0;
        };
        if (!p->TellHost(std::format("panel '{}'", id), call)) return luaL_error(L, "panel '%s' was rejected by the host", id);
        return 0;
    }

    // d3hud.box{ id=, title=, x=, y=, [fill=, fill_alpha=, border=, border_alpha=, padding=,] draw=function(x, y) ... return w, h end }:
    // a place on the screen the user can move around, with a fill and border the host draws (colours the user can change).
    // draw gets the top left corner of the content in pixels, draws relative to it with draw_text / draw_rect / ... and
    // returns the room it used (nothing: nothing to show right now). x, y = the default corner, 0..1 of the screen.
    static int Box(lua_State* L) {
        LuaPlugin* p = Self(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        const char* id = StrField(L, 1, "id");
        const char* title = StrField(L, 1, "title");
        if (id == nullptr || title == nullptr) return luaL_error(L, "box needs id and title");
        lua_getfield(L, 1, "draw");
        if (!lua_isfunction(L, -1)) return luaL_error(L, "box '%s' needs a draw function", id);
        d3h_box_desc d{};
        d.size = sizeof(d);
        d.draw = &LuaPlugin::BoxTrampoline;
        d.user = KeepDrawFunction(L, p);
        d.default_x = static_cast<float>(std::clamp(NumField(L, 1, "x", 0.4), 0.0, 1.0));
        d.default_y = static_cast<float>(std::clamp(NumField(L, 1, "y", 0.3), 0.0, 1.0));
        // the suggested look: fill / border are 0xRRGGBB with an opacity 0..255 (like the colour settings and the draw library)
        lua_getfield(L, 1, "fill");
        const bool hasFill = lua_isnumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "border");
        const bool hasBorder = lua_isnumber(L, -1);
        lua_pop(L, 1);
        const auto argb = [&](const char* color, const char* alpha, double defaultAlpha) {
            const auto a = static_cast<uint32_t>(std::clamp(NumField(L, 1, alpha, defaultAlpha), 0.0, 255.0));
            return (a << 24) | (static_cast<uint32_t>(NumField(L, 1, color, 0)) & 0xFFFFFFu);
        };
        if (hasFill) {
            d.flags |= D3H_BOX_FILL_SET;
            d.fill = argb("fill", "fill_alpha", 130);
        }
        if (hasBorder) {
            d.flags |= D3H_BOX_BORDER_SET;
            d.border = argb("border", "border_alpha", 160);
        }
        d.padding = static_cast<float>(NumField(L, 1, "padding", 0));
        const auto call = [p, d, id = std::string(id), title = std::string(title)]() mutable {
            d.id = id.c_str();
            d.title = title.c_str();
            return p->host_.register_box(&d) != 0;
        };
        if (!p->TellHost(std::format("box '{}'", id), call)) return luaL_error(L, "box '%s' was rejected by the host", id);
        return 0;
    }

    // d3hud.image("fire.png") -> { id =, w =, h = } or nil, message. The file is read by the host from this plugin's own
    // folder (a plain name, no directories); call it once at load, not every frame.
    static int Image(lua_State* L) {
        const char* name = luaL_checkstring(L, 1);
        d3h_image img{};
        img.size = sizeof(img);
        if (!Self(L)->host_.load_image(name, &img) || img.id <= 0) {
            lua_pushnil(L);
            lua_pushfstring(L, "image '%s' could not be loaded (a plain name.png in the plugin's folder, at most 2 MB and 1024 px)", name);
            return 2;
        }
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, img.id);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, img.width);
        lua_setfield(L, -2, "w");
        lua_pushinteger(L, img.height);
        lua_setfield(L, -2, "h");
        return 1;
    }

    // d3hud.draw_image(img, x, y [, w, h [, argb tint]]): the image at x, y (screen pixels); w, h default to its own size
    static int DrawImage(lua_State* L) {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, 1, "id");
        const auto id = static_cast<int32_t>(luaL_checkinteger(L, -1));
        lua_pop(L, 1);
        const double natW = NumField(L, 1, "w", 0), natH = NumField(L, 1, "h", 0);
        const auto x = static_cast<float>(luaL_checknumber(L, 2)), y = static_cast<float>(luaL_checknumber(L, 3));
        const auto w = static_cast<float>(luaL_optnumber(L, 4, natW)), h = static_cast<float>(luaL_optnumber(L, 5, natH));
        const auto tint = static_cast<d3h_color>(luaL_optinteger(L, 6, static_cast<lua_Integer>(0xFFFFFFFFu)));
        Self(L)->host_.draw_image(D3H_LAYER_OVERLAY, id, d3h_rect{x, y, x + w, y + h}, tint);
        return 0;
    }

    static d3h_color ColorArg(lua_State* L, int i) { return static_cast<d3h_color>(luaL_checkinteger(L, i)); }

    // d3hud.draw_rect(x0, y0, x1, y1, argb [, filled = true [, thickness]])
    static int DrawRect(lua_State* L) {
        const d3h_rect r{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                         static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
        const bool filled = lua_isnoneornil(L, 6) ? true : lua_toboolean(L, 6) != 0;
        Self(L)->host_.draw_rect(D3H_LAYER_OVERLAY, r, ColorArg(L, 5), filled, static_cast<float>(luaL_optnumber(L, 7, 1.0)));
        return 0;
    }

    // d3hud.draw_line(x0, y0, x1, y1, argb [, thickness])
    static int DrawLine(lua_State* L) {
        const d3h_vec2 a{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
        const d3h_vec2 b{static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
        Self(L)->host_.draw_line(D3H_LAYER_OVERLAY, a, b, ColorArg(L, 5), static_cast<float>(luaL_optnumber(L, 6, 1.0)));
        return 0;
    }

    // ---- ui.* (valid only while a page draws) ----
    static const d3h_ui& Ui(lua_State* L) {
        LuaPlugin* p = Self(L);
        if (p->ui_ == nullptr) luaL_error(L, "ui functions work only inside a page's draw function");
        return *p->ui_;
    }
    static int UiText(lua_State* L) { Ui(L).text(luaL_checkstring(L, 1)); return 0; }
    static int UiTextDisabled(lua_State* L) { Ui(L).text_disabled(luaL_checkstring(L, 1)); return 0; }
    static int UiTextColored(lua_State* L) {
        Ui(L).text_colored(static_cast<d3h_color>(luaL_checkinteger(L, 1)), luaL_checkstring(L, 2));
        return 0;
    }
    static int UiSeparator(lua_State* L) { Ui(L).separator(); return 0; }
    static int UiSeparatorText(lua_State* L) { Ui(L).separator_text(luaL_checkstring(L, 1)); return 0; }
    static int UiSameLine(lua_State* L) { Ui(L).same_line(); return 0; }
    static int UiSpacing(lua_State* L) { Ui(L).spacing(); return 0; }
    static int UiButton(lua_State* L) { lua_pushboolean(L, Ui(L).button(luaL_checkstring(L, 1)) != 0); return 1; }
    static int UiHeader(lua_State* L) { lua_pushboolean(L, Ui(L).collapsing_header(luaL_checkstring(L, 1)) != 0); return 1; }
    static int UiHovered(lua_State* L) { lua_pushboolean(L, Ui(L).is_item_hovered() != 0); return 1; }
    static int UiTooltip(lua_State* L) { Ui(L).tooltip(luaL_checkstring(L, 1)); return 0; }
    // widgets that edit a value return (changed, new value)
    static int UiCheckbox(lua_State* L) {
        d3h_bool v = lua_toboolean(L, 2);
        const bool changed = Ui(L).checkbox(luaL_checkstring(L, 1), &v) != 0;
        lua_pushboolean(L, changed);
        lua_pushboolean(L, v != 0);
        return 2;
    }
    static int UiSliderInt(lua_State* L) {
        int32_t v = static_cast<int32_t>(luaL_checkinteger(L, 2));
        const bool changed = Ui(L).slider_int(luaL_checkstring(L, 1), &v, static_cast<int32_t>(luaL_checkinteger(L, 3)),
                                              static_cast<int32_t>(luaL_checkinteger(L, 4))) != 0;
        lua_pushboolean(L, changed);
        lua_pushinteger(L, v);
        return 2;
    }
    static int UiSliderFloat(lua_State* L) {
        float v = static_cast<float>(luaL_checknumber(L, 2));
        const bool changed = Ui(L).slider_float(luaL_checkstring(L, 1), &v, static_cast<float>(luaL_checknumber(L, 3)),
                                                static_cast<float>(luaL_checknumber(L, 4)), luaL_optstring(L, 5, "%.2f")) != 0;
        lua_pushboolean(L, changed);
        lua_pushnumber(L, v);
        return 2;
    }
    static int UiColor(lua_State* L) {
        d3h_color v = static_cast<d3h_color>(luaL_checkinteger(L, 2));
        const bool changed = Ui(L).color_edit(luaL_checkstring(L, 1), &v) != 0;
        lua_pushboolean(L, changed);
        lua_pushinteger(L, v);
        return 2;
    }
    static int UiInput(lua_State* L) {
        std::string buf(kMaxText + 1, '\0');
        std::string_view(luaL_checkstring(L, 2)).copy(buf.data(), kMaxText);
        const bool changed = Ui(L).input_text(luaL_checkstring(L, 1), buf.data(), buf.size()) != 0;
        lua_pushboolean(L, changed);
        lua_pushstring(L, buf.c_str());
        return 2;
    }
    // ui.combo(label, index (1-based), {"A", "B"})
    static int UiCombo(lua_State* L) {
        luaL_checktype(L, 3, LUA_TTABLE);
        std::string items;
        for (lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, 3, i);
            const char* c = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
            lua_pop(L, 1);
            if (c == nullptr) break;
            items += c;
            items += '\0';
        }
        items += '\0';
        int32_t idx = static_cast<int32_t>(luaL_checkinteger(L, 2)) - 1;
        const bool changed = Ui(L).combo(luaL_checkstring(L, 1), &idx, items.c_str()) != 0;
        lua_pushboolean(L, changed);
        lua_pushinteger(L, idx + 1);
        return 2;
    }

    static void Register(lua_State* L, LuaPlugin* p, const char* name, lua_CFunction fn) {
        lua_pushlightuserdata(L, p);
        lua_pushcclosure(L, fn, 1);
        lua_setfield(L, -2, name);
    }
};

// ---- LuaPlugin ----------------------------------------------------------------------------------

void LuaPlugin::Fail(const std::string& msg) {
    ++errors_;
    lastError_ = msg;
    const std::string line = std::format("[{}] {}{}", manifest_.name, msg, disabled() ? " (plugin disabled)" : "");
    host_.log(D3H_LOG_ERROR, line.c_str());
}

bool LuaPlugin::TellHost(std::string what, std::function<bool()> call) {
    if (loaded_) return call();
    waiting_.emplace_back(std::move(what), std::move(call));
    return true;
}

// The error on top of the stack as text, without lua_tostring for anything but a string: turning a number into one needs
// Lua memory, and there may be none left.
static std::string ErrorText(lua_State* L) {
    if (lua_type(L, -1) == LUA_TSTRING) return lua_tostring(L, -1);
    if (lua_type(L, -1) == LUA_TNUMBER) return std::format("{}", lua_tonumber(L, -1));
    return "(error object)";
}

void LuaPlugin::EndFrame(std::chrono::steady_clock::time_point now) {
    if (windowFrames_ == 0) windowStart_ = now;
    windowUs_ += accumUs_;
    windowCalls_ += accumCalls_;
    windowPeakUs_ = std::max(windowPeakUs_, accumUs_);
    ++windowFrames_;
    accumUs_ = 0;
    accumCalls_ = 0;
    if (std::chrono::duration<double>(now - windowStart_).count() < kTimingWindowSec) return;
    timing_.avgUs = windowUs_ / windowFrames_;
    timing_.peakUs = windowPeakUs_;
    timing_.calls = windowCalls_ / windowFrames_;
    windowUs_ = windowPeakUs_ = windowCalls_ = 0;
    windowFrames_ = 0;
}

int LuaPlugin::Call(int nargs, int nresults) {
    spent_ = 0;
    lua_sethook(L_, LuaBinding::BudgetHook, LUA_MASKCOUNT, kBudgetStep);
    const int rc = lua_pcall(L_, nargs, nresults, 0);
    lua_sethook(L_, nullptr, 0, 0);
    return rc;
}

bool LuaPlugin::Run(int nargs, int nresults) {
    const PluginScope scope(&manifest_.name);
    const auto started = std::chrono::steady_clock::now();
    const int rc = Call(nargs, nresults);
    accumUs_ += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    ++accumCalls_;
    if (rc == LUA_OK) return true;
    Fail(ErrorText(L_));
    lua_pop(L_, 1);
    return false;
}

void LuaPlugin::SetEnabled(bool on) {
    enabled_ = on;
    if (on) {
        errors_ = 0;
        lastError_.clear();
    }
}

void LuaPlugin::OnEvent(const d3h_event& ev) {
    if (!enabled_ || disabled() || L_ == nullptr) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, handlersRef_);
    lua_rawgeti(L_, -1, ev.type);
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 2);
        return;
    }
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L_, -1));
    for (lua_Integer i = 1; i <= n && !disabled(); ++i) {
        LuaBinding::EventCall call{this, &ev, i};
        lua_pushcfunction(L_, LuaBinding::CallHandler);
        lua_pushlightuserdata(L_, &call);
        (void)Run(1, 0);  // the error is counted and logged inside
    }
    lua_pop(L_, 2);
}

void LuaPlugin::DrawPage(PageCtx& page, const d3h_ui& ui) {
    if (L_ == nullptr) return;
    if (!enabled_) {
        ui.text_disabled("This plugin is switched off (Settings > Plugins).");
        return;
    }
    if (disabled()) {
        ui.text_disabled(("Plugin disabled after repeated errors: " + lastError_).c_str());
        return;
    }
    ui_ = &ui;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, page.ref);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, uiRef_);
    (void)Run(1, 0);
    ui_ = nullptr;
}

void LuaPlugin::EventTrampoline(const d3h_event* ev, void* user) { static_cast<LuaPlugin*>(user)->OnEvent(*ev); }

void LuaPlugin::DrawBox(PageCtx& box, d3h_vec2 origin, d3h_vec2* size) {
    *size = {0.f, 0.f};
    if (L_ == nullptr || !enabled_ || disabled()) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, box.ref);
    lua_pushnumber(L_, origin.x);
    lua_pushnumber(L_, origin.y);
    if (!Run(2, 2)) return;
    if (lua_isnumber(L_, -2) && lua_isnumber(L_, -1))
        *size = {std::max(0.f, static_cast<float>(lua_tonumber(L_, -2))), std::max(0.f, static_cast<float>(lua_tonumber(L_, -1)))};
    lua_pop(L_, 2);
}

void LuaPlugin::BoxTrampoline(d3h_vec2 origin, d3h_vec2* size, void* user) {
    auto* box = static_cast<PageCtx*>(user);
    box->plugin->DrawBox(*box, origin, size);
}

void LuaPlugin::PageTrampoline(const d3h_ui* ui, void* user) {
    auto* page = static_cast<PageCtx*>(user);
    page->plugin->DrawPage(*page, *ui);
}

LuaPlugin::~LuaPlugin() {
    if (L_ != nullptr) lua_close(L_);
}

std::unique_ptr<LuaPlugin> LuaPlugin::Load(const std::filesystem::path& dir, const d3h_host& host, std::string& error) {
    std::string manifestSrc, mainSrc;
    if (!ReadScript(dir / L"plugin.lua", manifestSrc)) {
        error = "plugin.lua missing or too large";
        return nullptr;
    }
    if (!ReadScript(dir / L"main.lua", mainSrc)) {
        error = "main.lua missing or too large";
        return nullptr;
    }

    std::unique_ptr<LuaPlugin> p(new LuaPlugin(host));
    p->heap_ = std::make_unique<LuaHeap>();
    p->heap_->limit = kMemoryLimit;
    lua_State* L = p->L_ = lua_newstate(LuaAlloc, p->heap_.get());
    if (L == nullptr) {
        error = "cannot create a Lua state";
        return nullptr;
    }
    *static_cast<LuaPlugin**>(lua_getextraspace(L)) = p.get();  // for BudgetHook; every coroutine gets a copy
    // Only the safe libraries: no io, os, debug, package (hence no require / loadfile / dofile).
    struct Lib { const char* name; lua_CFunction open; };
    for (const Lib& lib : {Lib{"_G", luaopen_base}, Lib{LUA_TABLIBNAME, luaopen_table}, Lib{LUA_STRLIBNAME, luaopen_string},
                           Lib{LUA_MATHLIBNAME, luaopen_math}, Lib{LUA_UTF8LIBNAME, luaopen_utf8},
                           Lib{LUA_COLIBNAME, luaopen_coroutine}}) {
        luaL_requiref(L, lib.name, lib.open, 1);
        lua_pop(L, 1);
    }

    // The manifest runs with an empty environment: it can only build a table.
    {
        const PluginScope scope(&p->manifest_.name);
        if (luaL_loadbufferx(L, manifestSrc.data(), manifestSrc.size(), "@plugin.lua", "t") != LUA_OK) {
            error = lua_tostring(L, -1);
            return nullptr;
        }
        lua_newtable(L);
        lua_setupvalue(L, -2, 1);
        // it gets little memory, so that there is plenty for what we set up after it, outside of protected calls
        p->heap_->limit = p->heap_->used + kManifestMemory;
        const int rc = p->Call(0, 1);
        p->heap_->limit = kMemoryLimit;
        if (rc != LUA_OK || !lua_istable(L, -1)) {
            error = rc != LUA_OK ? ErrorText(L) : "plugin.lua must return a table";
            return nullptr;
        }
        const char* name = LuaBinding::StrField(L, -1, "name");
        const char* version = LuaBinding::StrField(L, -1, "version");
        p->manifest_.api = static_cast<int>(LuaBinding::NumField(L, -1, "api", 0));
        lua_pop(L, 1);
        if (name == nullptr || !*name || strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(name)) {
            error = "plugin.lua: name must be letters, digits, '-' or '_'";
            return nullptr;
        }
        if (p->manifest_.api < 1 || p->manifest_.api > static_cast<int>(D3H_API_VERSION)) {
            error = std::format("plugin.lua: api {} is not supported (host has {})", p->manifest_.api, D3H_API_VERSION);
            return nullptr;
        }
        p->manifest_.name = name;
        p->manifest_.version = version != nullptr ? version : "";
    }

    // Registry tables: event handlers, loaded libraries and the ui table.
    lua_newtable(L);
    p->handlersRef_ = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_newtable(L);
    p->libsRef_ = luaL_ref(L, LUA_REGISTRYINDEX);
    p->libDir_ = dir.parent_path() / L"lib";

    lua_newtable(L);  // ui
    const struct { const char* name; lua_CFunction fn; } uiFns[] = {
        {"text", LuaBinding::UiText}, {"text_disabled", LuaBinding::UiTextDisabled},
        {"text_colored", LuaBinding::UiTextColored}, {"separator", LuaBinding::UiSeparator},
        {"separator_text", LuaBinding::UiSeparatorText}, {"same_line", LuaBinding::UiSameLine},
        {"spacing", LuaBinding::UiSpacing}, {"button", LuaBinding::UiButton},
        {"checkbox", LuaBinding::UiCheckbox}, {"slider_int", LuaBinding::UiSliderInt},
        {"slider_float", LuaBinding::UiSliderFloat}, {"combo", LuaBinding::UiCombo},
        {"color_edit", LuaBinding::UiColor}, {"input_text", LuaBinding::UiInput},
        {"collapsing_header", LuaBinding::UiHeader}, {"is_item_hovered", LuaBinding::UiHovered},
        {"tooltip", LuaBinding::UiTooltip}};
    for (const auto& f : uiFns) LuaBinding::Register(L, p.get(), f.name, f.fn);
    p->uiRef_ = luaL_ref(L, LUA_REGISTRYINDEX);

    // The sandbox environment of main.lua: whitelisted globals, the standard libraries, `d3hud`.
    lua_newtable(L);  // env
    for (const char* g : {"assert", "error", "ipairs", "next", "pairs", "pcall", "select", "tonumber", "tostring", "type",
                          "xpcall", "rawequal", "rawget", "rawset", "rawlen", "getmetatable"}) {
        lua_getglobal(L, g);
        lua_setfield(L, -2, g);
    }
    lua_getglobal(L, "setmetatable");
    lua_pushcclosure(L, LuaBinding::SetMetatable, 1);
    lua_setfield(L, -2, "setmetatable");
    for (const char* lib : {LUA_TABLIBNAME, LUA_STRLIBNAME, LUA_MATHLIBNAME, LUA_UTF8LIBNAME, LUA_COLIBNAME}) {
        lua_getglobal(L, lib);
        lua_setfield(L, -2, lib);
    }
    lua_getglobal(L, LUA_STRLIBNAME);  // string.dump produces bytecode; bytecode is never loaded, but keep it out
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);

    lua_newtable(L);  // d3hud
    lua_pushinteger(L, D3H_API_VERSION);
    lua_setfield(L, -2, "api");
    LuaBinding::Register(L, p.get(), "log", LuaBinding::Log);
    LuaBinding::Register(L, p.get(), "on", LuaBinding::On);
    LuaBinding::Register(L, p.get(), "require", LuaBinding::Require);
    if (D3H_HOST_HAS(&host, get_frame)) LuaBinding::Register(L, p.get(), "frame", LuaBinding::Frame);
    if (D3H_HOST_HAS(&host, get_actor)) {
        LuaBinding::Register(L, p.get(), "actor", LuaBinding::Actor);
        LuaBinding::Register(L, p.get(), "actors", LuaBinding::Actors);
    }
    if (D3H_HOST_HAS(&host, get_item)) LuaBinding::Register(L, p.get(), "item", LuaBinding::Item);
    if (D3H_HOST_HAS(&host, get_effect) && host.get_effect != nullptr)
        LuaBinding::Register(L, p.get(), "effects", LuaBinding::Effects);
    if (D3H_HOST_HAS(&host, get_wallet) && host.get_wallet != nullptr)
        LuaBinding::Register(L, p.get(), "wallet", LuaBinding::Wallet);
    if (D3H_HOST_HAS(&host, get_cube) && host.get_cube != nullptr)
        LuaBinding::Register(L, p.get(), "cube", LuaBinding::Cube);
    if (D3H_HOST_HAS(&host, get_player) && host.get_player != nullptr)
        LuaBinding::Register(L, p.get(), "player", LuaBinding::Player);
    if (D3H_HOST_HAS(&host, get_skill) && host.get_skill != nullptr)
        LuaBinding::Register(L, p.get(), "skills", LuaBinding::Skills);
    if (D3H_HOST_HAS(&host, get_passive) && host.get_passive != nullptr)
        LuaBinding::Register(L, p.get(), "passives", LuaBinding::Passives);
    if (D3H_HOST_HAS(&host, get_health) && host.get_health != nullptr)
        LuaBinding::Register(L, p.get(), "health", LuaBinding::Health);
    if (D3H_HOST_HAS(&host, world_to_screen) && host.world_to_screen != nullptr)
        LuaBinding::Register(L, p.get(), "world_to_screen", LuaBinding::WorldToScreenFn);
    if (D3H_HOST_HAS(&host, text_size) && host.text_size != nullptr)
        LuaBinding::Register(L, p.get(), "text_size", LuaBinding::TextSize);
    if (D3H_HOST_HAS(&host, draw_text)) LuaBinding::Register(L, p.get(), "draw_text", LuaBinding::DrawText);
    if (D3H_HOST_HAS(&host, define_setting)) {
        LuaBinding::Register(L, p.get(), "setting", LuaBinding::Setting);
        LuaBinding::Register(L, p.get(), "get", LuaBinding::Get);
        LuaBinding::Register(L, p.get(), "set", LuaBinding::Set);
    }
    if (D3H_HOST_HAS(&host, draw_rect) && host.draw_rect != nullptr)
        LuaBinding::Register(L, p.get(), "draw_rect", LuaBinding::DrawRect);
    if (D3H_HOST_HAS(&host, draw_line) && host.draw_line != nullptr)
        LuaBinding::Register(L, p.get(), "draw_line", LuaBinding::DrawLine);
    if (D3H_HOST_HAS(&host, draw_image) && host.load_image != nullptr && host.draw_image != nullptr) {
        LuaBinding::Register(L, p.get(), "image", LuaBinding::Image);
        LuaBinding::Register(L, p.get(), "draw_image", LuaBinding::DrawImage);
    }
    if (D3H_HOST_HAS(&host, register_box) && host.register_box != nullptr)
        LuaBinding::Register(L, p.get(), "box", LuaBinding::Box);
    if (D3H_HOST_HAS(&host, register_panel) && host.register_panel != nullptr)
        LuaBinding::Register(L, p.get(), "panel", LuaBinding::Panel);
    // names for the numbers in actor / item tables
    lua_newtable(L);
    static const std::pair<const char*, int> kinds[] = {{"player", D3H_ACTOR_PLAYER}, {"trash", D3H_ACTOR_TRASH}, {"champion", D3H_ACTOR_CHAMPION},
                          {"rare", D3H_ACTOR_RARE}, {"minion", D3H_ACTOR_MINION}, {"boss", D3H_ACTOR_BOSS},
                          {"pylon", D3H_ACTOR_PYLON}, {"shrine", D3H_ACTOR_SHRINE}, {"chest", D3H_ACTOR_CHEST},
                          {"globe", D3H_ACTOR_GLOBE}, {"ground_item", D3H_ACTOR_GROUND_ITEM}, {"portal", D3H_ACTOR_PORTAL},
                          {"pylon_spawn", D3H_ACTOR_PYLON_SPAWN}, {"rift_orb", D3H_ACTOR_RIFT_ORB},
                          {"rift_orb_tiered", D3H_ACTOR_RIFT_ORB_TIERED}, {"ground_effect", D3H_ACTOR_GROUND_EFFECT}};
    for (const auto& k : kinds) {
        lua_pushinteger(L, k.second);
        lua_setfield(L, -2, k.first);
    }
    lua_setfield(L, -2, "kind");
    // every monster affix of the game: { {key = "molten", name = "Molten"}, ... }
    lua_createtable(L, static_cast<int>(kMonsterAffixCount), 0);
    for (size_t i = 0; i < kMonsterAffixCount; ++i) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, kMonsterAffixes[i].key);
        lua_setfield(L, -2, "key");
        lua_pushstring(L, kMonsterAffixes[i].name);
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    lua_setfield(L, -2, "affixes");
    if (D3H_HOST_HAS(&host, register_page)) LuaBinding::Register(L, p.get(), "page", LuaBinding::Page);
    lua_setfield(L, -2, "d3hud");

    lua_pushvalue(L, -1);  // the environment, kept for the libraries
    p->envRef_ = luaL_ref(L, LUA_REGISTRYINDEX);
    if (luaL_loadbufferx(L, mainSrc.data(), mainSrc.size(), "@main.lua", "t") != LUA_OK) {
        error = lua_tostring(L, -1);
        return nullptr;
    }
    lua_pushvalue(L, -2);
    lua_setupvalue(L, -2, 1);  // _ENV = the sandbox table
    if (!p->Run(0, 0)) {
        error = p->lastError_;
        return nullptr;
    }
    lua_pop(L, 1);  // env
    p->errors_ = 0;
    p->accumUs_ = 0;  // loading is not per-frame cost
    p->accumCalls_ = 0;
    // It stays: now the host learns what main.lua registered.
    p->loaded_ = true;
    const PluginScope scope(&p->manifest_.name);  // the host files it under the plugin's name
    for (const auto& [what, call] : p->waiting_)
        if (!call()) p->Fail(what + " was rejected by the host");
    p->waiting_.clear();
    return p;
}

}  // namespace d3hud
