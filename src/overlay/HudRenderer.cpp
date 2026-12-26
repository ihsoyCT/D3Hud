#include "HudRenderer.h"
#include "PluginHost.h"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <print>
#include <vector>

#include "imgui.h"
#include "Boxes.h"
#include "ItemSearch.h"
#include "Paths.h"
#include "Profiles.h"
#include "imgui_internal.h"

#include "Win32.h"
#include <shellapi.h>

namespace d3hud {
namespace {

ImU32 KindColor(ActorKind k) {
    switch (k) {
        case ActorKind::Player:    return IM_COL32(255, 255, 255, 255);
        case ActorKind::Trash:     return IM_COL32(210, 210, 210, 220);
        case ActorKind::Champion:  return IM_COL32(80, 130, 255, 255);   // blue
        case ActorKind::Rare:      return IM_COL32(255, 215, 0, 255);    // yellow
        case ActorKind::Minion:    return IM_COL32(200, 170, 40, 220);
        case ActorKind::Boss:      return IM_COL32(190, 70, 255, 255);   // purple
        case ActorKind::Pylon:     return IM_COL32(0, 230, 230, 255);    // cyan
        case ActorKind::Shrine:    return IM_COL32(80, 255, 120, 255);   // green
        case ActorKind::Chest:     return IM_COL32(255, 170, 40, 255);
        case ActorKind::Globe:     return IM_COL32(255, 70, 70, 255);
        case ActorKind::GroundItem:return IM_COL32(255, 128, 0, 255);    // orange
        case ActorKind::Portal:    return IM_COL32(255, 60, 220, 255);   // magenta
        case ActorKind::PylonSpawn:return IM_COL32(0, 230, 230, 150);    // faint cyan
        case ActorKind::RiftOrb:   return IM_COL32(80, 170, 255, 255);   // blue
        case ActorKind::RiftOrbTiered: return IM_COL32(255, 225, 80, 255);  // yellow
        case ActorKind::GroundEffect:  return IM_COL32(120, 200, 255, 255);  // light blue
    }
    return IM_COL32(255, 255, 255, 255);
}

float KindRadius(ActorKind k) {
    switch (k) {
        case ActorKind::Boss:
        case ActorKind::Rare:      return 5.0f;
        case ActorKind::Champion:  return 3.6f;
        case ActorKind::Minion:    return 2.6f;
        case ActorKind::Pylon:
        case ActorKind::Shrine:    return 4.2f;
        case ActorKind::Portal:    return 5.0f;
        default:                   return 2.2f;
    }
}

// Drop log / world label colour: bonus drops cyan, set green, legendary orange.
ImU32 DropColor(const LabelStyle& L, ItemRarity rarity, bool bonus) {
    const uint32_t rgb = bonus ? L.colBonus : rarity == ItemRarity::Set ? L.colSet : L.colLegendary;
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
}

}  // namespace

// Hotkey actions, in MinimapLayout::HotkeyAction order (ini key / label).
static const char* const kHotkeyIds[MinimapLayout::kHotkeyCount] = {
    "clickThrough", "panels", "quit", "panelInfo", "panelDrops", "panelItems", "panelActors", "panelSettings"};
static const char* const kHotkeyLabels[MinimapLayout::kHotkeyCount] = {
    "Click-through / interact", "Show/hide panels", "Quit", "Toggle Info panel", "Toggle Drops panel",
    "Toggle Items panel", "Toggle Actors panel", "Toggle Settings panel"};

static void KeyName(int vk, char* out, size_t n) {
    if (vk == 0) { snprintf(out, n, "(none)"); return; }
    if (vk >= VK_F1 && vk <= VK_F24) { snprintf(out, n, "F%d", vk - VK_F1 + 1); return; }
    const bool ext = vk == VK_END || vk == VK_HOME || vk == VK_INSERT || vk == VK_DELETE || vk == VK_PRIOR ||
                     vk == VK_NEXT || (vk >= VK_LEFT && vk <= VK_DOWN) || vk == VK_DIVIDE || vk == VK_NUMLOCK;
    const LONG lp = (static_cast<LONG>(MapVirtualKeyA(vk, MAPVK_VK_TO_VSC)) << 16) | (ext ? (1 << 24) : 0);
    if (GetKeyNameTextA(lp, out, static_cast<int>(n)) <= 0) snprintf(out, n, "key 0x%02X", vk);
}

MinimapLayout::MinimapLayout() { ResetMarkers(); }

void MinimapLayout::ResetMarkers() {
    markerScale = 1.0f;
    outline = bigMapMarkers = showScenes = sceneLabels = distanceLabels = pylonArrow = eliteRing = true;
    trashLimit = 0;
    playerRgb = 0xFFFFFF;
    playerSize = 7.0f;
    sceneAlpha = 1.0f;
    auto set = [&](ActorKind k, uint32_t rgb, float size, MarkerShape shape, float alpha = 1.0f,
                   bool label = false, bool pulse = false) {
        kinds[static_cast<int>(k)] = KindStyle{true, rgb, size, shape, alpha, label, pulse};
    };
    set(ActorKind::Player,     0xFFFFFF, 2.2f, MarkerShape::Dot);  // not drawn: the centre arrow is the player
    set(ActorKind::Trash,      0xD2D2D2, 2.2f, MarkerShape::Dot, 0.86f);
    set(ActorKind::Champion,   0x5082FF, 3.6f, MarkerShape::Dot);
    set(ActorKind::Rare,       0xFFD700, 5.0f, MarkerShape::Dot);
    set(ActorKind::Minion,     0xC8AA28, 2.6f, MarkerShape::Dot, 0.86f);
    set(ActorKind::Boss,       0xBE46FF, 5.0f, MarkerShape::Dot);
    set(ActorKind::Pylon,      0x00F0FF, 8.0f, MarkerShape::DiamondFilled, 1.0f, true, true);
    set(ActorKind::Shrine,     0x50FF78, 6.0f, MarkerShape::DiamondFilled, 1.0f, true);
    set(ActorKind::Chest,      0xFFAA28, 2.2f, MarkerShape::Dot);
    set(ActorKind::Globe,      0xFF4646, 2.2f, MarkerShape::Dot);
    set(ActorKind::GroundItem, 0xFF8000, 2.2f, MarkerShape::Dot);
    set(ActorKind::Portal,     0xFF3CDC, 5.0f, MarkerShape::Ring);
    set(ActorKind::PylonSpawn, 0x00F0FF, 6.0f, MarkerShape::Diamond, 0.6f, true);
    set(ActorKind::RiftOrb,       0x50AAFF, 4.5f, MarkerShape::Dot, 1.0f, false, true);  // blue, pulsing: fills the rift bar
    set(ActorKind::RiftOrbTiered, 0xFFE150, 4.5f, MarkerShape::Dot, 1.0f, false, true);  // yellow (greater rifts)
    set(ActorKind::GroundEffect,  0x78C8FF, 5.0f, MarkerShape::Ring, 0.8f);  // the plugin draws the circle itself
    kinds[static_cast<int>(ActorKind::GroundEffect)].show = false;           // a dot on the minimap adds little
}

static const char* const kPanelNames[MinimapLayout::kPanelCount] = {"Info", "Drops", "Items", "Actors", "Settings"};
static const ImVec2 kSmallestPanel(420.f, 280.f);  // the resizable ones cannot be made smaller

// Every persisted setting, in the order d3hud.ini lists them. The table holds references into
// this struct, so it is rebuilt for each Load/Save. A new setting is one line here (plus its
// control on a settings page).
void MinimapLayout::Describe(SettingsTable& t) {
    constexpr uint32_t kRgbMax = 0xFFFFFF;
    constexpr float kAnyLo = std::numeric_limits<float>::lowest(), kAnyHi = std::numeric_limits<float>::max();
    t.Comment("D3Hud minimap layout (positions/radius = fraction of window height)");
    t.Add("autoMinimap", autoMinimap);
    t.Add("onGameMap", onGameMap);
    t.Add("rightOffset", rightOffset, kAnyLo, kAnyHi, 4);
    t.Add("topOffset", topOffset, kAnyLo, kAnyHi, 4);
    t.Add("radius", radius, kAnyLo, kAnyHi, 4);
    t.Add("worldRadius", worldRadius, kAnyLo, kAnyHi, 1);
    t.Add("autoWorldRadius", autoWorldRadius, 20.f, 400.f, 1);
    t.Add("beyondRim", beyondRim);
    t.Comment("auto salvage: safe backpack cells (bit row*10+col), protections");
    t.AddHex64("safeCells", safeArea.cells, (1ull << (kBackpackCols * kBackpackRows)) - 1);
    t.Add("protectEquipped", salvageRules.protectEquippedAncients);
    t.Add("protectArmory", salvageRules.protectArmory);
    t.Comment("marker look (color = 0xRRGGBB as decimal; shape 0 dot,1 ring,2 diamond,3 filled)");
    t.Add("markerScale", markerScale);
    t.Add("outline", outline);
    t.Add("bigMapMarkers", bigMapMarkers);
    t.Add("showScenes", showScenes);
    t.Add("sceneAlpha", sceneAlpha);
    t.Add("sceneLabels", sceneLabels);
    t.Add("distanceLabels", distanceLabels);
    t.Add("pylonArrow", pylonArrow);
    t.Add("eliteRing", eliteRing);
    t.Add("trashLimit", trashLimit, 0, std::numeric_limits<int>::max());
    t.Add("playerRgb", playerRgb, 0u, kRgbMax);
    t.Add("playerSize", playerSize, 2.f, 30.f, 1);
    for (int k = 0; k < kKindCount; ++k) {
        const std::string p = std::string("kind.") + ActorKindName(static_cast<ActorKind>(k)) + ".";
        KindStyle& ks = kinds[k];
        t.Add(p + "show", ks.show);
        t.Add(p + "color", ks.rgb, 0u, kRgbMax);
        t.Add(p + "size", ks.size);
        t.Add(p + "shape", ks.shape, MarkerShape::Dot, MarkerShape::DiamondFilled);
        t.Add(p + "alpha", ks.alpha);
        t.Add(p + "label", ks.label);
        t.Add(p + "pulse", ks.pulse);
        t.Add(p + "maxDist", ks.maxDist, 0.f, kAnyHi, 0);
    }
    t.Comment("panels: pinned open, hidden from the dock, position (fraction of window; <0 = docked)");
    for (int i = 0; i < kPanelCount; ++i) {
        const std::string p = std::string("panel.") + kPanelNames[i] + ".";
        t.Add(p + "pinned", panelPinned[i]);
        t.Add(p + "hidden", panelHidden[i]);
        t.Add(p + "x", panelX[i], kAnyLo, kAnyHi, 4);
        t.Add(p + "y", panelY[i], kAnyLo, kAnyHi, 4);
        t.Add(p + "w", panelW[i], kAnyLo, kAnyHi, 4);
        t.Add(p + "h", panelH[i], kAnyLo, kAnyHi, 4);
    }
    for (const auto& entry : pluginPanels) DescribePluginPanel(t, entry.first);
    for (const auto& entry : pluginBoxes) DescribePluginBox(t, entry.first);  // without this a moved box is never saved
    t.Add("salvage.rarityMask", salvageRules.rarityMask, 0u, 0x1Fu);
    t.Add("salvage.keepAncient", salvageRules.keepAncient);
    t.Add("salvage.keepPrimal", salvageRules.keepPrimal);
    t.Add("salvage.neverFamilies", salvageRules.neverFamilies, 0u, (1u << kGearFamilyCount) - 1);
    t.AddString("salvage.neverNames", salvageRules.neverNames, 512);
    t.Add("salvage.maxPerRun", salvageRules.maxPerRun, 0, std::numeric_limits<int>::max());
    t.Add("salvage.extraDelayMs", salvageRules.extraDelayMs, 0, 2000);
    t.Add("salvage.useAll", salvageRules.useGameSalvageAll);
    t.Add("salvage.burst", salvageRules.burst);
    t.Add("salvage.confirm", salvageConfirm);
    t.Add("salvage.preview", salvagePreview);
    t.Add("salvage.previewRgb", salvagePreviewRgb, 0u, kRgbMax);
    t.Add("salvage.safeOnlyAtAnvil", safeOnlyAtAnvil);
    t.Add("cube.maxPerRun", cubeRules.maxPerRun, 0, 1000);
    t.Add("cube.extraDelayMs", cubeRules.extraDelayMs, 0, 2000);
    t.Add("cube.confirm", cubeRules.confirm);
    t.Add("cube.protectArmory", cubeRules.protectArmory);
    t.Add("cube.upgradeSig0", cubeRules.upgradeSig[0]);
    t.Add("cube.upgradeSig1", cubeRules.upgradeSig[1]);
    t.Add("readerAutostart", readerAutostart);
    t.Add("readerHz", readerHz, 5, 240);
    t.Add("diagFps", diagFps);
    t.Add("diagReader", diagReader);
    t.Add("uiScale", uiScale, 0.5f, 3.0f);
    t.Add("dockCorner", dockCorner, 0, 3);
    t.Add("dockAlpha", dockAlpha, 0.f, 1.f);
    t.Add("dockAutoHide", dockAutoHide);
    t.Add("panelAlpha", panelAlpha, 0.2f, 1.f);
    t.Add("compact", compact);
    t.Add("interactKey", interactKey, 0, 3);
    for (int h = 0; h < kHotkeyCount; ++h) t.Add(std::string("hotkey.") + kHotkeyIds[h], hotkeys[h], uint8_t{0}, uint8_t{254}, 0);
    t.Add("drops.alertPrimal", drops.alertPrimal);
    t.Add("drops.alertAncient", drops.alertAncient);
    t.Add("drops.sound", drops.sound);
    t.Add("drops.flash", drops.flash);
    t.Add("drops.maxEntries", drops.maxEntries, 0, std::numeric_limits<int>::max());
    t.Add("drops.showRunTimer", drops.showRunTimer);
    t.Add("drops.minRunSeconds", drops.minRunSeconds, 0, 3600);
    t.Add("drops.runsElsewhere", drops.runsElsewhere);
    t.Add("drops.showRift", drops.showRift);
    t.Add("items.badges", items.badges);
    t.Add("items.badgeScale", items.badgeScale, 0.5f, 3.0f);
    t.Add("items.badgeCorner", items.badgeCorner, 0, 3);
    t.Add("items.badgeAugment", items.badgeAugment);
    t.Add("items.markArmory", items.markArmory);
    t.Add("items.armoryCorner", items.armoryCorner, 0, 3);
    t.Add("items.gemRank", items.gemRank);
    t.Add("items.gemCorner", items.gemCorner, 0, 3);
    t.Add("items.colGem", items.colGem, 0u, kRgbMax);
    t.Add("items.cacheTag", items.cacheTag);
    t.Add("items.colArmory", items.colArmory, 0u, kRgbMax);
    t.Add("items.colAncient", items.colAncient, 0u, kRgbMax);
    t.Add("items.colPrimal", items.colPrimal, 0u, kRgbMax);
    t.Add("items.hoverMode", items.hoverMode, 0, 2);
    t.Add("items.hoverAlpha", items.hoverAlpha, 0.2f, 1.f);
    t.Add("items.search", items.search);
    t.Add("items.searchRgb", items.searchRgb, 0u, kRgbMax);
    t.Add("items.searchDim", items.searchDim, 0.f, 1.f);
    t.Add("items.markIndexed", items.markIndexed);
    t.Add("labels.enabled", labels.enabled);
    t.Add("labels.mode", labels.mode, 0, 2);
    t.Add("labels.showBonus", labels.showBonus);
    t.Add("labels.scale", labels.scale, 0.5f, 3.0f);
    t.Add("labels.bgAlpha", labels.bgAlpha, 0.f, 1.f);
    t.Add("labels.colLegendary", labels.colLegendary, 0u, kRgbMax);
    t.Add("labels.colSet", labels.colSet, 0u, kRgbMax);
    t.Add("labels.colPrimal", labels.colPrimal, 0u, kRgbMax);
    t.Add("labels.colBonus", labels.colBonus, 0u, kRgbMax);
    t.Add("labels.fill", labels.fill);
    t.Add("labels.markArmory", labels.markArmory);
    t.Add("labels.colArmory", labels.colArmory, 0u, kRgbMax);
    t.Add("labels.circles", labels.circles);
}

// ini keys of a plugin panel: pluginpanel.<id>.<pinned|hidden|x|y|w|h>
void MinimapLayout::DescribePluginPanel(SettingsTable& t, const std::string& id) {
    constexpr float lo = std::numeric_limits<float>::lowest(), hi = std::numeric_limits<float>::max();
    PluginPanelState& st = pluginPanels[id];
    const std::string p = "pluginpanel." + id + ".";
    t.Add(p + "pinned", st.pinned);
    t.Add(p + "hidden", st.hidden);
    t.Add(p + "hotkey", st.hotkey, uint8_t{0}, uint8_t{254}, 0);
    t.Add(p + "x", st.x, lo, hi, 4);
    t.Add(p + "y", st.y, lo, hi, 4);
    t.Add(p + "w", st.w, lo, hi, 4);
    t.Add(p + "h", st.h, lo, hi, 4);
}

// ini keys of a plugin box: pluginbox.<id>.<x|y>
void MinimapLayout::DescribePluginBox(SettingsTable& t, const std::string& id) {
    PluginBoxState& st = pluginBoxes[id];
    const std::string p = "pluginbox." + id + ".";
    t.Add(p + "x", st.x, -1.f, 1.f, 4);
    t.Add(p + "y", st.y, -1.f, 1.f, 4);
    t.Add(p + "styled", st.styled);
    t.Add(p + "fill", st.fill, 0u, 0xFFFFFFu);
    t.Add(p + "fill_alpha", st.fillAlpha, 0, 255);
    t.Add(p + "border", st.border, 0u, 0xFFFFFFu);
    t.Add(p + "border_alpha", st.borderAlpha, 0, 255);
    t.Add(p + "border_width", st.borderWidth, 0.f, 8.f);
    t.Add(p + "padding", st.padding, 0.f, 40.f);
}

// The panel or box id in "pluginpanel.<id>.<field>"; empty if the key is another one.
static std::string PluginStateId(const std::string& key, std::string_view prefix) {
    const size_t dot = key.rfind('.');
    return key.starts_with(prefix) && dot > prefix.size() ? key.substr(prefix.size(), dot - prefix.size()) : std::string();
}

bool MinimapLayout::Load(const std::filesystem::path& path) {
    std::string text;
    if (!SettingsTable::ReadFile(path, text)) return false;
    // Every plugin panel and box the file knows gets its entry, whether the plugin is there or not: what has no entry is
    // not read, and is gone from the file with the next save.
    for (const std::string& key : SettingsTable::KeysOf(text)) {
        if (const std::string id = PluginStateId(key, "pluginpanel."); !id.empty()) (void)pluginPanels[id];
        if (const std::string id = PluginStateId(key, "pluginbox."); !id.empty()) (void)pluginBoxes[id];
    }
    SettingsTable t;
    Describe(t);
    (void)t.LoadText(text);
    return true;
}

bool MinimapLayout::Save(const std::filesystem::path& path) const {
    SettingsTable t;
    // Describe binds fields by reference but Save only reads them.
    const_cast<MinimapLayout*>(this)->Describe(t);
    return t.Save(path);
}

// Writes d3hud.ini; the status line in Settings says when that failed.
void HudRenderer::SaveLayout() { layoutStatus_ = layout_.Save(layoutPath_) ? "saved" : "save failed"; }

void HudRenderer::SetLayoutPath(const std::filesystem::path& path) {
    layoutPath_ = path;
    layoutStatus_ = layout_.Load(layoutPath_) ? "loaded" : "defaults (no d3hud.ini yet)";
}

static ImU32 Rgba(uint32_t rgb, int alpha) {
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, std::clamp(alpha, 0, 255));
}

// One map marker, drawn from its kind's style (Settings > Minimap). Used
// pylons/shrines are not drawn at all.
static void DrawActorMarker(ImDrawList* dl, const ActorSnapshot& a, Vec2 px, int alpha, const MinimapLayout& L,
                            float dist = -1.f) {
    const KindStyle& st = L.kinds[static_cast<int>(MapKind(a))];
    if (!st.show) return;
    if (st.maxDist > 0.f && dist > st.maxDist) return;
    if ((a.kind == ActorKind::Pylon || a.kind == ActorKind::Shrine) && (a.itemFlags & kActorFlagUsed)) return;
    alpha = static_cast<int>(alpha * st.alpha);
    if (alpha <= 0) return;
    const ImU32 col = Rgba(st.rgb, alpha);
    const ImU32 dark = IM_COL32(0, 0, 0, L.outline ? alpha * 3 / 4 : 0);
    const float r = st.size * L.markerScale;
    const ImVec2 c(px.x, px.y);
    const ImVec2 t(c.x, c.y - r), rt(c.x + r, c.y), b(c.x, c.y + r), l(c.x - r, c.y);
    switch (st.shape) {
        case MarkerShape::Dot:
            // dark outline keeps dots readable on top of the game's map
            if (L.outline) dl->AddCircleFilled(c, r + 1.0f, IM_COL32(0, 0, 0, alpha * 140 / 255), 10);
            dl->AddCircleFilled(c, r, col, 10);
            break;
        case MarkerShape::Ring:
            dl->AddCircle(c, r, col, 16, 2.0f);
            break;
        case MarkerShape::Diamond:
            dl->AddQuad(t, rt, b, l, col, 2.0f);
            break;
        case MarkerShape::DiamondFilled:
            if (L.outline)
                dl->AddQuadFilled(ImVec2(t.x, t.y - 1.5f), ImVec2(rt.x + 1.5f, rt.y), ImVec2(b.x, b.y + 1.5f),
                                  ImVec2(l.x - 1.5f, l.y), dark);
            dl->AddQuadFilled(t, rt, b, l, col);
            break;
    }
    if (st.pulse) {
        const float phase = static_cast<float>(fmod(ImGui::GetTime(), 1.2) / 1.2);  // 0..1
        const int ringAlpha = static_cast<int>((1.f - phase) * alpha);
        dl->AddCircle(c, r + 4.f + phase * 14.f, Rgba(st.rgb, ringAlpha), 24, 2.0f);
    }
    if (!st.label) return;
    if (a.kind == ActorKind::PylonSpawn) {
        dl->AddText(ImVec2(c.x + r + 2.f, c.y - 7.f), col, "pylon?");
        return;
    }
    const char* label = ShrineLabel(a.name);
    if (label == nullptr) return;
    char withDist[96];
    if (L.distanceLabels && dist >= 0.f) {
        snprintf(withDist, sizeof(withDist), "%s  %.0fm", label, dist);
        label = withDist;
    }
    const ImVec2 sz = ImGui::CalcTextSize(label);
    const ImVec2 at(c.x - sz.x * 0.5f, c.y + r + 3.f);
    dl->AddRectFilled(ImVec2(at.x - 3, at.y - 1), ImVec2(at.x + sz.x + 3, at.y + sz.y + 1),
                      IM_COL32(0, 0, 0, alpha * 2 / 3), 3.f);
    dl->AddText(at, col, label);
}

template <typename ToPx, typename Keep>
void HudRenderer::DrawScenes(const WorldSnapshot& snap, ImDrawList* dl, ToPx toPx, Keep keep) {
    if (!layout_.showScenes) return;
    auto fade = [&](ImU32 c) {  // scale the alpha channel by the prediction opacity
        const int a = std::clamp(static_cast<int>(((c >> IM_COL32_A_SHIFT) & 255) * layout_.sceneAlpha), 0, 255);
        return (c & 0x00FFFFFF) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
    };
    const ImU32 kFill = fade(IM_COL32(175, 190, 215, 55));
    const ImU32 kEntranceFill = fade(IM_COL32(90, 230, 120, 75)), kExitFill = fade(IM_COL32(255, 140, 40, 95));
    const uint32_t n = std::min<uint32_t>(snap.sceneCount, kMaxScenes);
    for (uint32_t s = 0; s < n; ++s) {
        const SceneSnapshot& sc = snap.scenes[s];
        // whole scene off the map: skip its cells
        const Vec2 mid{(sc.x0 + sc.x1) * 0.5f, (sc.y0 + sc.y1) * 0.5f};
        if (!keep(mid, std::max(sc.x1 - sc.x0, sc.y1 - sc.y0))) continue;
        const std::vector<CellRect>* cells = sceneCells_.Find(sc.sno);
        if (cells == nullptr) continue;
        // level entrance / exit tiles (rift exits: the next-level portal spawns there)
        const uint32_t role = sceneCells_.Flags(sc.sno);
        const ImU32 fill = (role & kSceneExit) ? kExitFill : (role & kSceneEntrance) ? kEntranceFill : kFill;
        for (const CellRect& c : *cells) {
            const Vec2 a{sc.x0 + c.x0, sc.y0 + c.y0}, b{sc.x0 + c.x1, sc.y0 + c.y1};
            if (!keep({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}, 0.f)) continue;
            // a world-axis rectangle is a rotated quad on the (isometric) map
            const Vec2 p0 = toPx(a), p1 = toPx({b.x, a.y}), p2 = toPx(b), p3 = toPx({a.x, b.y});
            dl->AddQuadFilled(ImVec2(p0.x, p0.y), ImVec2(p1.x, p1.y), ImVec2(p2.x, p2.y), ImVec2(p3.x, p3.y), fill);
        }
        if (role != 0 && layout_.sceneLabels && keep(mid, 0.f)) {
            const char* label = (role & kSceneExit) ? "Exit" : "Entrance";
            const Vec2 c = toPx(mid);
            const ImVec2 sz = ImGui::CalcTextSize(label);
            const ImVec2 at(c.x - sz.x * 0.5f, c.y - sz.y * 0.5f);
            dl->AddRectFilled(ImVec2(at.x - 3, at.y - 1), ImVec2(at.x + sz.x + 3, at.y + sz.y + 1),
                              IM_COL32(0, 0, 0, 150), 3.f);
            dl->AddText(at, (fill & 0x00FFFFFF) | IM_COL32(0, 0, 0, 255), label);
        }
    }
}

// While the game's TAB map is open: the same markers on it (centred on the
// window, H/1200 px per world unit, following the map's pan offset).
void HudRenderer::DrawBigMap(const WorldSnapshot& snap, const HudOptions& opt) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    auto toPx = [&](Vec2 w) {
        return WorldToBigMap(w, snap.playerPos, snap.ui.bigMapPan, display.x, display.y, opt.mapOrientation);
    };
    DrawScenes(snap, dl, toPx, [&](Vec2 w, float slack) {
        const Vec2 p = toPx(w);
        const float m = slack * display.y / 1200.0f;  // world size -> px
        return p.x > -m && p.y > -m && p.x < display.x + m && p.y < display.y + m;
    });
    if (!layout_.bigMapMarkers) return;
    for (uint16_t i = 0; i < snap.actorCount; ++i) {
        const ActorSnapshot& a = snap.actors[i];
        if (a.kind == ActorKind::Player) continue;  // the game marks the player itself
        const Vec2 px = WorldToBigMap(a.world, snap.playerPos, snap.ui.bigMapPan, display.x, display.y,
                                      opt.mapOrientation);
        if (px.x < 0.f || px.y < 0.f || px.x > display.x || px.y > display.y) continue;
        DrawActorMarker(dl, a, px, 255, layout_, std::hypot(a.world.x - snap.playerPos.x, a.world.y - snap.playerPos.y));
    }
}

void HudRenderer::DrawMinimap(const WorldSnapshot& snap, const HudOptions& opt) {
    if (snap.ui.bigMapOpen) {
        DrawBigMap(snap, opt);
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float h = io.DisplaySize.y;
    float radiusPx, cx, cy;
    minimapFound_ = false;
    if (layout_.onGameMap && layout_.autoMinimap && snap.ui.minimapOpen) {
        // the game's own minimap control: its arrow region is the circle the icons live in
        const UiRect r = UiToScreen(snap.ui.minimapRect, io.DisplaySize.x, io.DisplaySize.y);
        radiusPx = std::min(r.x1 - r.x0, r.y1 - r.y0) * 0.5f;
        cx = (r.x0 + r.x1) * 0.5f;
        cy = (r.y0 + r.y1) * 0.5f;
        minimapFound_ = true;
    } else if (layout_.onGameMap) {
        radiusPx = layout_.radius * h;
        cx = io.DisplaySize.x - layout_.rightOffset * h;
        cy = layout_.topOffset * h;
    } else {  // own minimap, bottom-right
        radiusPx = std::max(layout_.radius * h, 60.0f) * 1.2f;
        cx = io.DisplaySize.x - radiusPx - 24.0f;
        cy = io.DisplaySize.y - radiusPx - 24.0f;
    }
    activeWorldRadius_ = minimapFound_ ? layout_.autoWorldRadius : layout_.worldRadius;
    const float unitsPerPx = activeWorldRadius_ / std::max(radiusPx, 1.0f);
    const ImVec2 c(cx, cy);
    const Vec2 center = {cx, cy};
    // background layer: under the panels, over nothing else (the window is transparent)
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    if (!layout_.onGameMap) {
        dl->AddCircleFilled(c, radiusPx, IM_COL32(10, 12, 20, 150), 48);
        dl->AddCircle(c, radiusPx, IM_COL32(200, 200, 220, 90), 48, 1.5f);
        dl->AddCircle(c, radiusPx * 0.5f, IM_COL32(200, 200, 220, 45), 40, 1.0f);
    } else if (opt.inputInteractive) {
        // calibration aid: show the circle we think the game's minimap covers
        dl->AddCircle(c, radiusPx, IM_COL32(255, 255, 255, 140), 64, 1.5f);
        dl->AddLine(ImVec2(cx - 6, cy), ImVec2(cx + 6, cy), IM_COL32(255, 255, 255, 160));
        dl->AddLine(ImVec2(cx, cy - 6), ImVec2(cx, cy + 6), IM_COL32(255, 255, 255, 160));
    }

    // Map prediction under the markers: walkable cells inside the circle only.
    auto toPx = [&](Vec2 w) {
        Vec2 px;
        WorldToMinimap(w, snap.playerPos, unitsPerPx, center, 1e9f, &px, nullptr, opt.mapOrientation);
        return px;
    };
    DrawScenes(snap, dl, toPx, [&](Vec2 w, float slack) {
        const float dx = w.x - snap.playerPos.x, dy = w.y - snap.playerPos.y;
        const float r = activeWorldRadius_ + slack;
        return dx * dx + dy * dy <= r * r;
    });

    // Actors: inside the circle at full strength; beyond the rim (optional) at
    // their true scaled position anywhere on screen, faded.
    int trashCount = 0;  // thinning: with a limit set, draw every `stride`-th trash/minion dot
    const auto isTrash = [](const ActorSnapshot& a) { return MapKind(a) == ActorKind::Trash || MapKind(a) == ActorKind::Minion; };
    if (layout_.trashLimit > 0)
        for (uint16_t i = 0; i < snap.actorCount; ++i) trashCount += isTrash(snap.actors[i]);
    const int stride = layout_.trashLimit > 0 ? std::max(1, (trashCount + layout_.trashLimit - 1) / layout_.trashLimit) : 1;
    int trashSeen = 0;
    for (uint16_t i = 0; i < snap.actorCount; ++i) {
        const ActorSnapshot& a = snap.actors[i];
        if (a.kind == ActorKind::Player) continue;  // the centre marker is the player
        if (stride > 1 && isTrash(a) && (trashSeen++ % stride) != 0) continue;
        Vec2 px;
        const bool inside = WorldToMinimap(a.world, snap.playerPos, unitsPerPx, center, radiusPx, &px,
                                           nullptr, opt.mapOrientation);
        if (!inside) {
            if (!layout_.beyondRim) continue;
            WorldToMinimap(a.world, snap.playerPos, unitsPerPx, center, 1e9f, &px, nullptr,
                           opt.mapOrientation);
        }
        DrawActorMarker(dl, a, px, inside ? 255 : 170, layout_,
                        std::hypot(a.world.x - snap.playerPos.x, a.world.y - snap.playerPos.y));
    }

    // Ring around the nearest rare/champion (inside the circle only).
    if (layout_.eliteRing) {
        const ActorSnapshot* best = nullptr;
        float bestDist = FLT_MAX;
        for (uint16_t i = 0; i < snap.actorCount; ++i) {
            const ActorSnapshot& a = snap.actors[i];
            const ActorKind kind = MapKind(a);
            if ((kind != ActorKind::Rare && kind != ActorKind::Champion) || !layout_.kinds[static_cast<int>(kind)].show) continue;
            const float d = std::hypot(a.world.x - snap.playerPos.x, a.world.y - snap.playerPos.y);
            if (d < bestDist) { bestDist = d; best = &a; }
        }
        Vec2 px;
        if (best != nullptr && WorldToMinimap(best->world, snap.playerPos, unitsPerPx, center, radiusPx, &px, nullptr,
                                              opt.mapOrientation)) {
            const float r = layout_.kinds[static_cast<int>(best->kind)].size * layout_.markerScale + 5.f;
            dl->AddCircle(ImVec2(px.x, px.y), r, IM_COL32(255, 255, 255, 230), 20, 1.5f);
        }
    }

    // Nearest unused pylon off the map: an arrow on the rim pointing to it, with the distance.
    const KindStyle& pylonStyle = layout_.kinds[static_cast<int>(ActorKind::Pylon)];
    if (layout_.pylonArrow && pylonStyle.show) {
        const ActorSnapshot* best = nullptr;
        float bestDist = FLT_MAX;
        for (uint16_t i = 0; i < snap.actorCount; ++i) {
            const ActorSnapshot& a = snap.actors[i];
            if (a.kind != ActorKind::Pylon || (a.itemFlags & kActorFlagUsed)) continue;
            const float d = std::hypot(a.world.x - snap.playerPos.x, a.world.y - snap.playerPos.y);
            if (d < bestDist) { bestDist = d; best = &a; }
        }
        if (best != nullptr && bestDist > activeWorldRadius_) {
            Vec2 px;
            WorldToMinimap(best->world, snap.playerPos, unitsPerPx, center, 1e9f, &px, nullptr, opt.mapOrientation);
            ImVec2 dir(px.x - cx, px.y - cy);
            const float len = std::hypot(dir.x, dir.y);
            if (len > 1.f) {
                dir = ImVec2(dir.x / len, dir.y / len);
                const ImVec2 perp(-dir.y, dir.x);
                const ImVec2 tip(cx + dir.x * (radiusPx - 2.f), cy + dir.y * (radiusPx - 2.f));
                const ImVec2 base(cx + dir.x * (radiusPx - 16.f), cy + dir.y * (radiusPx - 16.f));
                const ImU32 col = Rgba(pylonStyle.rgb, 200);
                dl->AddTriangleFilled(tip, ImVec2(base.x + perp.x * 7.f, base.y + perp.y * 7.f),
                                      ImVec2(base.x - perp.x * 7.f, base.y - perp.y * 7.f), col);
                char txt[24];
                snprintf(txt, sizeof(txt), "%.0fm", bestDist);
                const ImVec2 ts = ImGui::CalcTextSize(txt);
                const ImVec2 at(cx + dir.x * (radiusPx - 30.f) - ts.x * 0.5f, cy + dir.y * (radiusPx - 30.f) - ts.y * 0.5f);
                dl->AddRectFilled(ImVec2(at.x - 3, at.y - 1), ImVec2(at.x + ts.x + 3, at.y + ts.y + 1), IM_COL32(0, 0, 0, 150), 3.f);
                dl->AddText(at, col, txt);
            }
        }
    }

    // Player arrow (own minimap only - the game's minimap draws its own player marker).
    if (!layout_.onGameMap) {
        const Vec2 dir = OrientForMap({std::cos(snap.playerHeading), std::sin(snap.playerHeading)},
                                      opt.mapOrientation);
        const float ang = -std::atan2(dir.y, dir.x);
        const float s = layout_.playerSize;
        const ImVec2 tip(cx + s * 1.6f * std::cos(ang), cy + s * 1.6f * std::sin(ang));
        const ImVec2 left(cx + s * cosf(ang + 2.5f), cy + s * sinf(ang + 2.5f));
        const ImVec2 right(cx + s * cosf(ang - 2.5f), cy + s * sinf(ang - 2.5f));
        dl->AddTriangleFilled(tip, left, right, Rgba(layout_.playerRgb, 255));
        dl->AddTriangle(tip, left, right, IM_COL32(0, 0, 0, 160), 1.0f);
    }
}

// Calibration (Settings > Minimap): move/scale our dots until they sit on the
// game's own minimap icons (pylon, waypoint, ...), then Save.
void HudRenderer::DrawMinimapSettings() {
    bool ch = false;
    ch |= ImGui::Checkbox("draw over the game's minimap", &layout_.onGameMap);
    ch |= ImGui::Checkbox("draw actors beyond the rim", &layout_.beyondRim);
    ch |= ImGui::Checkbox("follow the game's minimap automatically (recommended)", &layout_.autoMinimap);
    if (layout_.onGameMap && layout_.autoMinimap) {
        if (minimapFound_) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "game minimap found: position and size are taken from it");
        else ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "game minimap not found: using the manual placement below");
    }
    ImGui::BeginDisabled(layout_.autoMinimap && minimapFound_);
    ch |= ImGui::SliderFloat("from right edge", &layout_.rightOffset, 0.0f, 0.5f, "%.3f");
    ch |= ImGui::SliderFloat("from top edge", &layout_.topOffset, 0.0f, 0.5f, "%.3f");
    ch |= ImGui::SliderFloat("radius", &layout_.radius, 0.03f, 0.4f, "%.3f");
    ImGui::EndDisabled();
    ch |= ImGui::SliderFloat("zoom (world units to rim)", minimapFound_ ? &layout_.autoWorldRadius : &layout_.worldRadius, 20.0f,
                       400.0f, "%.0f");

    ImGui::SeparatorText("Markers");
    ch |= ImGui::SliderFloat("marker size", &layout_.markerScale, 0.5f, 3.0f, "x%.2f");
    ch |= ImGui::Checkbox("dark outline", &layout_.outline);
    ImGui::SameLine();
    ch |= ImGui::Checkbox("markers on the TAB map", &layout_.bigMapMarkers);
    ch |= ImGui::Checkbox("map prediction", &layout_.showScenes);
    ImGui::SameLine();
    ch |= ImGui::Checkbox("Entrance/Exit labels", &layout_.sceneLabels);
    ch |= ImGui::Checkbox("distance on pylon/shrine names", &layout_.distanceLabels);
    ImGui::SameLine();
    ch |= ImGui::Checkbox("arrow to the nearest pylon when off the map", &layout_.pylonArrow);
    ch |= ImGui::Checkbox("ring on the nearest rare/champion", &layout_.eliteRing);
    ch |= ImGui::SliderInt("max trash dots (0 = all)", &layout_.trashLimit, 0, 200);
    {
        float c[3] = {((layout_.playerRgb >> 16) & 255) / 255.f, ((layout_.playerRgb >> 8) & 255) / 255.f,
                      (layout_.playerRgb & 255) / 255.f};
        if (ImGui::ColorEdit3("player arrow (own minimap)", c, ImGuiColorEditFlags_NoInputs)) {
            layout_.playerRgb = (static_cast<uint32_t>(c[0] * 255.f + 0.5f) << 16) |
                                (static_cast<uint32_t>(c[1] * 255.f + 0.5f) << 8) | static_cast<uint32_t>(c[2] * 255.f + 0.5f);
            ch = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f * layout_.uiScale);
        ch |= ImGui::SliderFloat("size", &layout_.playerSize, 3.0f, 20.0f, "%.0f");
    }
    ch |= ImGui::SliderFloat("prediction opacity", &layout_.sceneAlpha, 0.0f, 2.0f, "x%.2f");
    if (ImGui::BeginTable("kinds", 8,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, std::max(120.0f, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.2f)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Show", ImGuiTableColumnFlags_WidthFixed, 38.0f);
        ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("Shape", ImGuiTableColumnFlags_WidthFixed, 130.0f * layout_.uiScale);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Opacity", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Max dist", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Extras", ImGuiTableColumnFlags_WidthFixed, 130.0f * layout_.uiScale);
        ImGui::TableHeadersRow();
        for (int k = 1; k < MinimapLayout::kKindCount; ++k) {  // 0 = player: the centre arrow, no marker
            KindStyle& st = layout_.kinds[k];
            ImGui::PushID(k);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(Rgba(st.rgb, 255)), "%s",
                               ActorKindName(static_cast<ActorKind>(k)));
            ImGui::TableNextColumn();
            ch |= ImGui::Checkbox("##show", &st.show);
            ImGui::TableNextColumn();
            float rgb[3] = {((st.rgb >> 16) & 255) / 255.f, ((st.rgb >> 8) & 255) / 255.f, (st.rgb & 255) / 255.f};
            if (ImGui::ColorEdit3("##color", rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
                st.rgb = (static_cast<uint32_t>(rgb[0] * 255.f + 0.5f) << 16) |
                         (static_cast<uint32_t>(rgb[1] * 255.f + 0.5f) << 8) |
                         static_cast<uint32_t>(rgb[2] * 255.f + 0.5f);
                ch = true;
            }
            ImGui::TableNextColumn();
            int shape = static_cast<int>(st.shape);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::Combo("##shape", &shape, "Dot\0Ring\0Diamond\0Filled diamond\0")) {
                st.shape = static_cast<MarkerShape>(shape);
                ch = true;
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ch |= ImGui::DragFloat("##size", &st.size, 0.1f, 0.5f, 16.0f, "%.1f");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ch |= ImGui::DragFloat("##alpha", &st.alpha, 0.01f, 0.0f, 1.0f, "%.2f");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ch |= ImGui::DragFloat("##maxdist", &st.maxDist, 1.0f, 0.0f, 1000.0f, st.maxDist > 0.f ? "%.0f" : "off");
            ImGui::TableNextColumn();
            if (k == static_cast<int>(ActorKind::Pylon) || k == static_cast<int>(ActorKind::Shrine) ||
                k == static_cast<int>(ActorKind::PylonSpawn)) {
                ch |= ImGui::Checkbox("name", &st.label);
                ImGui::SameLine();
            }
            ch |= ImGui::Checkbox("pulse", &st.pulse);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (ch) layoutStatus_ = "changed, not saved yet";
    if (ImGui::Button("Save")) SaveLayout();
    ImGui::SameLine();
    if (ImGui::Button("Reset placement")) {
        const MinimapLayout d;
        layout_.onGameMap = d.onGameMap;
        layout_.autoMinimap = d.autoMinimap;
        layout_.rightOffset = d.rightOffset;
        layout_.topOffset = d.topOffset;
        layout_.radius = d.radius;
        layout_.worldRadius = d.worldRadius;
        layout_.autoWorldRadius = d.autoWorldRadius;
        layout_.beyondRim = d.beyondRim;
        layoutStatus_ = "placement reset (not saved)";
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset markers")) {
        layout_.ResetMarkers();
        layoutStatus_ = "markers reset (not saved)";
    }
    ImGui::TextDisabled("%s  -  %s", layoutStatus_, Utf8(layoutPath_).c_str());
}

// Debug view: every actor the minimap receives this frame, nearest first.
void HudRenderer::DrawActorPanel(const WorldSnapshot& snap, const HudOptions& opt) {
    PanelScope panel(*this, PanelId::Actors, opt, "Actors (minimap source)");
    if (!panel) return;

    int perKind[MinimapLayout::kKindCount] = {};
    std::vector<std::pair<float, uint16_t>> order;
    order.reserve(snap.actorCount);
    for (uint16_t i = 0; i < snap.actorCount; ++i) {
        const ActorSnapshot& a = snap.actors[i];
        const float dx = a.world.x - snap.playerPos.x, dy = a.world.y - snap.playerPos.y;
        order.push_back({std::sqrt(dx * dx + dy * dy), i});
        const int k = static_cast<int>(a.kind);
        if (k >= 0 && k < MinimapLayout::kKindCount) perKind[k]++;
    }
    std::sort(order.begin(), order.end());

    // per-kind counts in their map colours
    ImGui::Text("%u actors:", snap.actorCount);
    for (int k = 0; k < MinimapLayout::kKindCount; ++k) {
        if (perKind[k] == 0) continue;
        const ActorKind kind = static_cast<ActorKind>(k);
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(KindColor(kind)), "%s %d",
                           ActorKindName(kind), perKind[k]);
    }
    filter_.Draw("filter (name/kind)", 220.0f);

    if (ImGui::BeginTable("actors", 5,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_Resizable,
                          ImVec2(560.0f, 340.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Dist", ImGuiTableColumnFlags_WidthFixed, 45.0f);
        ImGui::TableSetupColumn("World x, y", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Id", ImGuiTableColumnFlags_WidthFixed, 75.0f);
        ImGui::TableHeadersRow();
        for (const auto& [dist, i] : order) {
            const ActorSnapshot& a = snap.actors[i];
            if (filter_.IsActive() && !filter_.PassFilter(a.name) &&
                !filter_.PassFilter(ActorKindName(a.kind)))
                continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(KindColor(a.kind)), "%s",
                               ActorKindName(a.kind));
            ImGui::TableNextColumn();
            if ((a.kind == ActorKind::Pylon || a.kind == ActorKind::Shrine) && (a.itemFlags & kActorFlagUsed))
                ImGui::TextDisabled("%s (used)", a.name);
            else if (MapKind(a) != a.kind)
                ImGui::TextDisabled("%s (copy)", a.name);
            else
                ImGui::TextUnformatted(a.name);
            ImGui::TableNextColumn();
            ImGui::Text("%.0f", dist);
            ImGui::TableNextColumn();
            ImGui::Text("%.1f, %.1f", a.world.x, a.world.y);
            ImGui::TableNextColumn();
            ImGui::Text("%08llX", static_cast<unsigned long long>(a.id));
        }
        ImGui::EndTable();
    }
}

void HudRenderer::DrawSalvagePanel(const WorldSnapshot& snap, const HudOptions& opt) {
    PanelScope panel(*this, PanelId::Items, opt, "Items");
    if (!panel) return;
    // live items carry a location; synthetic ones (M0 fake data) do not
    const bool live = snap.itemCount > 0 && snap.items[0].location != kItemLocationUnknown;
    ImGui::Text("%u items %s", snap.itemCount,
                live ? "(equipped + backpack)" : "(synthetic M0 data)");
    ImGui::Separator();

    if (ImGui::BeginTable("items", 6,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_Resizable,
                          ImVec2(560.0f, 300.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Rarity");
        ImGui::TableSetupColumn("Ancient");
        ImGui::TableSetupColumn("Verdict");
        ImGui::TableHeadersRow();
        for (uint16_t i = 0; i < snap.itemCount; ++i) {
            const ItemSnapshot& it = snap.items[i];
            // rows are labelled by item name and duplicates are normal (4x the same
            // consumable): scope each row's widgets by its index
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (it.location == kItemLocationBackpack || it.location == kItemLocationStash)
                ImGui::Text("%s r%u c%u", ItemLocationName(it.location), it.gridY, it.gridX);
            else
                ImGui::TextUnformatted(ItemLocationName(it.location));
            ImGui::TableNextColumn();
            // span-all-columns selectable: whole-row hover highlight + click selection
            char label[96];
            if (it.identified) {
                snprintf(label, sizeof(label), "%s", it.name);
            } else {
                snprintf(label, sizeof(label), "(unided)");
            }
            if (ImGui::Selectable(label, selectedRow_ == i, ImGuiSelectableFlags_SpanAllColumns))
                selectedRow_ = i;
            if (!it.identified) {
                // The unided reveal: what the item really is under the "?" - the
                // real name when known (live), else just the type (synthetic data)
                const char* reveal = it.name[0] != '\0' ? it.name : it.typeName;
                if (it.ancient || it.primal) {
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "-> %s%s", reveal,
                                       it.primal ? " [PRIMAL]" : " [ANCIENT]");
                } else if (it.name[0] != '\0') {
                    ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.1f, 1.0f), "-> %s", reveal);
                } else {
                    ImGui::TextDisabled("-> %s", reveal);
                }
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(it.typeName);
            ImGui::TableNextColumn();
            switch (it.rarity) {  // D3's item colours
                case ItemRarity::Legendary: ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.1f, 1.0f), "Legendary"); break;
                case ItemRarity::Set:       ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.3f, 1.0f), "Set"); break;
                case ItemRarity::Rare:      ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.3f, 1.0f), "Rare"); break;
                case ItemRarity::Magic:     ImGui::TextColored(ImVec4(0.45f, 0.55f, 1.0f, 1.0f), "Magic"); break;
                case ItemRarity::Unknown:   ImGui::TextDisabled("..."); break;  // properties still loading
                default:                    ImGui::TextUnformatted(RarityName(it.rarity));
            }
            ImGui::TableNextColumn();
            if (it.primal)       ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Primal");
            else if (it.ancient) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Ancient");
            else                 ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            const KeepReason why = WhyKept(it, layout_.safeArea, layout_.salvageRules, snap.items, snap.itemCount);
            switch (VerdictOf(why)) {
                case SalvageVerdict::Junk: ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", KeepReasonText(why)); break;
                case SalvageVerdict::Keep: ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", KeepReasonText(why)); break;
                default: ImGui::TextDisabled("%s", KeepReasonText(why));
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ---------------------------------------------------------------------------
// Panel framework: one dock bar bottom-right with a tab per visible panel.
// Hovering a tab (or an open panel body) expands it in place - view-only while
// the overlay is click-through. a click on the tab pins it open; dragging a
// panel then moves it, and the position persists (fractions of window size).
// ---------------------------------------------------------------------------
static const char* PanelName(PanelId id) {
    switch (id) {
        case PanelId::Info: return "Info";
        case PanelId::Drops: return "Drops";
        case PanelId::Items: return "Items";
        case PanelId::Actors: return "Actors";
        case PanelId::Settings: return "Settings";
    }
    return "?";
}

// Anchor point (and ImGui pivot) in a screen corner, `inset` px from the edges.
static void CornerAnchor(int corner, ImVec2 display, float inset, ImVec2* pos, ImVec2* pivot) {
    const bool right = corner == 0 || corner == 2, bottom = corner == 0 || corner == 1;
    *pos = ImVec2(right ? display.x - 12.f : 12.f, bottom ? display.y - inset : inset);
    *pivot = ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f);
}

HudRenderer::PanelView HudRenderer::ViewOf(PanelId id) {
    const int i = static_cast<int>(id);
    return {&layout_.panelPinned[i], &layout_.panelX[i], &layout_.panelY[i], &layout_.panelW[i], &layout_.panelH[i],
            &panelPos_[i], &panelSize_[i], &panelHoverUntil_[i], &panelResizable_[i], &panelMoved_[i],
            id != PanelId::Settings};
}

HudRenderer::PanelView HudRenderer::ViewOf(PluginPanel& p) {
    MinimapLayout::PluginPanelState& st = St(p);
    return {&st.pinned, &st.x, &st.y, &st.w, &st.h, &p.pos, &p.size, &p.hoverUntil, &p.resizable,
            &p.moved, true};
}

bool HudRenderer::PanelOpenView(const PanelView& v, const HudOptions& opt, const char* title, ImVec2 defaultSize) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 cur(opt.cursorX, opt.cursorY);
    // hovered: cursor inside last frame's window rect or the dock tab
    const bool inRect = opt.cursorX >= 0.f && (*v.size).x > 0.f &&
                        cur.x >= (*v.pos).x - 4 && cur.x <= (*v.pos).x + (*v.size).x + 4 &&
                        cur.y >= (*v.pos).y - 4 && cur.y <= (*v.pos).y + (*v.size).y + 4;
    if (inRect) (*v.hoverUntil) = (float)ImGui::GetTime() + 0.30f;  // linger
    // Settings is an editor, not a peek: it opens only when pinned (click on its tab)
    const bool peek = v.peekable && ImGui::GetTime() < (*v.hoverUntil);
    const bool expanded = *v.pinned || peek;
    if (!expanded) {
        (*v.size) = ImVec2(0.f, 0.f);  // no stale rect: a collapsed panel has no hover area
        return false;
    }
    // docked panels open above the dock bar; moved panels keep their position.
    // While the user drags the title bar ImGui owns the position.
    const ImVec2 display = io.DisplaySize;
    const ImGuiWindow* moving = ImGui::GetCurrentContext()->MovingWindow;
    const bool beingMoved = moving != nullptr && std::strcmp(moving->Name, title) == 0;
    if (!beingMoved) {
        if ((*v.x) >= 0.f)
            ImGui::SetNextWindowPos(ImVec2((*v.x) * display.x, (*v.y) * display.y),
                                    ImGuiCond_Always);
        else {
            ImVec2 pos, pivot;
            CornerAnchor(layout_.dockCorner, display, 44.f, &pos, &pivot);  // just beside the dock bar
            ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
        }
    }
    ImGui::SetNextWindowBgAlpha(layout_.panelAlpha);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    (*v.resizable) = defaultSize.x > 0.f;
    if ((*v.resizable)) {
        const ImVec2 size = (*v.w) > 0.f
                                ? ImVec2((*v.w) * display.x, (*v.h) * display.y)
                                : defaultSize;
        ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(kSmallestPanel, ImVec2(display.x, display.y));
    } else {
        flags |= ImGuiWindowFlags_AlwaysAutoResize;
    }
    if (!opt.mouseLive) flags |= ImGuiWindowFlags_NoInputs;  // until the cursor is over it (hot rect) it is only drawn
    bool keepOpen = true;
    const bool wasPinned = *v.pinned;
    const bool visible = ImGui::Begin(title, wasPinned ? &keepOpen : nullptr, flags);  // a pinned panel has an X
    if (wasPinned && !keepOpen) {  // closed with the X: unpin and collapse now, no hover peek on the spot it was in
        ImGui::End();
        *v.pinned = false;
        *v.hoverUntil = 0.f;
        *v.size = ImVec2(0.f, 0.f);
        SaveLayout();
        return false;
    }
    if (!visible) {
        ImGui::End();
        return false;
    }
    if (opt.mouseLive) {
        ImGui::PushStyleColor(ImGuiCol_Text, *v.pinned ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f)
                                                                    : ImVec4(0.6f, 0.6f, 0.6f, 1.0f));
        if (ImGui::SmallButton(*v.pinned ? "pinned" : "pin")) {
            *v.pinned = !*v.pinned;
            SaveLayout();
        }
        ImGui::PopStyleColor();
        if ((*v.x) >= 0.f) {
            ImGui::SameLine();
            if (ImGui::SmallButton("dock")) {  // back to the bottom-right corner
                (*v.x) = (*v.y) = -1.f;
                SaveLayout();
            }
        }
        ImGui::Separator();
    }
    return true;
}

void HudRenderer::PanelEndView(const PanelView& v, bool wasOpen) {
    if (!wasOpen) return;
    ImGuiWindow* win = ImGui::GetCurrentWindow();  // before End(): that pops it
    (*v.pos) = win->Rect().Min;
    (*v.size) = win->Rect().GetSize();
    const bool moving = ImGui::GetCurrentContext()->MovingWindow == win;
    ImGui::End();
    if ((*v.resizable) && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {  // resize finished
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float w = (*v.size).x / display.x, h = (*v.size).y / display.y;
        if (std::abs(w - (*v.w)) > 0.002f || std::abs(h - (*v.h)) > 0.002f) {
            (*v.w) = w;
            (*v.h) = h;
            SaveLayout();
        }
    }
    // Follow the title-bar drag in the layout every frame, so the forced position of the
    // next frame (PanelOpen) is where the panel was dropped; write the file on release.
    if (moving) {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        (*v.x) = (*v.pos).x / display.x;
        (*v.y) = (*v.pos).y / display.y;
        (*v.moved) = true;
    } else if ((*v.moved)) {
        (*v.moved) = false;
        SaveLayout();
    }
}

void HudRenderer::DrawDock(const HudOptions& opt) {
    // a slim bar of tabs, bottom-right; a click (interactive mode) toggles pin
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (layout_.dockAutoHide && dockSize_.x > 0.f && !opt.inputInteractive) {
        bool anyOpen = false;  // a panel is showing: keep the dock to go with it
        for (int i = 0; i < kPanels; ++i) anyOpen |= panelSize_[i].x > 0.f;
        for (const PluginPanel& p : pluginPanels_) anyOpen |= p.size.x > 0.f;
        const float m = 40.0f;  // proximity margin around the dock
        const bool closeToDock = opt.cursorX >= dockPos_.x - m && opt.cursorX <= dockPos_.x + dockSize_.x + m &&
                          opt.cursorY >= dockPos_.y - m && opt.cursorY <= dockPos_.y + dockSize_.y + m;
        if (!anyOpen && !closeToDock) return;
    }
    ImVec2 pos, pivot;
    CornerAnchor(layout_.dockCorner, display, 12.f, &pos, &pivot);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.05f, 0.08f,
                          opt.mouseLive ? std::min(1.0f, layout_.dockAlpha + 0.3f) : layout_.dockAlpha));
    if (ImGui::Begin("##dock", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_AlwaysAutoResize |
                         (opt.mouseLive ? 0 : ImGuiWindowFlags_NoInputs))) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.85f, 0.9f, 1.0f));
        bool first = true;
        for (int i = 0; i < MinimapLayout::kPanelCount; ++i) {
            if (layout_.panelHidden[i] || i == static_cast<int>(PanelId::Settings)) continue;  // Settings: last, below
            const bool pinned = layout_.panelPinned[i];
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  pinned ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f) : ImVec4(0.85f, 0.85f, 0.9f, 1.0f));
            if (!first) ImGui::SameLine();
            first = false;
            if (ImGui::Button(PanelName(static_cast<PanelId>(i)))) {
                layout_.panelPinned[i] = !layout_.panelPinned[i];
                SaveLayout();
            }
            ImGui::PopStyleColor();
            // cursor test, not IsItemHovered: the dock ignores input while click-through
            const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            if (opt.cursorX >= lo.x && opt.cursorX <= hi.x && opt.cursorY >= lo.y && opt.cursorY <= hi.y)
                panelHoverUntil_[i] = (float)ImGui::GetTime() + 0.30f;
        }
        for (PluginPanel& p : pluginPanels_) {
            if (St(p).hidden || p.off) continue;
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  St(p).pinned ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f) : ImVec4(0.85f, 0.85f, 0.9f, 1.0f));
            if (!first) ImGui::SameLine();
            first = false;
            if (ImGui::Button(p.label.c_str())) {
                St(p).pinned = !St(p).pinned;
                SaveLayout();
            }
            ImGui::PopStyleColor();
            const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            if (opt.cursorX >= lo.x && opt.cursorX <= hi.x && opt.cursorY >= lo.y && opt.cursorY <= hi.y)
                p.hoverUntil = static_cast<float>(ImGui::GetTime()) + 0.30f;
        }
        {  // Settings, always the rightmost tab: a cogwheel (the UI font has no such glyph, so it is drawn)
            constexpr int kSettings = static_cast<int>(PanelId::Settings);
            const bool pinned = layout_.panelPinned[kSettings];
            const float side = ImGui::GetFrameHeight();
            if (!first) ImGui::SameLine();
            if (ImGui::Button("##dock_settings", ImVec2(side, side))) {
                layout_.panelPinned[kSettings] = !pinned;
                SaveLayout();
            }
            const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
            const ImVec2 c((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
            const float r = side * 0.27f, tooth = side * 0.14f;
            const ImU32 col = ImGui::GetColorU32(pinned ? ImVec4(1.0f, 0.8f, 0.3f, 1.0f) : ImVec4(0.85f, 0.85f, 0.9f, 1.0f));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            for (int k = 0; k < 8; ++k) {
                const float a = static_cast<float>(k) * 0.7853982f;  // pi / 4
                const ImVec2 dir(std::cos(a), std::sin(a));
                dl->AddLine(ImVec2(c.x + dir.x * r, c.y + dir.y * r), ImVec2(c.x + dir.x * (r + tooth), c.y + dir.y * (r + tooth)),
                            col, std::max(2.0f, side * 0.15f));
            }
            dl->AddCircle(c, r, col, 20, std::max(1.5f, side * 0.1f));
            dl->AddCircle(c, r * 0.4f, col, 12, std::max(1.0f, side * 0.07f));
            if (opt.mouseLive && ImGui::IsItemHovered()) ImGui::SetTooltip("Settings");
        }
        ImGui::PopStyleColor();
        dockPos_ = ImGui::GetWindowPos();
        dockSize_ = ImGui::GetWindowSize();
    }
    ImGui::End();
    ImGui::PopStyleColor();
}

void HudRenderer::DrawInfo(const WorldSnapshot& snap, const HudOptions& opt, double fps,
                           const char* sourceName) {
    PanelScope panel(*this, PanelId::Info, opt, "Info");
    if (!panel) return;
    ImGui::Text("D3Hud M0 | source: %s", sourceName);
    ImGui::Text("frame %llu  %.0f fps", static_cast<unsigned long long>(snap.frameIndex), fps);
    ImGui::Text("actors %u  items %u", snap.actorCount, snap.itemCount);
    ImGui::Text("player (%.1f, %.1f)", snap.playerPos.x, snap.playerPos.y);
    ImGui::Text("map orientation %d: %s", opt.mapOrientation,
                MapOrientationName(opt.mapOrientation));
    if (ReaderStatus* rs = opt.reader) {
        ImGui::Separator();
        if (rs->running) {
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "reader running (pid %lu)%s", rs->pid,
                               rs->connected ? "" : ", connecting...");
            ImGui::SameLine();
            if (ImGui::SmallButton("Stop reader")) rs->stopClicked = true;
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "reader stopped");
            ImGui::SameLine();
            if (ImGui::SmallButton("Start reader")) rs->startClicked = true;
        }
        if (rs->error[0] != '\0') ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", rs->error);
        if (rs->line[0] != '\0') ImGui::TextDisabled("%.70s", rs->line);
    }
    ImGui::Separator();
    if (opt.inputInteractive) {
        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "MOUSE CAPTURED EVERYWHERE (F8: release)");
    } else {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "Mouse is captured only over panels while the interact key is held (F8: capture all, for calibration)");
    }
    {
        char k[3][32];
        for (int h = 0; h < 3; ++h) KeyName(layout_.hotkeys[h], k[h], sizeof(k[h]));
        ImGui::Text("%s click-through | %s panels | %s quit",
                k[MinimapLayout::kHkClickThrough], k[MinimapLayout::kHkPanels], k[MinimapLayout::kHkQuit]);
    }
}

// Labels above legendary/set/bonus items lying in the world, like the game's own
// item labels but with what the item really is: "Ancient Puzzle Ring".
void HudRenderer::DrawGroundLabels(const WorldSnapshot& snap, const HudOptions& opt) {
    const LabelStyle& L = layout_.labels;
    if (!L.enabled) return;
    const Vec2 center = opt.haveLabelCenter ? opt.labelCenter : snap.playerPos;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize() * L.scale;
    for (uint16_t i = 0; i < snap.actorCount; ++i) {
        const ActorSnapshot& a = snap.actors[i];
        if (a.kind != ActorKind::GroundItem || a.itemRarity == ItemRarity::Unknown || a.name[0] == '\0')
            continue;
        const bool bonus = (a.itemFlags & kItemFlagBonus) != 0;
        const bool isSet = a.itemRarity == ItemRarity::Set, isLegendary = a.itemRarity == ItemRarity::Legendary;
        const bool anc = (a.itemFlags & (kItemFlagAncient | kItemFlagPrimal)) != 0;
        const bool armory = (a.itemFlags & kItemFlagArmory) != 0 && L.markArmory;
        bool pass = armory || (bonus && L.showBonus);
        if (!pass) {
            switch (L.mode) {
                case 1:  pass = (isSet || isLegendary) && anc; break;
                case 2:  pass = isSet; break;
                default: pass = isSet || isLegendary; break;
            }
        }
        if (!pass) continue;
        const float dz = HeightAbovePlayer(a, snap);
        Vec2 p;
        if (!WorldToScreen(a.world, dz, center, display.x, display.y, &p)) continue;
        char label[kNameLen + 24];
        snprintf(label, sizeof(label), "%s%s%s", armory ? "Armory: " : "",
                 (a.itemFlags & kItemFlagPrimal)    ? "Primal "
                 : (a.itemFlags & kItemFlagAncient) ? "Ancient "
                                                    : "",
                 a.name);
        const auto rgba = [](uint32_t rgb, int alpha) { return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, alpha); };
        const bool primal = (a.itemFlags & kItemFlagPrimal) != 0;
        ImU32 col = primal ? rgba(L.colPrimal, 255) : DropColor(L, a.itemRarity, bonus);
        ImU32 plate = IM_COL32(0, 0, 0, static_cast<int>(L.bgAlpha * 255.f));
        ImU32 border = 0;
        if (armory) {  // an item of a loadout: a red plate with white text, over everything else
            plate = rgba(L.colArmory, 235);
            col = IM_COL32(255, 255, 255, 255);
        } else if (L.fill && anc && (isSet || isLegendary)) {  // ancient / primal: a filled plate, black text
            plate = rgba(isSet ? L.colSet : L.colLegendary, 200);
            col = IM_COL32(0, 0, 0, 255);
            if (primal) border = rgba(L.colPrimal, 245);
        }
        if (L.circles) {  // a ring on the floor under the item: pulsing and bigger when it matters
            const bool big = armory || anc;
            const float radius = armory ? 3.5f : anc ? 2.2f : 1.5f;
            const float pulse = big ? 0.85f + 0.15f * std::sin(static_cast<float>(ImGui::GetTime()) * 12.566f) : 1.0f;
            constexpr int kPoints = 28;
            ImVec2 ring[kPoints];
            bool visible = true;
            for (int k = 0; k < kPoints && visible; ++k) {
                const float ang = static_cast<float>(k) * 6.2831853f / kPoints;
                Vec2 q;
                visible = WorldToScreen({a.world.x + radius * pulse * std::cos(ang), a.world.y + radius * pulse * std::sin(ang)}, dz,
                                        center, display.x, display.y, &q);
                ring[k] = ImVec2(q.x, q.y);
            }
            if (visible) {
                const ImU32 ringCol = armory ? rgba(L.colArmory, 255) : primal ? rgba(L.colPrimal, 255) : DropColor(L, a.itemRarity, bonus);
                dl->AddConvexPolyFilled(ring, kPoints, (ringCol & 0x00FFFFFFu) | (static_cast<ImU32>(48) << IM_COL32_A_SHIFT));
                dl->AddPolyline(ring, kPoints, (ringCol & 0x00FFFFFFu) | (static_cast<ImU32>(210) << IM_COL32_A_SHIFT), ImDrawFlags_Closed, 2.0f);
            }
        }
        const ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label);
        const ImVec2 tl(p.x - ts.x * 0.5f, p.y - ts.y - 6.0f);  // centred just above the item
        const ImVec2 a0(tl.x - 4.0f, tl.y - 2.0f), a1(tl.x + ts.x + 4.0f, tl.y + ts.y + 2.0f);
        dl->AddRectFilled(a0, a1, plate, 3.0f);
        if (border != 0) dl->AddRect(a0, a1, border, 3.0f, 0, 2.0f);
        dl->AddText(font, fontSize, tl, col, label);
    }
}

// Record every legendary/set item the reader reports on the ground (once per item).
void HudRenderer::UpdateDrops(const WorldSnapshot& snap) {
    for (uint16_t i = 0; i < snap.itemCount; ++i) {
        const ItemSnapshot& it = snap.items[i];
        if (it.location != kItemLocationGround) continue;
        // counted once, whatever happens to the log; the same id on another item is one the game has given out again
        const auto [seen, isNew] = dropsSeen_.try_emplace(it.id, it.snoId);
        if (!isNew && seen->second == it.snoId) continue;
        seen->second = it.snoId;
        DropEntry e;
        e.item = it;
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_s(&local, &now);
        std::strftime(e.time, sizeof(e.time), "%H:%M:%S", &local);
        drops_.push_back(e);
        if (it.bonus) ++sessBonus_; else ++sessDrops_;
        sessAncient_ += it.ancient ? 1 : 0;
        sessPrimal_ += it.primal ? 1 : 0;
        if (haveRun_) {
            ++run_.drops;
            run_.ancient += it.ancient ? 1 : 0;
            run_.primal += it.primal ? 1 : 0;
        }
        const DropStyle& D = layout_.drops;
        const bool alert = (it.primal && D.alertPrimal) || (it.ancient && D.alertAncient);
        if (alert && ImGui::GetTime() > 3.0) {  // not for items already lying there at startup
            if (D.sound) MessageBeep(it.primal ? MB_ICONEXCLAMATION : MB_ICONASTERISK);
            if (D.flash) {
                flashUntil_ = ImGui::GetTime() + 1.2;
                flashRgb_ = it.primal ? layout_.labels.colPrimal : layout_.items.colAncient;
            }
        }
    }
    const size_t cap = static_cast<size_t>(std::max(0, layout_.drops.maxEntries));
    if (cap > 0 && drops_.size() > cap)
        drops_.erase(drops_.begin(), drops_.begin() + static_cast<std::ptrdiff_t>(drops_.size() - cap));
}

static void FormatDuration(double seconds, char* out, size_t n) {
    const int s = static_cast<int>(std::max(0.0, seconds));
    if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, n, "%02d:%02d", s / 60, s % 60);
}

// A run is a rift with all its floors, or a stay in another place (a bounty zone, the town, ...): that one ends when the
// place changes. Which of them the list shows is the user's choice (Settings > Drops).
void HudRenderer::UpdateRuns(const WorldSnapshot& snap) {
    const double now = ImGui::GetTime();
    if (sessionStartT_ < 0.0) sessionStartT_ = now;
    rift_.Update(now, snap.ui.riftOpen, snap.ui.riftProgress, snap.worldSnoId);
    const int rift = rift_.Current();
    const uint32_t place = rift != 0 ? 0 : snap.worldSnoId;
    if (rift == 0 && place == 0) return;  // loading
    if (haveRun_ && rift == run_.rift && place == run_.place) {
        run_.seconds = rift != 0 ? rift_.Seconds() : now - runStartT_;
        return;
    }
    if (haveRun_) {
        runs_.push_back(run_);
        if (runs_.size() > 300) runs_.erase(runs_.begin());
    }
    haveRun_ = true;
    if (rift != 0)
        if (const auto before = std::ranges::find(runs_, rift, &RunEntry::rift); before != runs_.end()) {
            run_ = *before;  // back from the town: the same rift goes on
            runs_.erase(before);
            return;
        }
    run_ = RunEntry();
    run_.rift = rift;
    run_.greater = rift != 0 && rift_.Greater();
    run_.place = place;
    runStartT_ = now;
    const std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &t);
    std::strftime(run_.start, sizeof(run_.start), "%H:%M:%S", &local);
}

void HudRenderer::ResetSession() {
    sessDrops_ = sessAncient_ = sessPrimal_ = sessBonus_ = 0;
    sessionStartT_ = ImGui::GetTime();
    runs_.clear();
    if (haveRun_) {
        run_.drops = run_.ancient = run_.primal = 0;
        runStartT_ = sessionStartT_;
    }
}

void HudRenderer::DrawRunTimer(const WorldSnapshot& snap) {
    constexpr double kGreaterRiftSeconds = 900.0;
    char lines[3][96];
    ImU32 cols[3];
    int n = 0;
    const ImU32 normal = IM_COL32(230, 230, 240, 255);
    if (layout_.drops.showRunTimer && haveRun_) {
        char t[24];
        FormatDuration(run_.seconds, t, sizeof(t));
        snprintf(lines[n], sizeof(lines[0]), "Run %s", t);
        cols[n++] = normal;
    }
    double left = 0.0;
    const bool bar = layout_.drops.showRift && snap.ui.riftOpen != 0 && rift_.Current() != 0;
    const bool gr = bar && rift_.Greater();
    if (gr) {
        // the game's own timer bar when readable, else our clock since the bar appeared
        const bool fromGame = snap.ui.riftTimerFraction >= 0.0f;
        left = fromGame ? kGreaterRiftSeconds * (1.0 - snap.ui.riftTimerFraction)
                        : kGreaterRiftSeconds - (ImGui::GetTime() - rift_.Start());
        char t[24];
        FormatDuration(std::max(0.0, left), t, sizeof(t));
        snprintf(lines[n], sizeof(lines[0]), "GR timer %s left%s", t, fromGame ? "" : " (est.)");
        cols[n++] = left < 60.0 ? IM_COL32(255, 90, 90, 255) : left < 180.0 ? IM_COL32(255, 200, 70, 255) : normal;
    }
    if (bar && rift_.Full()) {
        snprintf(lines[n], sizeof(lines[0]), "Rift 100%%   guardian");
        cols[n++] = normal;
    } else if (bar) {
        char eta[24] = "--", spare[32] = "";
        const double etaSec = rift_.Eta();
        if (etaSec >= 0.0) FormatDuration(etaSec, eta, sizeof(eta));
        if (gr && etaSec >= 0.0) {  // at this pace: progress is full in `eta`, compared with the time left (boss fight not counted)
            char t[24];
            FormatDuration(std::fabs(left - etaSec), t, sizeof(t));
            snprintf(spare, sizeof(spare), "  %s%s", left >= etaSec ? "+" : "-", t);
        }
        snprintf(lines[n], sizeof(lines[0]), "Rift %.0f%%   ETA %s%s", rift_.Progress() * 100.0f, eta, spare);
        cols[n++] = (gr && etaSec >= 0.0 && left < etaSec) ? IM_COL32(255, 120, 90, 255) : normal;
    }
    if (n == 0) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    float y = 6.0f;
    for (int i = 0; i < n; ++i) {
        const ImVec2 ts = ImGui::CalcTextSize(lines[i]);
        const ImVec2 at(ds.x * 0.5f - ts.x * 0.5f, y);
        dl->AddRectFilled(ImVec2(at.x - 6, at.y - 2), ImVec2(at.x + ts.x + 6, at.y + ts.y + 2), IM_COL32(0, 0, 0, 140), 4.f);
        dl->AddText(at, cols[i], lines[i]);
        y += ts.y + 6.0f;
    }
}

bool HudRenderer::ExportDropsCsv(const std::filesystem::path& path) const {
    File f = OpenFile(path, L"w");
    if (f == nullptr) return false;
    fprintf(f, "time,name,type,rarity,ancient,primal,bonus%s", "\n");
    for (const DropEntry& d : drops_) {
        fprintf(f, "%s,\"%s\",%s,%s,%d,%d,%d%s", d.time, d.item.name, d.item.typeName, RarityName(d.item.rarity),
                d.item.ancient ? 1 : 0, d.item.primal ? 1 : 0, d.item.bonus ? 1 : 0, "\n");
    }
    return true;
}

// The drop log, newest first: still on the ground, picked up (now in the
// backpack/equipped) or gone (out of range, salvaged, despawned).
void HudRenderer::DrawDropsPanel(const WorldSnapshot& snap, const HudOptions& opt) {
    PanelScope panel(*this, PanelId::Drops, opt, "Drops");
    if (!panel) return;
    {
        const double now = ImGui::GetTime(), secs = now - sessionStartT_;
        char ses[24], run[24];
        FormatDuration(secs, ses, sizeof(ses));
        FormatDuration(run_.seconds, run, sizeof(run));
        const double perHour = secs >= 60.0 ? sessDrops_ * 3600.0 / secs : 0.0;
        ImGui::Text("Session %s   current run %s", ses, run);
        ImGui::Text("%d legendary/set", sessDrops_);
        if (secs >= 60.0) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%.1f/h)", perHour);
        }
        ImGui::SameLine();
        ImGui::Text("| %d ancient", sessAncient_);
        if (sessDrops_ > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%.0f%%)", 100.0 * sessAncient_ / sessDrops_);
        }
        ImGui::SameLine();
        ImGui::Text("| %d primal | %d bonus", sessPrimal_, sessBonus_);
        if (ImGui::SmallButton("Clear log")) drops_.clear();
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset session stats")) ResetSession();
    }
    if (ImGui::BeginTable("drops", 5,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_Resizable,
                          ImVec2(560.0f, 220.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Ancient", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 75.0f);
        ImGui::TableHeadersRow();
        for (size_t k = drops_.size(); k-- > 0;) {
            const ItemSnapshot& it = drops_[k].item;
            const char* status = "gone";
            for (uint16_t i = 0; i < snap.itemCount; ++i) {
                if (snap.items[i].id != it.id) continue;
                status = snap.items[i].location == kItemLocationGround ? "on ground" : "picked up";
                break;
            }
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(drops_[k].time);
            ImGui::TableNextColumn();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(DropColor(layout_.labels, it.rarity, it.bonus != 0)), "%s",
                               it.name);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", it.typeName);
            ImGui::TableNextColumn();
            if (it.primal)       ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "PRIMAL");
            else if (it.ancient) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Ancient");
            else                 ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            if (!strcmp(status, "on ground")) ImGui::TextUnformatted(status);
            else                              ImGui::TextDisabled("%s", status);
        }
        ImGui::EndTable();
    }
    if (ImGui::CollapsingHeader("Runs")) {
        if (ImGui::BeginTable("runs", 6,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY,
                              ImVec2(560.0f, 130.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Start", ImGuiTableColumnFlags_WidthFixed, 70.0f);
            ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 70.0f);
            ImGui::TableSetupColumn("Drops", ImGuiTableColumnFlags_WidthFixed, 55.0f);
            ImGui::TableSetupColumn("Ancient", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("Primal", ImGuiTableColumnFlags_WidthFixed, 55.0f);
            ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            auto row = [&](const RunEntry& r, bool live) {
                if (r.rift == 0 && !layout_.drops.runsElsewhere) return;
                if (r.seconds < layout_.drops.minRunSeconds && !live) return;
                char t[24];
                FormatDuration(r.seconds, t, sizeof(t));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (live) ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "%s", r.start);
                else ImGui::TextUnformatted(r.start);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(t);
                ImGui::TableNextColumn();
                ImGui::Text("%d", r.drops);
                ImGui::TableNextColumn();
                ImGui::Text("%d", r.ancient);
                ImGui::TableNextColumn();
                ImGui::Text("%d", r.primal);
                ImGui::TableNextColumn();
                if (r.rift != 0) ImGui::Text("%s%s", r.greater ? "Greater Rift" : "Rift", live ? "  (now)" : "");
                else ImGui::TextDisabled("place %u%s", r.place, live ? "  (now)" : "");  // the number the Time tracker page shows
            };
            if (haveRun_) row(run_, true);
            for (size_t k = runs_.size(); k-- > 0;) row(runs_[k], false);
            ImGui::EndTable();
        }
    }
}

// "A" (ancient) / "P" (primal), with the augment rank in front ("125A"), in the
// top-left corner of every such item icon the
// game currently shows: backpack and equipment (inventory open) and the selected
// stash tab (stash open). Geometry comes from the game's own UI controls.
void HudRenderer::DrawItemBadges(const WorldSnapshot& snap) {
    const ItemStyle& S = layout_.items;
    if (!S.badges || (!snap.ui.inventoryOpen && !snap.ui.stashOpen)) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    for (uint16_t i = 0; i < snap.itemCount; ++i) {
        const ItemSnapshot& it = snap.items[i];
        const bool armory = it.armory && S.markArmory;
        const bool gem = it.gemRank != 0 && S.gemRank;
        const bool tag = it.tag[0] != '\0' && S.cacheTag;
        if (!it.ancient && !it.primal && !armory && !gem && !tag) continue;
        UiRect ui;
        if (!ItemScreenRect(snap.ui, it.location, it.gridX, it.gridY, it.height, &ui)) continue;
        const UiRect r = UiToScreen(ui, display.x, display.y);
        const float cell = std::min(r.x1 - r.x0, r.y1 - r.y0);
        if (cell < 8.0f) continue;  // control not laid out (yet)
        if (armory) {  // a small shield in its own corner (Items settings), so it does not sit on the A/P badge
            const float h = std::clamp(cell * 0.30f, 11.0f, 26.0f) * S.badgeScale, w = h * 0.84f;
            const bool right = S.armoryCorner == 1 || S.armoryCorner == 3, bottom = S.armoryCorner >= 2;
            const float x = right ? r.x1 - w - 4.0f : r.x0 + 3.0f, y = bottom ? r.y1 - h - 3.0f : r.y0 + 3.0f;
            const ImVec2 shield[6] = {{x, y + h * 0.06f},        {x + w * 0.5f, y}, {x + w, y + h * 0.06f},
                                      {x + w, y + h * 0.56f},    {x + w * 0.5f, y + h}, {x, y + h * 0.56f}};
            const uint32_t c = S.colArmory;
            dl->AddConvexPolyFilled(shield, 6, IM_COL32(0, 0, 0, 190));
            const ImVec2 inner[6] = {{x + w * 0.14f, y + h * 0.16f}, {x + w * 0.5f, y + h * 0.1f}, {x + w * 0.86f, y + h * 0.16f},
                                     {x + w * 0.86f, y + h * 0.54f}, {x + w * 0.5f, y + h * 0.84f}, {x + w * 0.14f, y + h * 0.54f}};
            dl->AddConvexPolyFilled(inner, 6, IM_COL32((c >> 16) & 255, (c >> 8) & 255, c & 255, 245));
        }
        // small texts on a dark plate: the legendary gem's rank (its own corner), a Horadric Cache's act and level
        auto plate = [&](const char* text, float size, uint32_t rgb, bool right, bool bottom) {
            const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
            const ImVec2 p(right ? r.x1 - ts.x - 7.0f : r.x0 + 3.0f, bottom ? r.y1 - ts.y - 2.0f : r.y0 + 2.0f);
            dl->AddRectFilled(p, ImVec2(p.x + ts.x + 4.0f, p.y + ts.y), IM_COL32(0, 0, 0, 170), 3.0f);
            dl->AddText(font, size, ImVec2(p.x + 2.0f, p.y), IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255), text);
        };
        if (gem) {
            char rank[8];
            snprintf(rank, sizeof(rank), "%u", it.gemRank);
            plate(rank, std::clamp(cell * 0.28f, 11.0f, 24.0f) * S.badgeScale, S.colGem, S.gemCorner == 1 || S.gemCorner == 3,
                  S.gemCorner >= 2);
        }
        if (tag) plate(it.tag, std::clamp(cell * 0.26f, 10.0f, 22.0f) * S.badgeScale, 0xFFFFFF, true, true);
        if (!it.ancient && !it.primal) continue;
        const float size = std::clamp(cell * 0.32f, 12.0f, 28.0f) * S.badgeScale;
        // "A"/"P", prefixed by the Caldesann's augment gem rank if any ("125A")
        char label[8];
        if (it.augmentRank && S.badgeAugment) snprintf(label, sizeof(label), "%u%s", it.augmentRank, it.primal ? "P" : "A");
        else snprintf(label, sizeof(label), "%s", it.primal ? "P" : "A");
        const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
        const bool right = S.badgeCorner == 1 || S.badgeCorner == 3, bottom = S.badgeCorner >= 2;
        const ImVec2 p(right ? r.x1 - ts.x - 7.0f : r.x0 + 3.0f, bottom ? r.y1 - ts.y - 2.0f : r.y0 + 2.0f);
        const uint32_t rgb = it.primal ? S.colPrimal : S.colAncient;
        const ImU32 col = IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
        dl->AddRectFilled(p, ImVec2(p.x + ts.x + 4.0f, p.y + ts.y), IM_COL32(0, 0, 0, 170), 3.0f);
        dl->AddText(font, size, ImVec2(p.x + 2.0f, p.y), col, label);
    }
}

// Auto salvage: the safe area (green cells, never salvaged) whenever the
// inventory is open, the items that would be salvaged (red X) while the
// salvage tab is open, and a small control panel. Safe cells are toggled by
// clicking them in "edit" mode (F8: the overlay must take the clicks).
void HudRenderer::DrawAutoSalvage(const WorldSnapshot& snap, HudOptions& opt) {
    if (opt.salvage == nullptr || !snap.ui.inventoryOpen) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const UiRect grid = UiToScreen(snap.ui.backpack, display.x, display.y);
    const float cw = (grid.x1 - grid.x0) / kBackpackCols, ch = (grid.y1 - grid.y0) / kBackpackRows;
    if (cw < 4.0f || ch < 4.0f) return;  // not laid out
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    SafeArea& safe = layout_.safeArea;
    // where something would be destroyed: at the anvil and at the cube (see Settings > Auto salvage)
    const bool showSafe = !layout_.safeOnlyAtAnvil || snap.ui.salvageOpen || (snap.ui.cubeOpen && snap.ui.cubeRecipesOpen);
    if (!showSafe) editSafeArea_ = false;

    // safe cells: edit by clicking (only while the overlay takes input)
    if (showSafe && editSafeArea_ && opt.mouseLive && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::GetIO().WantCaptureMouse) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const int cx = static_cast<int>((m.x - grid.x0) / cw), cy = static_cast<int>((m.y - grid.y0) / ch);
        if (m.x >= grid.x0 && m.y >= grid.y0 && cx < kBackpackCols && cy < kBackpackRows) {
            safe.Toggle(cx, cy);
            SaveLayout();
        }
    }
    if (showSafe) {
        for (int y = 0; y < kBackpackRows; ++y)
            for (int x = 0; x < kBackpackCols; ++x) {
                const ImVec2 a(grid.x0 + x * cw + 1, grid.y0 + y * ch + 1), b(grid.x0 + (x + 1) * cw - 1, grid.y0 + (y + 1) * ch - 1);
                if (safe.Has(x, y)) {
                    dl->AddRectFilled(a, b, IM_COL32(60, 220, 90, editSafeArea_ ? 90 : 45));
                    dl->AddRect(a, b, IM_COL32(60, 220, 90, 200), 0.f, 0, 1.5f);
                } else if (editSafeArea_) {
                    dl->AddRect(a, b, IM_COL32(255, 255, 255, 60));
                }
            }

        // toolbar under the backpack: the edit toggle works without F8 (hot rect, see main.cpp)
        ImGui::SetNextWindowPos(ImVec2(grid.x0, grid.y1 + 6.0f), ImGuiCond_Always);
        if (ImGui::Begin("##safe_toolbar", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav)) {
            if (ImGui::Button(editSafeArea_ ? "Done editing safe area" : "Edit safe area")) editSafeArea_ = !editSafeArea_;
            ImGui::SameLine();
            ImGui::TextDisabled(editSafeArea_ ? "click cells to toggle" : "%d safe cells", safe.Count());
            const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
            opt.AddHot(editSafeArea_ ? std::min(p.x, grid.x0) : p.x, editSafeArea_ ? std::min(p.y, grid.y0) : p.y,
                       editSafeArea_ ? std::max(p.x + s.x, grid.x1) : p.x + s.x, p.y + s.y);
        }
        ImGui::End();
    }

    // preview: what a salvage run would destroy
    int candidates = 0;
    for (uint16_t i = 0; i < snap.itemCount; ++i) {
        const ItemSnapshot& it = snap.items[i];
        if (!IsSalvageCandidate(it, safe, layout_.salvageRules, snap.items, snap.itemCount)) continue;
        ++candidates;
        if (!snap.ui.salvageOpen || !layout_.salvagePreview) continue;
        UiRect ui;
        if (!ItemScreenRect(snap.ui, it.location, it.gridX, it.gridY, it.height, &ui)) continue;
        const UiRect r = UiToScreen(ui, display.x, display.y);
        const ImU32 red = Rgba(layout_.salvagePreviewRgb, 210);
        dl->AddRect(ImVec2(r.x0 + 2, r.y0 + 2), ImVec2(r.x1 - 2, r.y1 - 2), red, 0.f, 0, 2.0f);
        const float m = std::min(r.x1 - r.x0, r.y1 - r.y0) * 0.25f;
        const ImVec2 c((r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f);
        dl->AddLine(ImVec2(c.x - m, c.y - m), ImVec2(c.x + m, c.y + m), red, 2.0f);
        dl->AddLine(ImVec2(c.x - m, c.y + m), ImVec2(c.x + m, c.y - m), red, 2.0f);
    }

    // The salvage button sits under the game's own anvil button and only exists
    // while the blacksmith's salvage tab is open. The owner turns the overlay
    // interactive while the cursor is over it (salvageButton*), so no F8 needed.
    if (!snap.ui.salvageOpen || snap.ui.salvageButton.x1 <= snap.ui.salvageButton.x0) return;
    SalvageStatus& st = *opt.salvage;
    const UiRect anvil = UiToScreen(snap.ui.salvageButton, display.x, display.y);
    ImGui::SetNextWindowPos(ImVec2(anvil.x0, anvil.y1 + 6.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(anvil.x1 - anvil.x0, 160.0f), 0.0f),
                                        ImVec2(FLT_MAX, FLT_MAX));
    if (ImGui::Begin("##salvage_button", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoNav)) {
        if (st.running) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "SALVAGING - Esc or move mouse to stop");
        } else if (candidates > 0) {
            char label[48];
            snprintf(label, sizeof(label), "Salvage %d item(s)", candidates);
            const bool armed = layout_.salvageConfirm && ImGui::GetTime() < salvageArmedUntil_;
            if (armed) snprintf(label, sizeof(label), "Click again: salvage %d!", candidates);
            if (ImGui::Button(label, ImVec2(-FLT_MIN, 0.0f))) {
                if (!layout_.salvageConfirm || armed) {
                    st.startClicked = true;
                    salvageArmedUntil_ = 0.0;
                } else {
                    salvageArmedUntil_ = ImGui::GetTime() + 4.0;  // confirm within 4 s
                }
            }
        } else {
            ImGui::TextDisabled("nothing to salvage");
        }
        if (st.status[0] != '\0') ImGui::TextDisabled("%s", st.status);
        const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
        opt.AddHot(p.x, p.y, p.x + s.x, p.y + s.y);
    }
    ImGui::End();
}

// Kanai's Cube: a small panel under the Transmute button while the cube and its recipe pages are open. The runner
// only works on the recipe page the user taught us (the page number is text the reader cannot read), so the first
// time the panel asks "is this the Upgrade Rare page?".
void HudRenderer::DrawCubePanel(const WorldSnapshot& snap, HudOptions& opt) {
    const UiLayout& ui = snap.ui;
    if (opt.cube == nullptr || !ui.cubeOpen || !ui.cubeRecipesOpen || !ui.inventoryOpen) return;
    if (ui.cubeTransmuteButton.x1 <= ui.cubeTransmuteButton.x0) return;
    CubeStatus& st = *opt.cube;
    CubeRules& rules = layout_.cubeRules;
    static const std::unordered_set<uint64_t> kNoneRejected;
    const std::unordered_set<uint64_t>& rejected = st.rejected != nullptr ? *st.rejected : kNoneRejected;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const UiRect btn = UiToScreen(ui.cubeTransmuteButton, display.x, display.y);
    ImGui::SetNextWindowPos(ImVec2(btn.x0, btn.y1 + 6.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(btn.x1 - btn.x0, 200.0f), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (ImGui::Begin("##cube_panel", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        if (st.running) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "UPGRADING - Esc or move mouse to stop");
        } else if (!CubeSigKnown(rules.upgradeSig)) {
            ImGui::TextWrapped("Open the Upgrade Rare page of the cube, then teach it to me:");
            const bool readable = ui.cubePageSig[0] != 0 || ui.cubePageSig[1] != 0;
            ImGui::BeginDisabled(!readable);
            if (ImGui::Button("This is the Upgrade Rare page", ImVec2(-FLT_MIN, 0.0f))) {
                rules.upgradeSig[0] = ui.cubePageSig[0];
                rules.upgradeSig[1] = ui.cubePageSig[1];
                SaveLayout();
            }
            ImGui::EndDisabled();
        } else if (!CubePageIs(ui, rules.upgradeSig)) {
            ImGui::TextDisabled("go to the Upgrade Rare page");
        } else {
            const int candidates =
                CountUpgradeCandidates(snap.items, snap.itemCount, {rules, layout_.safeArea, layout_.salvageRules}, rejected);
            const int affordable = UpgradeRareAffordable(snap.wallet);
            int n = std::min(candidates, affordable);
            if (rules.maxPerRun > 0) n = std::min(n, rules.maxPerRun);
            if (n > 0) {
                char label[56];
                snprintf(label, sizeof(label), "Upgrade %d rare(s)", n);
                const bool armed = rules.confirm && ImGui::GetTime() < cubeArmedUntil_;
                if (armed) snprintf(label, sizeof(label), "Click again: upgrade %d!", n);
                if (ImGui::Button(label, ImVec2(-FLT_MIN, 0.0f))) {
                    if (!rules.confirm || armed) {
                        st.startClicked = true;
                        cubeArmedUntil_ = 0.0;
                    } else {
                        cubeArmedUntil_ = ImGui::GetTime() + 4.0;  // confirm within 4 s
                    }
                }
            } else if (candidates == 0) {
                ImGui::TextDisabled("no rares to upgrade (the safe area and items\nyou never salvage are left alone)");
            } else {
                ImGui::TextDisabled("not enough materials");
            }
        }
        if (st.status[0] != '\0') ImGui::TextDisabled("%s", st.status);
        const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
        opt.AddHot(p.x, p.y, p.x + s.x, p.y + s.y);
    }
    ImGui::End();
}

// Settings > Kanai's Cube
void HudRenderer::DrawCubeSettings() {
    CubeRules& R = layout_.cubeRules;
    bool ch = false;
    ImGui::TextWrapped("Turns the rares in the backpack into legendaries at Kanai's Cube (recipe \"Upgrade Rare Item\"): "
                       "right-click the item into the cube, Fill, Transmute, flip a page forward and back. It sends real mouse "
                       "clicks to the game. Open the cube on the Upgrade Rare page; the button appears under Transmute.");
    ImGui::SeparatorText("Safety");
    ch |= ImGui::Checkbox("confirm before starting (click the button twice)", &R.confirm);
    ch |= ImGui::Checkbox("keep items that are in an Armory loadout", &R.protectArmory);
    ImGui::TextDisabled("Rares in the safe area, and item types and names that are never salvaged (Settings > Auto salvage), are\n"
                        "never used. Esc, moving the mouse, closing the cube or the inventory, or the game losing focus stops a\n"
                        "run at once.");
    ImGui::SliderInt("max transmutes per run (0 = no limit)", &R.maxPerRun, 0, 250);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SliderInt("extra delay between clicks (ms)", &R.extraDelayMs, 0, 500);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SeparatorText("Recipe page");
    if (CubeSigKnown(R.upgradeSig)) {
        ImGui::TextDisabled("The Upgrade Rare page is learned (%08X%08X).", R.upgradeSig[1], R.upgradeSig[0]);
        if (ImGui::SmallButton("forget it (the panel asks again)")) {
            R.upgradeSig[0] = R.upgradeSig[1] = 0;
            ch = true;
        }
    } else {
        ImGui::TextDisabled("Not learned yet: open the cube on the Upgrade Rare page and use the panel under Transmute.");
    }
    if (ch) SaveLayout();
}

// Settings > Auto salvage: what is protected and where (the button itself lives
// at the blacksmith).
void HudRenderer::DrawSalvageSettings() {
    SalvageRules& R = layout_.salvageRules;
    bool ch = false;
    ImGui::Checkbox("edit safe area", &editSafeArea_);
    ImGui::SameLine();
    ImGui::TextDisabled("(open the inventory, click backpack cells; %d safe cells)", layout_.safeArea.Count());
    ch |= ImGui::Checkbox("show the safe area and its editor only at the salvage tab and Kanai's Cube", &layout_.safeOnlyAtAnvil);
    ImGui::TextDisabled("The safe area and the two \"never salvage\" lists below also keep rares out of Kanai's Cube.");
    ch |= ImGui::Checkbox("keep ancient/primal of equipped", &R.protectEquippedAncients);
    ch |= ImGui::Checkbox("keep items that are in an Armory loadout", &R.protectArmory);
    ch |= ImGui::Checkbox("keep every ancient", &R.keepAncient);
    ImGui::SameLine();
    ch |= ImGui::Checkbox("keep every primal", &R.keepPrimal);

    ImGui::SeparatorText("Rarities that may be salvaged");
    static const char* kRarities[5] = {"Common", "Magic", "Rare", "Legendary", "Set"};
    for (int i = 0; i < 5; ++i) {
        bool on = ((R.rarityMask >> i) & 1) != 0;
        if (ImGui::Checkbox(kRarities[i], &on)) {
            R.rarityMask = on ? (R.rarityMask | (1u << i)) : (R.rarityMask & ~(1u << i));
            ch = true;
        }
        if (i < 4) ImGui::SameLine();
    }

    ImGui::SeparatorText("Never salvage these item types");
    for (int f = 0; f < kGearFamilyCount; ++f) {
        bool never = ((R.neverFamilies >> f) & 1) != 0;
        if (ImGui::Checkbox(GearFamilyName(f), &never)) {
            R.neverFamilies = never ? (R.neverFamilies | (1u << f)) : (R.neverFamilies & ~(1u << f));
            ch = true;
        }
        if (f % 5 != 4 && f + 1 < kGearFamilyCount) ImGui::SameLine();
    }

    ImGui::SeparatorText("Never salvage these items (by name)");
    {
        char names[513];
        snprintf(names, sizeof(names), "%s", R.neverNames.c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##never_names", "e.g. Puzzle Ring; Ring of Royal Grandeur", names, sizeof(names)))
            R.neverNames = names;
        ch |= ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::SmallButton("+ Puzzle Ring") && !NameInList(R.neverNames, "Puzzle Ring")) {
            if (!R.neverNames.empty()) R.neverNames += "; ";
            R.neverNames += "Puzzle Ring";
            ch = true;
        }
        ImGui::TextDisabled("Separate names with ';'. Any item whose name contains one of them is kept (upper/lower case ignored).");
    }

    ImGui::SeparatorText("Speed");
    ch |= ImGui::Checkbox("use the game's \"salvage all blue / yellow\" buttons when safe", &R.useGameSalvageAll);
    ImGui::TextDisabled("Pressed only if every blue/yellow item in the backpack may be salvaged (none in the safe area, no\n"
                        "protected type, all of them within the run limit); otherwise they are clicked one by one.");
    ch |= ImGui::Checkbox("fast mode: click ordinary items without waiting for each to vanish", &R.burst);
    ImGui::TextDisabled("Legendary and set items are always done one at a time (they ask for confirmation).");
    ImGui::SeparatorText("Run safety");
    ch |= ImGui::Checkbox("confirm before starting (click the anvil button twice)", &layout_.salvageConfirm);
    ImGui::SliderInt("max items per run (0 = no limit)", &R.maxPerRun, 0, 100);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SliderInt("extra delay between clicks (ms)", &R.extraDelayMs, 0, 500);
    ch |= ImGui::IsItemDeactivatedAfterEdit();

    ImGui::SeparatorText("Preview");
    ch |= ImGui::Checkbox("mark items a run would salvage", &layout_.salvagePreview);
    {
        float c[3] = {((layout_.salvagePreviewRgb >> 16) & 255) / 255.f, ((layout_.salvagePreviewRgb >> 8) & 255) / 255.f,
                      (layout_.salvagePreviewRgb & 255) / 255.f};
        ImGui::SameLine();
        if (ImGui::ColorEdit3("mark colour", c, ImGuiColorEditFlags_NoInputs)) {
            layout_.salvagePreviewRgb = (static_cast<uint32_t>(c[0] * 255.f + 0.5f) << 16) |
                                        (static_cast<uint32_t>(c[1] * 255.f + 0.5f) << 8) |
                                        static_cast<uint32_t>(c[2] * 255.f + 0.5f);
            ch = true;
        }
    }
    ImGui::TextDisabled("The Salvage button appears under the anvil when the blacksmith's salvage tab is open.");
    if (ch) SaveLayout();
}

// Two columns: the panels on the left, the selected one's settings on the right.
// Settings > Hotkeys: click an action, then press the new key. Polled with
// GetAsyncKeyState because a registered hotkey never reaches the window as a key event.
void HudRenderer::DrawHotkeySettings() {
    hotkeyPageDrawn_ = true;
    ImGui::TextDisabled("Click a key, then press the new one. Esc cancels; Backspace unbinds a panel toggle.");
    if (ImGui::BeginTable("hotkeys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
        for (int h = 0; h < MinimapLayout::kHotkeyCount; ++h) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kHotkeyLabels[h]);
            ImGui::TableNextColumn();
            ImGui::PushID(h);
            char name[48];
            if (captureHotkey_ == h) snprintf(name, sizeof(name), "press a key...");
            else KeyName(layout_.hotkeys[h], name, sizeof(name));
            if (ImGui::Button(name, ImVec2(170.0f * layout_.uiScale, 0.0f))) {
                captureHotkey_ = captureHotkey_ == h ? -1 : h;
                captureReady_ = false;
            }
            ImGui::PopID();
        }
        // every panel a plugin adds can be opened by a key as well (unbound until chosen here)
        for (size_t i = 0; i < pluginPanels_.size() && i < static_cast<size_t>(MinimapLayout::kHotkeyCount + kMaxPluginHotkeys); ++i) {
            if (static_cast<int>(i) >= kMaxPluginHotkeys) break;
            PluginPanel& p = pluginPanels_[i];
            const int h = MinimapLayout::kHotkeyCount + static_cast<int>(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("Toggle panel: %s", p.title.c_str());
            ImGui::TableNextColumn();
            ImGui::PushID(h);
            char name[48];
            if (captureHotkey_ == h) snprintf(name, sizeof(name), "press a key...");
            else KeyName(St(p).hotkey, name, sizeof(name));
            if (ImGui::Button(name, ImVec2(170.0f * layout_.uiScale, 0.0f))) {
                captureHotkey_ = captureHotkey_ == h ? -1 : h;
                captureReady_ = false;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (captureHotkey_ < 0) return;
    int pressed = 0;
    for (int vk = 8; vk < 255 && pressed == 0; ++vk) {
        const bool mouse = vk <= VK_XBUTTON2, mod = (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
                           vk == VK_LWIN || vk == VK_RWIN;
        if (!mouse && !mod && (GetAsyncKeyState(vk) & 0x8000)) pressed = vk;
    }
    if (pressed == 0) {
        captureReady_ = true;  // wait until the key that started the capture is released
    } else if (captureReady_) {
        const int h = captureHotkey_;
        // the action's key: a built-in action, or (from kHotkeyCount up) a plugin panel
        auto keyOf = [this](int action) -> uint8_t& {
            return action < MinimapLayout::kHotkeyCount ? layout_.hotkeys[action]
                                                        : layout_.pluginPanels[pluginPanels_[action - MinimapLayout::kHotkeyCount].id].hotkey;
        };
        if (pressed == VK_BACK && h >= MinimapLayout::kHkPanelFirst) {
            keyOf(h) = 0;
        } else if (pressed != VK_ESCAPE) {
            const int total = MinimapLayout::kHotkeyCount + static_cast<int>(std::min<size_t>(pluginPanels_.size(), kMaxPluginHotkeys));
            for (int o = 0; o < total; ++o)  // one action per key
                if (o != h && keyOf(o) == pressed) keyOf(o) = 0;
            keyOf(h) = static_cast<uint8_t>(pressed);
        }
        captureHotkey_ = -1;
        captureReady_ = false;
        hotkeysDirty_ = true;
        SaveLayout();
    }
}

// Settings > Profiles: whole setups (layout, markers, labels, hotkeys, safe area) as
// d3hud.<name>.ini files next to d3hud.ini.
void HudRenderer::DrawProfileSettings() {
    const std::filesystem::path dir = layoutPath_.parent_path();
    if (profilesDirty_) {
        profilesDirty_ = false;
        profiles_ = ListProfiles(dir);
    }
    ImGui::TextDisabled("A profile stores everything in d3hud.ini: panel layout, markers, labels, hotkeys, safe area.");
    ImGui::SetNextItemWidth(200.0f * layout_.uiScale);
    ImGui::InputText("##profile_name", profileName_, sizeof(profileName_));
    ImGui::SameLine();
    if (ImGui::Button("Save current as profile")) {
        const std::string name = CleanProfileName(profileName_);
        if (!name.empty()) {
            layoutStatus_ = layout_.Save(ProfilePath(dir, name)) ? "profile saved" : "profile save failed";
            profilesDirty_ = true;
        }
    }
    ImGui::Separator();
    if (profiles_.empty()) ImGui::TextDisabled("no profiles yet");
    std::string toDelete;
    for (const std::string& name : profiles_) {
        ImGui::PushID(name.c_str());
        ImGui::TextUnformatted(name.c_str());
        ImGui::SameLine(220.0f * layout_.uiScale);
        if (ImGui::SmallButton("Load")) {
            MinimapLayout fresh;
            // what the profile says nothing about (a plugin that is newer than it) stays where it is
            fresh.pluginPanels = layout_.pluginPanels;
            fresh.pluginBoxes = layout_.pluginBoxes;
            if (fresh.Load(ProfilePath(dir, name))) {
                layout_ = std::move(fresh);
                hotkeysDirty_ = true;
                layoutStatus_ = layout_.Save(layoutPath_) ? "profile loaded" : "profile loaded (save failed)";
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete")) toDelete = name;
        ImGui::PopID();
    }
    if (!toDelete.empty()) {
        std::error_code ec;
        std::filesystem::remove(ProfilePath(dir, toDelete), ec);
        profilesDirty_ = true;
    }
    ImGui::TextDisabled("%s", layoutStatus_);
}

// Settings > Reader / diagnostics, plus the housekeeping buttons.
void HudRenderer::DrawReaderSettings() {
    bool ch = false;
    ch |= ImGui::Checkbox("start the reader together with the overlay (live mode)", &layout_.readerAutostart);
    ImGui::SliderInt("reader publish rate (Hz)", &layout_.readerHz, 15, 120);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::TextDisabled("The rate applies the next time the reader starts (Info panel: Stop, then Start reader).");
    ImGui::SeparatorText("On-screen diagnostics (bottom-left)");
    ch |= ImGui::Checkbox("fps and actor/item counts", &layout_.diagFps);
    ch |= ImGui::Checkbox("reader state, last log line and errors", &layout_.diagReader);
    ImGui::SeparatorText("Files");
    ImGui::TextDisabled("%s", Utf8(layoutPath_).c_str());
    if (ImGui::Button("Open settings folder"))
        ShellExecuteW(nullptr, L"open", layoutPath_.parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::SameLine();
    const bool armed = ImGui::GetTime() < resetArmedUntil_;
    ImGui::PushStyleColor(ImGuiCol_Button, armed ? ImVec4(0.75f, 0.2f, 0.2f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Button));
    if (ImGui::Button(armed ? "Click again to reset EVERYTHING" : "Reset everything...")) {
        if (armed) {
            layout_ = MinimapLayout();
            hotkeysDirty_ = true;
            resetArmedUntil_ = 0.0;
            layoutStatus_ = layout_.Save(layoutPath_) ? "everything reset" : "reset (save failed)";
        } else {
            resetArmedUntil_ = ImGui::GetTime() + 4.0;
        }
    }
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Reset also clears the safe area, panel layout and hotkeys (profiles are kept).");
    if (ch) SaveLayout();
}

// On-screen diagnostics, bottom-left: fps/counts and the reader's state.
void HudRenderer::DrawDiagnostics(const WorldSnapshot& snap, const HudOptions& opt, double fps) {
    if (!layout_.diagFps && !(layout_.diagReader && opt.reader != nullptr)) return;
    char lines[4][160];
    ImU32 cols[4];
    int n = 0;
    if (layout_.diagReader && opt.reader != nullptr) {
        // what the reader cannot see (a table the game rebuilt, a dialog it never found): shown once it has lasted a few
        // seconds, so the usual moments of looking things up do not flash
        const ReaderHealth& h = snap.health;
        char bad[150] = {};
        size_t len = 0;
        for (int i = 0; i < kHealthSources; ++i) {
            const auto st = static_cast<HealthState>(h.state[i]);
            if (st != HealthState::Degraded && st != HealthState::Missing) continue;
            len += static_cast<size_t>(snprintf(bad + len, sizeof(bad) - len, "%s%s %s", len ? ", " : "",
                                                HealthSourceName(static_cast<HealthSource>(i)),
                                                st == HealthState::Missing ? "missing" : "degraded"));
            if (len >= sizeof(bad) - 24) break;
        }
        if (h.actorsDropped > 0 && len < sizeof(bad) - 24)
            snprintf(bad + len, sizeof(bad) - len, "%s%u actors over the limit", len ? ", " : "", h.actorsDropped);
        if (bad[0] == '\0') {
            healthBadSince_ = 0.0;
        } else {
            if (healthBadSince_ == 0.0) healthBadSince_ = ImGui::GetTime();
            if (ImGui::GetTime() - healthBadSince_ > 4.0) {
                snprintf(lines[n], sizeof(lines[n]), "reader sees badly: %s", bad);
                cols[n++] = IM_COL32(255, 170, 50, 255);
            }
        }
    }
    if (layout_.diagFps) {
        snprintf(lines[n], sizeof(lines[n]), "%.0f fps | actors %u | items %u | frame %llu", fps, snap.actorCount,
                 snap.itemCount, static_cast<unsigned long long>(snap.frameIndex));
        cols[n++] = IM_COL32(220, 220, 230, 255);
    }
    if (layout_.diagReader && opt.reader != nullptr) {
        const ReaderStatus& rs = *opt.reader;
        snprintf(lines[n], sizeof(lines[n]), "reader: %s", rs.running ? (rs.connected ? "running, connected" : "running, connecting...") : "stopped");
        cols[n++] = rs.running && rs.connected ? IM_COL32(110, 255, 130, 255) : IM_COL32(255, 170, 50, 255);
        if (rs.error[0] != '\0') {
            snprintf(lines[n], sizeof(lines[n]), "%.150s", rs.error);
            cols[n++] = IM_COL32(255, 100, 100, 255);
        } else if (rs.line[0] != '\0' && n < 3) {
            snprintf(lines[n], sizeof(lines[n]), "%.150s", rs.line);
            cols[n++] = IM_COL32(170, 170, 180, 255);
        }
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    float y = ds.y - 12.0f - lh * n;
    for (int i = 0; i < n; ++i, y += lh) {
        const ImVec2 ts = ImGui::CalcTextSize(lines[i]);
        dl->AddRectFilled(ImVec2(10.f, y - 1.f), ImVec2(14.f + ts.x, y + ts.y + 1.f), IM_COL32(0, 0, 0, 150), 3.f);
        dl->AddText(ImVec2(12.f, y), cols[i], lines[i]);
    }
}

// Stash search: a box above the stash grid. Words are matched against name, type,
// rarity and flags (see ItemSearch.h); matches get an outline, everything else is
// dimmed, in the stash tab and backpack that are on screen. Other tabs with matches
// are listed. Typing works through the overlay's keyboard hand-off (main.cpp).
void HudRenderer::UpdateStashCache(const WorldSnapshot& snap) {
    if (!snap.ui.stashOpen) {
        lastStashTab_ = -1;
        return;
    }
    if (snap.ui.stashPage >= 0 && snap.ui.stashPage < 4 && snap.ui.stashTabMask != 0)
        pageTabCount_[snap.ui.stashPage] = std::popcount(static_cast<unsigned>(snap.ui.stashTabMask));
    if (snap.ui.stashTab < 0) return;  // no tab selected for a moment (button animation): keep the state
    const double now = ImGui::GetTime();
    const int tab = std::min(63, static_cast<int>(snap.ui.stashTab));
    if (tab != lastStashTab_) {
        lastStashTab_ = tab;
        stashTabSince_ = now;
    }
    std::vector<ItemSnapshot> byTab[64];
    for (uint16_t i = 0; i < snap.itemCount; ++i)
        if (snap.items[i].location == kItemLocationStash)
            byTab[std::min(63, snap.items[i].gridY / kStashRowsPerTab)].push_back(snap.items[i]);
    for (int t = 0; t < 64; ++t)
        if (!byTab[t].empty()) {  // the reader reports this tab: it is complete
            stashCache_[t] = std::move(byTab[t]);
            stashSeen_[t] = true;
        }
    // an empty open tab is empty only once it has been shown for a moment (the reader may still be loading)
    constexpr double kDwell = 0.6;  // shown this long with no items reported: the tab is empty
    if (stashCache_[tab].empty() ? !stashSeen_[tab] && now - stashTabSince_ > kDwell
                                 : now - stashTabSince_ > kDwell && snap.itemCount > 0) {
        bool live = false;
        for (uint16_t i = 0; i < snap.itemCount && !live; ++i)
            live = snap.items[i].location == kItemLocationStash && snap.items[i].gridY / kStashRowsPerTab == tab;
        if (!live) {  // shown for a while and the reader reports nothing there: the tab is empty
            stashCache_[tab].clear();
            stashSeen_[tab] = true;
        }
    }
}

void HudRenderer::DrawItemSearch(const WorldSnapshot& snap, HudOptions& opt) {
    const ItemStyle& S = layout_.items;
    // a search belongs to one visit at the stash: closing it clears the box (before the early return below)
    if (stashWasOpen_ && !snap.ui.stashOpen) searchQuery_[0] = '\0';
    stashWasOpen_ = snap.ui.stashOpen;
    if (!S.search || (!snap.ui.stashOpen && !snap.ui.inventoryOpen)) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const bool active = searchQuery_[0] != '\0';
    const ImU32 outline = Rgba(S.searchRgb, 255), dim = IM_COL32(0, 0, 0, static_cast<int>(S.searchDim * 255.f));

    UpdateStashCache(snap);
    // matches per global stash tab (page * 5 + tab; the item's gridY / 10) from the cache, and
    // in the bags / on the body from the live snapshot
    int perTab[64] = {};
    int inBags = 0;
    if (active) {
        for (int t = 0; t < 64; ++t)
            for (const ItemSnapshot& it : stashCache_[t])
                if (ItemMatchesQuery(it, searchQuery_)) ++perTab[t];
        for (uint16_t i = 0; i < snap.itemCount; ++i)
            if (snap.items[i].location != kItemLocationStash && ItemMatchesQuery(snap.items[i], searchQuery_)) ++inBags;
    }

    if (snap.ui.stashOpen) {
        // the box sits BELOW the stash grid: the tab and page buttons are above it
        const UiRect grid = UiToScreen(snap.ui.stash, display.x, display.y);
        if (grid.x1 - grid.x0 > 8.0f) {
            ImGui::SetNextWindowPos(ImVec2(grid.x0, grid.y1 + 6.0f), ImGuiCond_Always, ImVec2(0.0f, 0.0f));
            if (ImGui::Begin("##stash_search", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
                ImGui::SetNextItemWidth(std::max(220.0f, grid.x1 - grid.x0 - 60.0f * layout_.uiScale));
                ImGui::InputTextWithHint("##q", "find: name, type, ancient, primal, set... (all words)", searchQuery_,
                                         sizeof(searchQuery_));
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) searchQuery_[0] = '\0';
                if (active) {
                    int total = inBags;
                    for (int c : perTab) total += c;
                    ImGui::TextDisabled("%d match(es) in the stash%s", total - inBags, inBags ? ", + some in the bags" : "");
                }
                const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
                opt.AddHot(p.x, p.y, p.x + sz.x, p.y + sz.y);
            }
            ImGui::End();
        }
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    // Stash buttons: red fill = not indexed yet (a page: none of its five tabs seen; fainter when only
    // some were), yellow + count = matches. The game's button rects overlap their neighbours, so each
    // box is limited to the pitch between buttons.
    if (snap.ui.stashOpen) {
        auto screen = [&](const UiRect& ui) { return UiToScreen(ui, display.x, display.y); };
        auto pitch = [&](const UiRect* rects, int n, unsigned mask, bool horizontal) {
            float c[8], best = 0.0f;
            int m = 0;
            for (int i = 0; i < n; ++i) {
                if (((mask >> i) & 1) == 0) continue;  // button does not exist
                const UiRect r = screen(rects[i]);
                if (r.x1 - r.x0 >= 4.0f && r.y1 - r.y0 >= 4.0f) c[m++] = horizontal ? (r.x0 + r.x1) * 0.5f : (r.y0 + r.y1) * 0.5f;
            }
            std::sort(c, c + m);
            for (int i = 1; i < m; ++i) best = (best == 0.0f) ? c[i] - c[i - 1] : std::min(best, c[i] - c[i - 1]);
            return best;
        };
        const float pitchX = pitch(snap.ui.stashPageRect, 4, snap.ui.stashPageMask, true);
        const float pitchY = pitch(snap.ui.stashTabRect, 5, snap.ui.stashTabMask, false);
        auto box = [&](const UiRect& ui, float px, float py, float inset, ImVec2* a, ImVec2* b) {
            const UiRect r = screen(ui);
            if (r.x1 - r.x0 < 4.0f || r.y1 - r.y0 < 4.0f) return false;  // control not laid out
            const float cx = (r.x0 + r.x1) * 0.5f, cy = (r.y0 + r.y1) * 0.5f;
            const float w = (px > 0.0f ? std::min(r.x1 - r.x0, px - 4.0f) : r.x1 - r.x0) * 0.5f - inset;
            const float h = (py > 0.0f ? std::min(r.y1 - r.y0, py - 4.0f) : r.y1 - r.y0) * 0.5f - inset;
            *a = ImVec2(cx - w, cy - h);
            *b = ImVec2(cx + w, cy + h);
            return w > 1.0f && h > 1.0f;
        };
        auto mark = [&](const UiRect& ui, float px, float py, float unindexed, int count) {
            ImVec2 a, b;
            if (unindexed > 0.0f && S.markIndexed && box(ui, px, py, 2.0f, &a, &b))
                dl->AddRectFilled(a, b, IM_COL32(230, 50, 50, static_cast<int>(unindexed * 255.f)));
            if (count > 0 && box(ui, px, py, 1.0f, &a, &b)) {
                dl->AddRect(a, b, outline, 0.f, 0, 3.0f);
                char n[16];
                snprintf(n, sizeof(n), "%d", count);
                const ImVec2 ts = ImGui::CalcTextSize(n);
                const ImVec2 at(b.x - ts.x - 3.0f, a.y + 1.0f);
                dl->AddRectFilled(ImVec2(at.x - 2, at.y), ImVec2(at.x + ts.x + 2, at.y + ts.y), IM_COL32(0, 0, 0, 200), 3.f);
                dl->AddText(at, outline, n);
            }
        };
        const int shownPage = snap.ui.stashPage >= 0 ? snap.ui.stashPage : (snap.ui.stashTab >= 0 ? snap.ui.stashTab / 5 : 0);
        for (int pg = 0; pg < 4; ++pg) {
            if (((snap.ui.stashPageMask >> pg) & 1) == 0) continue;  // page not owned
            const int tabs = pageTabCount_[pg] > 0 ? pageTabCount_[pg] : 5;  // unknown until the page was shown
            int seen = 0, matches = 0;
            for (int t = 0; t < 5; ++t) {
                seen += stashSeen_[pg * 5 + t] ? 1 : 0;
                matches += perTab[pg * 5 + t];
            }
            mark(snap.ui.stashPageRect[pg], pitchX, 0.0f, seen == 0 ? 0.35f : seen < tabs ? 0.15f : 0.0f, matches);
        }
        for (int t = 0; t < 5; ++t) {
            if (((snap.ui.stashTabMask >> t) & 1) == 0) continue;  // this page has fewer tabs
            const int g = shownPage * 5 + t;
            mark(snap.ui.stashTabRect[t], 0.0f, pitchY, g < 64 && !stashSeen_[g] ? 0.35f : 0.0f, g < 64 ? perTab[g] : 0);
        }
    }
    if (!active) return;

    // items on screen: matches outlined, the rest dimmed
    for (uint16_t i = 0; i < snap.itemCount; ++i) {
        const ItemSnapshot& it = snap.items[i];
        UiRect ui;
        if (!ItemScreenRect(snap.ui, it.location, it.gridX, it.gridY, it.height, &ui)) continue;
        const UiRect r = UiToScreen(ui, display.x, display.y);
        if (ItemMatchesQuery(it, searchQuery_))
            dl->AddRect(ImVec2(r.x0 + 1, r.y0 + 1), ImVec2(r.x1 - 1, r.y1 - 1), outline, 0.f, 0, 3.0f);
        else
            dl->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), dim);
    }
}

// Settings > Drops: alerts, log size, CSV export.
void HudRenderer::DrawDropSettings() {
    DropStyle& D = layout_.drops;
    bool ch = false;
    ch |= ImGui::Checkbox("alert on a primal drop", &D.alertPrimal);
    ch |= ImGui::Checkbox("alert on an ancient drop", &D.alertAncient);
    ch |= ImGui::Checkbox("  play a sound", &D.sound);
    ch |= ImGui::Checkbox("  flash the screen border", &D.flash);
    ImGui::SliderInt("keep at most (0 = all)", &D.maxEntries, 0, 2000);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ch |= ImGui::Checkbox("run timer at the top of the screen", &D.showRunTimer);
    ch |= ImGui::Checkbox("rift progress and ETA at the top of the screen", &D.showRift);
    ImGui::SliderInt("list runs longer than (seconds)", &D.minRunSeconds, 0, 300);
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ch |= ImGui::Checkbox("list stays outside of rifts too (bounties, town)", &D.runsElsewhere);
    if (ImGui::Button("Reset session stats")) ResetSession();
    ImGui::SameLine();
    if (ImGui::Button("Export session to CSV")) {
        const std::filesystem::path path = layoutPath_.parent_path() / "d3hud_drops.csv";
        layoutStatus_ = ExportDropsCsv(path) ? "exported d3hud_drops.csv next to d3hud.ini" : "export failed";
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear log")) drops_.clear();
    ImGui::TextDisabled("%zu entries   %s", drops_.size(), layoutStatus_);
    if (ch) SaveLayout();
}

// Settings > Items: A/P badges on icons and the hover card.
void HudRenderer::DrawItemSettings() {
    ItemStyle& S = layout_.items;
    bool ch = false;
    ch |= ImGui::Checkbox("A/P badges on inventory and stash icons", &S.badges);
    ImGui::SliderFloat("badge size", &S.badgeScale, 0.5f, 2.5f, "x%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ch |= ImGui::Combo("badge corner", &S.badgeCorner, "Top left\0Top right\0Bottom left\0Bottom right\0");
    ch |= ImGui::Checkbox("show augment rank in front (125A)", &S.badgeAugment);
    ch |= ImGui::Checkbox("shield icon on items that are in an Armory loadout", &S.markArmory);
    ch |= ImGui::Checkbox("legendary gem rank on gear", &S.gemRank);
    ch |= ImGui::Combo("gem rank corner", &S.gemCorner, "Top left\0Top right\0Bottom left\0Bottom right\0");
    ch |= ImGui::Checkbox("act and level on Horadric Caches", &S.cacheTag);
    ch |= ImGui::Combo("armory icon corner", &S.armoryCorner, "Top left\0Top right\0Bottom left\0Bottom right\0");
    auto colour = [&](const char* name, uint32_t* rgb) {
        float c[3] = {((*rgb >> 16) & 255) / 255.f, ((*rgb >> 8) & 255) / 255.f, (*rgb & 255) / 255.f};
        if (ImGui::ColorEdit3(name, c, ImGuiColorEditFlags_NoInputs)) {
            *rgb = (static_cast<uint32_t>(c[0] * 255.f + 0.5f) << 16) | (static_cast<uint32_t>(c[1] * 255.f + 0.5f) << 8) |
                   static_cast<uint32_t>(c[2] * 255.f + 0.5f);
            ch = true;
        }
    };
    colour("ancient badge", &S.colAncient);
    ImGui::SameLine();
    colour("primal badge", &S.colPrimal);
    ImGui::SameLine();
    colour("armory icon", &S.colArmory);
    ImGui::SameLine();
    colour("gem rank", &S.colGem);
    ch |= ImGui::Checkbox("stash search box (highlights matching items)", &S.search);
    {
        float c[3] = {((S.searchRgb >> 16) & 255) / 255.f, ((S.searchRgb >> 8) & 255) / 255.f, (S.searchRgb & 255) / 255.f};
        if (ImGui::ColorEdit3("highlight colour", c, ImGuiColorEditFlags_NoInputs)) {
            S.searchRgb = (static_cast<uint32_t>(c[0] * 255.f + 0.5f) << 16) | (static_cast<uint32_t>(c[1] * 255.f + 0.5f) << 8) |
                          static_cast<uint32_t>(c[2] * 255.f + 0.5f);
            ch = true;
        }
    }
    ch |= ImGui::Checkbox("tint stash tabs and pages the search has not seen yet in red", &S.markIndexed);
    ImGui::SliderFloat("dim items that do not match", &S.searchDim, 0.0f, 0.9f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    {
        int tabs = 0, cached = 0;
        for (int t = 0; t < 64; ++t) {
            tabs += stashSeen_[t] ? 1 : 0;
            cached += static_cast<int>(stashCache_[t].size());
        }
        ImGui::TextDisabled("the search remembers %d item(s) from %d stash tab(s) opened this session", cached, tabs);
        ImGui::SameLine();
        if (ImGui::SmallButton("Forget")) {
            for (int t = 0; t < 64; ++t) {
                stashCache_[t].clear();
                stashSeen_[t] = false;
            }
        }
    }
    ImGui::SeparatorText("Hover card");
    ch |= ImGui::Combo("show the card for", &S.hoverMode, "Unidentified items only\0Every item\0Off\0");
    ImGui::SliderFloat("card opacity", &S.hoverAlpha, 0.2f, 1.0f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    if (ch) SaveLayout();
}

// Settings > Ground labels.
void HudRenderer::DrawLabelSettings() {
    LabelStyle& L = layout_.labels;
    bool ch = false;
    ch |= ImGui::Checkbox("label items on the ground", &L.enabled);
    ch |= ImGui::Combo("which items", &L.mode, "Legendary + set\0Ancient / primal only\0Sets only\0");
    ch |= ImGui::Checkbox("always label bonus drops", &L.showBonus);
    ch |= ImGui::Checkbox("filled plate for ancient / primal (like TurboHUD)", &L.fill);
    ch |= ImGui::Checkbox("red label for items of an Armory loadout (any rarity)", &L.markArmory);
    ch |= ImGui::Checkbox("ring on the floor under drops", &L.circles);
    ImGui::SliderFloat("text size", &L.scale, 0.6f, 2.5f, "x%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SliderFloat("background darkness", &L.bgAlpha, 0.0f, 1.0f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    auto colour = [&ch](const char* name, uint32_t* rgb) {
        float c[3] = {((*rgb >> 16) & 255) / 255.f, ((*rgb >> 8) & 255) / 255.f, (*rgb & 255) / 255.f};
        if (ImGui::ColorEdit3(name, c, ImGuiColorEditFlags_NoInputs)) {
            *rgb = (static_cast<uint32_t>(c[0] * 255.f + 0.5f) << 16) | (static_cast<uint32_t>(c[1] * 255.f + 0.5f) << 8) |
                   static_cast<uint32_t>(c[2] * 255.f + 0.5f);
            ch = true;
        }
    };
    colour("legendary", &L.colLegendary);
    colour("set", &L.colSet);
    colour("primal", &L.colPrimal);
    colour("bonus drop", &L.colBonus);
    colour("armory item", &L.colArmory);
    ImGui::TextDisabled("Colours also apply to the Drops panel.");
    if (ImGui::Button("Reset labels")) {
        L = LabelStyle();
        ch = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", layoutStatus_);
    if (ch) SaveLayout();
}

void HudRenderer::DrawSettings(const WorldSnapshot&, const HudOptions& opt) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    PanelScope panel(*this, PanelId::Settings, opt, "Settings",
                     ImVec2(std::max(780.0f, display.x * 0.42f), std::max(540.0f, display.y * 0.62f)));
    if (!panel) return;
    ImGui::BeginChild("##settings_list", ImVec2(150.0f * layout_.uiScale, 0.0f), true);
    const std::string* group = nullptr;
    for (int i = 0; i < static_cast<int>(settingsPages_.size()); ++i) {
        const SettingsPage& p = settingsPages_[i];
        if (group == nullptr || *group != p.group) {
            if (group != nullptr) ImGui::Spacing();
            ImGui::TextDisabled("%s", p.group.c_str());
            group = &p.group;
        }
        if (ImGui::Selectable(p.title.c_str(), settingsTab_ == i)) settingsTab_ = i;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##settings_detail", ImVec2(0.0f, 0.0f), true);  // fills the window
    settingsTab_ = std::clamp(settingsTab_, 0, static_cast<int>(settingsPages_.size()) - 1);
    const SettingsPage& page = settingsPages_[settingsTab_];
    ImGui::TextUnformatted(page.title.c_str());
    ImGui::Separator();
    if (page.draw) page.draw();
    ImGui::EndChild();
}

void HudRenderer::DrawGeneralSettings() {
    ImGui::SliderFloat("UI scale (text and widgets)", &layout_.uiScale, 0.75f, 2.5f, "x%.2f");
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveLayout();
    ImGui::TextDisabled("The Settings window can be resized by dragging its bottom-right corner.");
    ImGui::SeparatorText("Mouse");
    bool ch = ImGui::Combo("hold to use panels", &layout_.interactKey, "Alt\0Ctrl\0Shift\0nothing (hover is enough)\0");
    ImGui::TextDisabled("Without the key every click goes to the game, even over a panel or the dock.");
    ImGui::SeparatorText("Dock");
    ch |= ImGui::Combo("corner", &layout_.dockCorner, "Bottom right\0Bottom left\0Top right\0Top left\0");
    ch |= ImGui::Checkbox("auto-hide (show near the cursor or while a panel is open)", &layout_.dockAutoHide);
    ImGui::SliderFloat("dock opacity", &layout_.dockAlpha, 0.0f, 1.0f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SeparatorText("Panels");
    ImGui::SliderFloat("panel opacity", &layout_.panelAlpha, 0.2f, 1.0f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ch |= ImGui::Checkbox("compact (tighter padding)", &layout_.compact);
    if (ch) SaveLayout();
}

void HudRenderer::DrawPanelSettings(int i) {
    bool changed = false;
    bool shown = !layout_.panelHidden[i];
    changed |= ImGui::Checkbox("show in dock", &shown);
    layout_.panelHidden[i] = !shown;
    changed |= ImGui::Checkbox("keep open (pinned)", &layout_.panelPinned[i]);
    if (ImGui::Button("reset position")) {
        layout_.panelX[i] = layout_.panelY[i] = -1.f;
        changed = true;
    }
    ImGui::TextDisabled("Hover the dock tab to peek; Ctrl + click pins.%sDrag the title bar (Ctrl held) to move.", "\n");
    if (changed) SaveLayout();
}

HudRenderer::HudRenderer() { RegisterBuiltinSettingsPages(); }

void HudRenderer::AddSettingsPage(SettingsPage page) {
    const auto at = std::upper_bound(settingsPages_.begin(), settingsPages_.end(), page,
                                     [](const SettingsPage& a, const SettingsPage& b) { return a.order < b.order; });
    settingsPages_.insert(at, std::move(page));
}

bool HudRenderer::OpenSettingsPage(const std::string& id) {
    const auto it = std::ranges::find(settingsPages_, id, &SettingsPage::id);
    if (it == settingsPages_.end()) return false;
    settingsTab_ = static_cast<int>(it - settingsPages_.begin());
    layout_.panelPinned[static_cast<int>(PanelId::Settings)] = true;
    return true;
}

// The built-in pages, in list order; plugin pages go through the same AddSettingsPage.
void HudRenderer::RegisterBuiltinSettingsPages() {
    int order = 0;
    auto add = [&](const char* id, const char* title, const char* group, std::function<void()> draw) {
        AddSettingsPage({id, title, group, order += 10, std::move(draw)});
    };
    add("general", "General", "Interface", [this] { DrawGeneralSettings(); });
    add("hotkeys", "Hotkeys", "Interface", [this] { DrawHotkeySettings(); });
    add("profiles", "Profiles", "Interface", [this] { DrawProfileSettings(); });
    add("panel.info", "Info", "Panels", [this] { DrawPanelSettings(static_cast<int>(PanelId::Info)); });
    add("panel.drops", "Drops", "Panels", [this] {
        DrawPanelSettings(static_cast<int>(PanelId::Drops));
        ImGui::SeparatorText("Drop log and alerts");
        DrawDropSettings();
    });
    add("panel.items", "Items", "Panels", [this] {
        DrawPanelSettings(static_cast<int>(PanelId::Items));
        ImGui::SeparatorText("Inventory overlays");
        DrawItemSettings();
    });
    add("panel.actors", "Actors", "Panels", [this] { DrawPanelSettings(static_cast<int>(PanelId::Actors)); });
    add("minimap", "Minimap", "Features", [this] { DrawMinimapSettings(); });
    add("labels", "Ground labels", "Features", [this] { DrawLabelSettings(); });
    add("salvage", "Auto salvage", "Features", [this] { DrawSalvageSettings(); });
    add("cube", "Kanai's Cube", "Features", [this] { DrawCubeSettings(); });
    add("reader", "Reader / diagnostics", "Features", [this] { DrawReaderSettings(); });
}

// While the game shows the tooltip of an UNIDENTIFIED item: a compact card left
// of the cursor with what the item really is (name, set/legendary, ancient/primal).
// Identified items are skipped - the game's own tooltip already says it all.
void HudRenderer::DrawHoveredItem(const WorldSnapshot& snap, const HudOptions& opt) {
    if (snap.hoveredItemPlus1 == 0 || snap.hoveredItemPlus1 > snap.itemCount || opt.cursorX < 0.f) return;
    const ItemSnapshot& it = snap.items[snap.hoveredItemPlus1 - 1];
    if (layout_.items.hoverMode == 2 || (it.identified && layout_.items.hoverMode == 0)) return;
    // left of the cursor, vertically centred on it (pivot = right-middle edge),
    // flipped to the right only if it would leave the screen
    ImVec2 pos(opt.cursorX - 18.0f, opt.cursorY);
    ImVec2 pivot(1.0f, 0.5f);
    if (opt.cursorX < 280.0f) {
        pos.x = opt.cursorX + 24.0f;
        pivot.x = 0.0f;
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
    ImGui::SetNextWindowBgAlpha(layout_.items.hoverAlpha);
    if (!ImGui::Begin("##hovered_item", nullptr,
                      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                          ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                          ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    ImVec4 col(0.85f, 0.85f, 0.85f, 1.0f);
    switch (it.rarity) {
        case ItemRarity::Legendary: col = ImVec4(1.0f, 0.55f, 0.1f, 1.0f); break;
        case ItemRarity::Set:       col = ImVec4(0.3f, 1.0f, 0.3f, 1.0f); break;
        case ItemRarity::Rare:      col = ImVec4(1.0f, 1.0f, 0.3f, 1.0f); break;
        case ItemRarity::Magic:     col = ImVec4(0.45f, 0.55f, 1.0f, 1.0f); break;
        default: break;
    }
    ImGui::TextColored(col, "%s", it.name);
    ImGui::TextDisabled("%s %s%s", RarityName(it.rarity), it.typeName, it.identified ? "" : " - unidentified");
    if (it.primal)       ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "PRIMAL ANCIENT");
    else if (it.ancient) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Ancient");
    else if (it.rarity == ItemRarity::Legendary || it.rarity == ItemRarity::Set)
        ImGui::TextDisabled("not ancient");
    ImGui::End();
}

void HudRenderer::DrawPluginPanel(PluginPanel& p, const HudOptions& opt) {
    PanelScope panel(*this, p, opt);
    if (!panel) return;
    if (p.draw) p.draw();
}

void HudRenderer::AddPluginPanel(std::string id, std::string title, std::function<void()> draw, ImVec2 defaultSize) {
    PluginPanel& p = pluginPanels_.emplace_back();
    p.label = title + "##" + id;
    p.id = std::move(id);
    p.title = std::move(title);
    p.draw = std::move(draw);
    p.defaultSize = defaultSize;
    (void)St(p);  // what an earlier session saved, or a new entry
    hotkeysDirty_ = true;  // a new panel may come with a key from an earlier session
}

void HudRenderer::AddPluginBox(std::string id, std::string title, BoxDraw draw, ImVec2 defaultPos, BoxLook look) {
    PluginBox& b = pluginBoxes_.emplace_back();
    b.id = std::move(id);
    b.title = std::move(title);
    b.draw = std::move(draw);
    b.defaultPos = defaultPos;
    b.look = look;
    (void)layout_.pluginBoxes[b.id];  // where the user put it in an earlier session, or a new entry
}

void HudRenderer::SetPluginBoxOff(const std::string& id, bool off) {
    for (PluginBox& b : pluginBoxes_)
        if (b.id == id) b.off = off;
}

namespace {

// How a box looks right now: the user's choice if there is one, else what its plugin suggested, else the standard.
struct BoxStyle {
    ImU32 fill, border;
    float borderWidth, padding;
};

ImU32 ArgbColor(uint32_t argb) { return IM_COL32((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, argb >> 24); }
ImU32 RgbAlpha(uint32_t rgb, int alpha) { return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, std::clamp(alpha, 0, 255)); }

}  // namespace

// The plugins' boxes, every frame (independent of F9, like the world labels). A box is drawn by its plugin; the host puts
// a fill and a border behind it (colours the user can change) and, while the user moves boxes, a frame, the title and a
// drag area as well, and a small toolbar offers Done / Reset.
void HudRenderer::DrawPluginBoxes(HudOptions& opt) {
    if (pluginBoxes_.empty()) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float k = layout_.uiScale;
    if (editBoxes_) {
        ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, 8.f * k), ImGuiCond_Always, ImVec2(0.5f, 0.f));
        if (ImGui::Begin("##box_toolbar", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
            ImGui::TextUnformatted("Drag the boxes where you want them.");
            ImGui::SameLine();
            if (ImGui::Button("Done")) editBoxes_ = false;
            ImGui::SameLine();
            if (ImGui::Button("Reset positions")) {
                for (auto& [id, st] : layout_.pluginBoxes) st.x = st.y = kBoxUnset;
                SaveLayout();
            }
            const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
            opt.AddHot(p.x, p.y, p.x + sz.x, p.y + sz.y);
        }
        ImGui::End();
    }
    // Boxes go on the background list, under every window: the dock panels and the settings are drawn above them
    // (the foreground list is above all windows). The plugins' draw_* calls are sent there too while a box draws.
    ImDrawList* fg = ImGui::GetBackgroundDrawList();
    ImDrawList* top = ImGui::GetForegroundDrawList();  // the move frames and labels stay on top
    for (PluginBox& b : pluginBoxes_) {
        if (b.off) continue;
        MinimapLayout::PluginBoxState& st = layout_.pluginBoxes[b.id];
        BoxStyle style;
        if (st.styled) {
            style = {RgbAlpha(st.fill, st.fillAlpha), RgbAlpha(st.border, st.borderAlpha), st.borderWidth, st.padding};
        } else {
            style = {b.look.hasFill ? ArgbColor(b.look.fillArgb) : RgbAlpha(0x000000, 130),
                     b.look.hasBorder ? ArgbColor(b.look.borderArgb) : RgbAlpha(0x7A8696, 160), 1.f,
                     b.look.padding > 0.f ? b.look.padding : 6.f};
        }
        style.padding *= k;
        const Vec2 outer = BoxOrigin({st.x, st.y}, {b.defaultPos.x, b.defaultPos.y}, {b.size.x, b.size.y}, display.x, display.y);
        // the plugin draws on channel 1 and reports its size; the fill and border then go underneath, on channel 0
        fg->ChannelsSplit(2);
        fg->ChannelsSetCurrent(1);
        ImVec2 used(0.f, 0.f);
        SetPluginDrawBehindWindows(true);
        b.draw(ImVec2(outer.x + style.padding, outer.y + style.padding), &used);
        SetPluginDrawBehindWindows(false);
        fg->ChannelsSetCurrent(0);
        const bool empty = used.x <= 0.f && used.y <= 0.f;
        b.size = empty ? ImVec2(0.f, 0.f) : ImVec2(used.x + 2.f * style.padding, used.y + 2.f * style.padding);
        const ImVec2 a(outer.x, outer.y), c(outer.x + b.size.x, outer.y + b.size.y);
        if (!empty) {
            fg->AddRectFilled(a, c, style.fill, 3.f * k);
            if (style.borderWidth > 0.f) fg->AddRect(a, c, style.border, 3.f * k, 0, style.borderWidth);
        }
        fg->ChannelsMerge();
        if (!editBoxes_) continue;
        // moving: a frame around the box, even when it has nothing to show now (a minimum size keeps it findable)
        const ImVec2 shown(std::max(b.size.x, 150.f * k), std::max(b.size.y, 26.f * k));
        ImGui::SetNextWindowPos(a, ImGuiCond_Always);
        ImGui::SetNextWindowSize(shown, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
        const bool open = ImGui::Begin(("##box." + b.id).c_str(), nullptr,
                                       ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
        ImGui::PopStyleVar();
        if (open) {
            // the frame and the label go on the foreground list, on top of what the plugins draw (a window's own list is below it)
            const ImVec2 e(a.x + shown.x, a.y + shown.y);
            ImGui::InvisibleButton("##drag", shown);
            const bool active = ImGui::IsItemActive();
            top->AddRectFilled(a, e, IM_COL32(60, 170, 255, active ? 80 : 36));
            top->AddRect(a, e, IM_COL32(120, 210, 255, 240), 0.f, 0, 2.f);
            // "plugin: box", e.g. "convention: Convention of Elements" (just the title when it is the plugin's name)
            const std::string plugin = b.id.substr(0, b.id.find('.'));
            const bool same = _stricmp(plugin.c_str(), b.title.c_str()) == 0;
            const std::string label = same ? b.title : plugin + ": " + b.title;
            const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
            const float lx = std::clamp(a.x, 0.f, std::max(0.f, display.x - ts.x - 10.f));
            const ImVec2 tp(lx, a.y - ts.y - 5.f >= 0.f ? a.y - ts.y - 5.f : a.y);  // above the box; inside it at the top of the screen
            top->AddRectFilled(tp, ImVec2(tp.x + ts.x + 10.f, tp.y + ts.y + 4.f), IM_COL32(20, 90, 140, 245));
            top->AddRect(tp, ImVec2(tp.x + ts.x + 10.f, tp.y + ts.y + 4.f), IM_COL32(120, 210, 255, 255));
            top->AddText(ImVec2(tp.x + 5.f, tp.y + 2.f), IM_COL32(255, 255, 255, 255), label.c_str());
            if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
                const ImVec2 md = ImGui::GetIO().MouseDelta;
                const Vec2 moved = BoxMoved(outer, {md.x, md.y}, {shown.x, shown.y}, display.x, display.y);
                const Vec2 f = BoxFraction(moved, display.x, display.y);
                st.x = f.x;
                st.y = f.y;
            }
            if (ImGui::IsItemDeactivated()) SaveLayout();
            opt.AddHot(std::min(tp.x, a.x), std::min(tp.y, a.y), std::max(e.x, tp.x + ts.x + 10.f), e.y);
        }
        ImGui::End();
    }
}

// Settings page of the plugin: move it, and pick its look (the host draws the fill and border).
void HudRenderer::DrawPluginBoxSettings(const std::string& id) {
    for (PluginBox& b : pluginBoxes_) {
        if (b.id != id) continue;
        MinimapLayout::PluginBoxState& st = layout_.pluginBoxes[b.id];
        ImGui::PushID(b.id.c_str());
        ImGui::TextUnformatted(b.title.c_str());
        ImGui::SameLine();
        if (ImGui::Button(editBoxes_ ? "Done moving" : "Move on the screen")) editBoxes_ = !editBoxes_;
        if (!st.styled) {  // start from what it looks like now, so the first edit changes just that
            st.fill = b.look.hasFill ? (b.look.fillArgb & 0xFFFFFFu) : 0x000000u;
            st.fillAlpha = b.look.hasFill ? static_cast<int>(b.look.fillArgb >> 24) : 130;
            st.border = b.look.hasBorder ? (b.look.borderArgb & 0xFFFFFFu) : 0x7A8696u;
            st.borderAlpha = b.look.hasBorder ? static_cast<int>(b.look.borderArgb >> 24) : 160;
            st.borderWidth = 1.f;
            st.padding = b.look.padding > 0.f ? b.look.padding : 6.f;
        }
        bool changed = false;
        auto colour = [&](const char* label, uint32_t& rgb, int& alpha) {
            float c[4] = {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, alpha / 255.f};
            if (!ImGui::ColorEdit4(label, c, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar)) return;
            const auto byte = [](float f) { return static_cast<uint32_t>(std::clamp(f, 0.f, 1.f) * 255.f + 0.5f); };
            rgb = (byte(c[0]) << 16) | (byte(c[1]) << 8) | byte(c[2]);
            alpha = static_cast<int>(byte(c[3]));
            st.styled = true;
            changed = true;
        };
        colour("fill", st.fill, st.fillAlpha);
        ImGui::SameLine();
        colour("border", st.border, st.borderAlpha);
        if (ImGui::SliderFloat("border width", &st.borderWidth, 0.f, 6.f, "%.1f")) st.styled = changed = true;
        if (ImGui::SliderFloat("padding", &st.padding, 0.f, 30.f, "%.0f")) st.styled = changed = true;
        if (ImGui::Button("default look")) {
            st.styled = false;
            changed = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Move it with the button; a fully transparent fill and border hide the box's background.");
        ImGui::PopID();
        if (changed) SaveLayout();
        return;
    }
}

void HudRenderer::SetPluginPanelOff(const std::string& id, bool off) {
    for (PluginPanel& p : pluginPanels_)
        if (p.id == id) p.off = off;
}

void HudRenderer::DrawPluginPanelSettings(const std::string& id) {
    for (PluginPanel& p : pluginPanels_) {
        if (p.id != id) continue;
        bool changed = false;
        bool shown = !St(p).hidden;
        changed |= ImGui::Checkbox("show in dock", &shown);
        St(p).hidden = !shown;
        changed |= ImGui::Checkbox("keep open (pinned)", &St(p).pinned);
        if (ImGui::Button("reset position")) {
            St(p).x = St(p).y = -1.f;
            changed = true;
        }
        ImGui::TextDisabled("Hover the dock tab to peek; Ctrl + click pins. Drag the title bar (Ctrl held) to move.");
        if (changed) SaveLayout();
        return;
    }
}

void HudRenderer::MergeLearnedCells() {
    const double now = ImGui::GetTime();
    if (learnedCellsPath_.empty() || now < learnedCellsCheckAt_) return;
    learnedCellsCheckAt_ = now + 2.0;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(learnedCellsPath_, ec);
    if (ec || stamp == learnedCellsTime_) return;
    // a file the reader is still writing fails to merge: the stamp is kept only on success, so it is read again
    if (sceneCells_.Merge(learnedCellsPath_)) learnedCellsTime_ = stamp;
}

void HudRenderer::Draw(const WorldSnapshot& snap, HudOptions& opt, double fps, const char* sourceName) {
    // "press a key..." ends when its page is gone from the screen, whatever took it away: the global hotkeys are off for as
    // long as it waits.
    if (!hotkeyPageDrawn_) captureHotkey_ = -1;
    hotkeyPageDrawn_ = false;
    MergeLearnedCells();
    ImGuiStyle& style = ImGui::GetStyle();
    style.FontScaleMain = layout_.uiScale;
    style.WindowPadding = layout_.compact ? ImVec2(4.f, 3.f) : ImVec2(8.f, 8.f);
    style.FramePadding = layout_.compact ? ImVec2(3.f, 1.f) : ImVec2(4.f, 3.f);
    style.ItemSpacing = layout_.compact ? ImVec2(4.f, 2.f) : ImVec2(8.f, 4.f);
    for (size_t i = 0; i < pluginPanels_.size() && i < static_cast<size_t>(kMaxPluginHotkeys); ++i)
        if (opt.pluginPanelToggleMask & (1u << i)) {
            St(pluginPanels_[i]).pinned = !St(pluginPanels_[i]).pinned;
            SaveLayout();
        }
    for (int i = 0; i < kPanels; ++i)
        if (opt.panelToggleMask & (1u << i)) {
            layout_.panelPinned[i] = !layout_.panelPinned[i];
            SaveLayout();
        }
    UpdateRuns(snap);
    UpdateDrops(snap);           // the log keeps recording while the panels are hidden
    // The game is minimised (its picture is 0 x 0 then) or squeezed to nothing: there is no room to draw in, and a panel
    // must not take the size it would be forced into for the one the user wants.
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    if (view.x < kSmallestPanel.x || view.y < kSmallestPanel.y) return;
    DrawRunTimer(snap);
    if (!opt.showPanels)
        for (ImVec2& s : panelSize_) s = ImVec2(0.f, 0.f);  // F9 off: nothing to hover
    if (!opt.showPanels)
        for (PluginPanel& p : pluginPanels_) p.size = ImVec2(0.f, 0.f);
    for (PluginPanel& p : pluginPanels_)
        if (St(p).hidden || p.off) p.size = ImVec2(0.f, 0.f);
    for (int i = 0; i < kPanels; ++i)
        if (layout_.panelHidden[i]) panelSize_[i] = ImVec2(0.f, 0.f);  // hidden in Settings
    if (opt.showPanels) {
        DrawDock(opt);  // first: its tabs set the hover state the panels read
        auto visible = [&](PanelId id) { return !layout_.panelHidden[static_cast<int>(id)]; };
        if (visible(PanelId::Info)) DrawInfo(snap, opt, fps, sourceName);
        if (visible(PanelId::Drops)) DrawDropsPanel(snap, opt);
        if (visible(PanelId::Items)) DrawSalvagePanel(snap, opt);
        if (visible(PanelId::Actors)) DrawActorPanel(snap, opt);
        for (PluginPanel& p : pluginPanels_)
            if (!St(p).hidden && !p.off) DrawPluginPanel(p, opt);
        DrawSettings(snap, opt);  // always reachable
        // The dock and every open panel take the mouse while the interact key is held and the cursor is over
        // them, so pinning, moving, resizing and closing need no mode and a stray click still reaches the game;
        // F8 is left for calibrating.
        opt.AddHot(dockPos_.x, dockPos_.y, dockPos_.x + dockSize_.x, dockPos_.y + dockSize_.y, true);
        for (int i = 0; i < kPanels; ++i)
            if (panelSize_[i].x > 0.f)
                opt.AddHot(panelPos_[i].x, panelPos_[i].y, panelPos_[i].x + panelSize_[i].x, panelPos_[i].y + panelSize_[i].y, true);
        for (const PluginPanel& p : pluginPanels_)
            if (p.size.x > 0.f) opt.AddHot(p.pos.x, p.pos.y, p.pos.x + p.size.x, p.pos.y + p.size.y, true);
    }
    // the inventory and the stash cover the corner the minimap lives in: the game hides its own minimap there, so
    // do not draw the icons over the panels (the big map is a different window and stays)
    if (opt.showMinimap && (snap.ui.bigMapOpen || !(snap.ui.inventoryOpen || snap.ui.stashOpen))) DrawMinimap(snap, opt);
    DrawPluginBoxes(opt);        // the plugins' on-screen boxes: independent of F9
    DrawGroundLabels(snap, opt); // independent of F9, like the game's own item labels
    DrawItemBadges(snap);        // independent of F9: only while the game shows inventory/stash
    DrawAutoSalvage(snap, opt);  // safe area + salvage preview while the inventory is open
    DrawCubePanel(snap, opt);    // the cube's upgrade button, only while the cube is open
    DrawItemSearch(snap, opt);   // stash search box + highlights
    DrawHoveredItem(snap, opt);  // independent of F9: it only appears while the game shows a tooltip
    DrawDiagnostics(snap, opt, fps);
    if (ImGui::GetTime() < flashUntil_) {  // drop alert: a fading border around the screen
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        const float k = static_cast<float>((flashUntil_ - ImGui::GetTime()) / 1.2);
        ImGui::GetForegroundDrawList()->AddRect(ImVec2(0, 0), ds, Rgba(flashRgb_, static_cast<int>(k * 220.f)), 0.f, 0, 14.0f);
    }
}

}  // namespace d3hud
