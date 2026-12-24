// Draws a WorldSnapshot as HUD elements with ImGui. Pure presentation: takes
// snapshots from any source, owns no state beyond options.
#pragma once

#include <deque>
#include <filesystem>
#include <map>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "CubeCraft.h"
#include "RiftTracker.h"
#include "Salvage.h"
#include "SceneCells.h"
#include "Settings.h"
#include "Snapshot.h"
#include "imgui.h"

namespace d3hud {

// Minimap placement, persisted in d3hud.ini. Position and radius are fractions
// of the window height (resolution independent), anchored to the top-right
// corner where D3 draws its own minimap; zoom is the world distance shown at
// the rim. Calibrate in F8 mode against icons on the game's minimap.
enum class MarkerShape : uint8_t { Dot = 0, Ring, Diamond, DiamondFilled };

// How one actor kind looks on the minimap / TAB map; all editable in Settings > Minimap.
struct KindStyle {
    bool show = true;
    uint32_t rgb = 0xFFFFFF;  // 0xRRGGBB
    float size = 2.2f;        // marker radius in px (before the global scale)
    MarkerShape shape = MarkerShape::Dot;
    float alpha = 1.0f;
    bool label = false;       // name next to the marker (shrines/pylons; "pylon?" for spawns)
    bool pulse = false;       // expanding ring (pylons)
    float maxDist = 0.0f;     // hide beyond this many world units from the player; 0 = no limit
};

// Labels over legendary/set items lying on the ground, and the colours of the drop log.
struct LabelStyle {
    bool enabled = true;
    int mode = 0;            // 0 legendary + set, 1 ancient/primal only, 2 sets only
    bool showBonus = true;   // bonus drops are always labelled (ignoring the mode)
    float scale = 1.0f;      // text size multiplier
    float bgAlpha = 0.69f;   // dark plate behind the text
    uint32_t colLegendary = 0xFF8C19, colSet = 0x50FF50, colPrimal = 0xFF4646, colBonus = 0x5AE6FF;  // 0xRRGGBB
    // like TurboHUD: ancient and primal labels get a filled plate (legendary colour / set colour, a border in the
    // primal colour); items of an Armory loadout get a red label whatever they are; a ring on the floor under drops
    bool fill = true;
    bool markArmory = true;
    uint32_t colArmory = 0xE02828;
    bool circles = true;
};

// "A"/"P" badges on item icons and the card shown for hovered items.
struct ItemStyle {
    bool badges = true;
    float badgeScale = 1.0f;
    int badgeCorner = 0;        // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    bool badgeAugment = true;   // prefix the Caldesann's augment rank ("125A")
    bool markArmory = true;     // a small shield on items that are in one of the Armory loadouts
    int armoryCorner = 2;       // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    bool gemRank = true;        // the rank of the legendary gem socketed into an item
    int gemCorner = 3;          // bottom right: the top corners hold the A/P badge and the augment rank
    uint32_t colGem = 0xF0F040;
    bool cacheTag = true;       // "A3: T10" on Horadric Caches (bottom right)
    uint32_t colArmory = 0x40C8FF;  // 0xRRGGBB
    uint32_t colAncient = 0xFFAF32, colPrimal = 0xFF4646;  // 0xRRGGBB
    int hoverMode = 0;          // card for: 0 unidentified items only, 1 every item, 2 off
    float hoverAlpha = 0.88f;
    bool search = true;          // search box over the stash; matches get highlighted
    uint32_t searchRgb = 0xFFE633;
    bool markIndexed = true;    // red fill on the stash tabs/pages the search has NOT seen yet
    float searchDim = 0.6f;     // darkening of items that do not match
};

// The drop log (Drops panel) and what happens when something good drops.
struct DropStyle {
    bool alertPrimal = true;    // beep + flash on a primal drop
    bool alertAncient = false;  // ... on an ancient drop
    bool sound = true;
    bool flash = true;
    int maxEntries = 500;       // oldest entries are dropped past this; 0 = keep all
    bool showRunTimer = false;  // "Run 04:12" at the top centre of the screen
    bool showRift = true;       // "Rift 47%  ETA 1:40" while a rift progress bar is open
    int minRunSeconds = 30;     // shorter ones are not listed as runs
    bool runsElsewhere = false; // list the stays outside of rifts (a bounty zone, the town) as well
};

struct MinimapLayout {
    MinimapLayout();
    DropStyle drops;
    LabelStyle labels;
    ItemStyle items;
    bool onGameMap = true;       // dots only, over the game's minimap (else own disc, bottom-right)
    bool autoMinimap = true;     // follow the game's own minimap control (placement below = fallback)
    float rightOffset = 0.168f;  // centre distance from the right edge / window height (16:9 measured)
    float topOffset = 0.192f;    // centre distance from the top edge / window height
    float radius = 0.125f;       // / window height
    float worldRadius = 156.0f;  // world units from centre to rim of the manual placement below
    // Zoom while the game's own minimap circle is followed (autoMinimap): world units from its centre to
    // its rim. Separate from worldRadius because the two circles differ in size: a zoom calibrated against
    // one is wrong for the other. 150 = measured against the game's minimap (radius 0.125 of the screen height).
    float autoWorldRadius = 150.0f;
    bool beyondRim = true;       // also draw actors outside the circle (faded)
    // marker look
    static constexpr int kKindCount = static_cast<int>(ActorKind::GroundEffect) + 1;
    KindStyle kinds[kKindCount];
    float markerScale = 1.0f;
    bool outline = true;         // dark outline behind dots
    bool bigMapMarkers = true;   // markers on the TAB map too
    bool showScenes = true;      // map prediction (walkable cells)
    float sceneAlpha = 1.0f;
    bool sceneLabels = true;     // "Entrance" / "Exit" on the prediction
    bool distanceLabels = true;  // "Conduit Pylon  34m" on pylon/shrine names
    bool pylonArrow = true;      // rim arrow + distance to the nearest unused pylon when it is off the map
    bool eliteRing = true;       // ring around the nearest rare/champion
    int trashLimit = 0;          // max trash/minion dots drawn (thinned evenly); 0 = all
    uint32_t playerRgb = 0xFFFFFF;  // own-minimap player arrow
    float playerSize = 7.0f;
    void ResetMarkers();
    // auto salvage (stored in the same ini)
    SafeArea safeArea;
    SalvageRules salvageRules;
    CubeRules cubeRules;  // Kanai's Cube automation (same ini)

    // panel placement (same ini): collapsed tabs dock bottom-right; hover
    // expands, a click pins, dragging moves (fractions of window size).
    static constexpr int kPanelCount = 5;  // Info, Drops, Items, Actors, Settings
    bool panelPinned[kPanelCount] = {};
    bool panelHidden[kPanelCount] = {false, false, false, true, false};  // Actors = debug
    float panelX[kPanelCount] = {-1.f, -1.f, -1.f, -1.f, -1.f};  // < 0 = docked
    float panelY[kPanelCount] = {-1.f, -1.f, -1.f, -1.f, -1.f};
    float panelW[kPanelCount] = {};  // size of resizable panels (fraction of window); 0 = default
    float panelH[kPanelCount] = {};
    float uiScale = 1.0f;            // global text/widget scale (Settings > General)
    int dockCorner = 0;              // 0 bottom-right, 1 bottom-left, 2 top-right, 3 top-left
    float dockAlpha = 0.55f;         // dock background (a bit stronger while interactive)
    bool dockAutoHide = false;       // dock shows only near the cursor or while a panel is open
    float panelAlpha = 0.94f;        // panel background opacity
    bool compact = false;            // tighter padding and spacing
    int interactKey = 1;             // held to click panels and the dock: 0 Alt, 1 Ctrl, 2 Shift, 3 none (hover is enough); not Alt: the game shows item labels on it
    bool readerAutostart = false;    // start D3Hud.Reader together with the overlay (live mode)
    int readerHz = 60;               // reader publish rate, applied when the reader starts
    bool diagFps = false;            // fps / counts line at the bottom-left
    bool diagReader = false;         // reader state, last log line and errors at the bottom-left
    bool salvageConfirm = true;      // the anvil button needs a second click before a run starts
    bool salvagePreview = true;      // red marks on items a run would destroy
    bool safeOnlyAtAnvil = true;     // safe area + its editor are shown only at the salvage tab and Kanai's Cube
    uint32_t salvagePreviewRgb = 0xFF3232;

    // global hotkeys (virtual-key codes, 0 = unbound); ids 1.. in main.cpp
    enum HotkeyAction { kHkClickThrough, kHkPanels, kHkQuit, kHkPanelFirst /* + PanelId */ };
    static constexpr int kHotkeyCount = kHkPanelFirst + kPanelCount;
    uint8_t hotkeys[kHotkeyCount] = {0x77, 0x78, 0x23, 0, 0, 0, 0, 0};  // F8 F9 END

    // Binds every persisted field to its ini key (see HudRenderer.cpp); Load and Save are built on it.
    void Describe(SettingsTable& table);
    // Plugin dock panels: their placement lives in the same ini (pluginpanel.<id>.*). Plugins register
    // after the file was read, so HudRenderer::AddPluginPanel loads just that panel's keys.
    struct PluginPanelState {
        bool pinned = false, hidden = false;
        float x = -1.f, y = -1.f, w = 0.f, h = 0.f;  // x < 0 = docked
        uint8_t hotkey = 0;  // virtual-key code that opens / closes (pins) the panel, 0 = none
    };
    std::map<std::string, PluginPanelState> pluginPanels;
    void DescribePluginPanel(SettingsTable& table, const std::string& id);
    // Movable boxes of plugins (d3hud.box): the top left corner as a fraction of the screen, < 0 = never moved.
    struct PluginBoxState {
        float x = -1.f, y = -1.f;
        bool styled = false;  // false: the look the plugin suggested (or the host's)
        uint32_t fill = 0x000000, border = 0x7A8696;  // 0xRRGGBB, with the opacities below (0..255)
        int fillAlpha = 130, borderAlpha = 160;
        float borderWidth = 1.f, padding = 6.f;
    };
    std::map<std::string, PluginBoxState> pluginBoxes;
    void DescribePluginBox(SettingsTable& table, const std::string& id);
    [[nodiscard]] bool Load(const std::filesystem::path& path);
    [[nodiscard]] bool Save(const std::filesystem::path& path) const;
};

// Panels of the HUD: collapsed tabs docked at the bottom-right. Hovering a tab
// (or an open panel) expands it - view-only, since the overlay is
// click-through except over panels and the dock, where a click on the tab pins
// the panel open; dragging a panel moves it and the position persists.
enum class PanelId { Info = 0, Drops, Items, Actors, Settings };

// The background reader process as the Info panel shows it; the panel's
// buttons set the *Clicked flags, the owner acts on them.
struct ReaderStatus {
    bool running = false;
    bool connected = false;  // live ring open
    unsigned long pid = 0;
    const char* line = "";   // last line of reader.log
    const char* error = "";  // last start failure
    bool startClicked = false, stopClicked = false;
};

// Auto-salvage as the panel shows it; the panel sets the *Clicked flags, the
// owner (SalvageRunner) acts on them.
struct SalvageStatus {
    bool running = false;
    const char* status = "";
    bool startClicked = false, stopClicked = false;
};

// Kanai's Cube automation as the cube panel shows it; the panel sets the *Clicked flags, the owner (CubeRunner) acts.
struct CubeStatus {
    bool running = false;
    const char* status = "";
    bool startClicked = false, stopClicked = false;
    const std::unordered_set<uint64_t>* rejected = nullptr;  // items the game gave back: not counted, never tried again
};

struct HudOptions {
    bool showMinimap = true;
    bool showPanels = true;
    bool inputInteractive = false;    // F8 state: true = overlay captures mouse
    unsigned pluginPanelToggleMask = 0;  // bit i: the hotkey of plugin panel i fired this frame
    unsigned panelToggleMask = 0;     // bit i: the hotkey of panel i fired this frame (Draw consumes it)
    int mapOrientation = 0;           // see OrientForMap (live: 2, confirmed in-game)
    float cursorX = -1.f, cursorY = -1.f;  // mouse in overlay client px (Win32: works click-through)
    bool haveLabelCenter = false;  // live: player position extrapolated to "now" for world labels
    Vec2 labelCenter;
    ReaderStatus* reader = nullptr;  // live mode: reader start/stop in the Info panel
    SalvageStatus* salvage = nullptr;  // live mode: auto salvage panel
    CubeStatus* cube = nullptr;        // live mode: Kanai's Cube panel
    // Out (filled by Draw): overlay client-px rects where the owner makes the overlay
    // interactive while the cursor is inside, so they are clickable without F8: the
    // anvil's salvage button, the safe-area toolbar (and grid while editing), the search box.
    // needsKey: only live while the interact key is held (panels, dock), so a stray click still reaches the game.
    struct HotRect { float x0, y0, x1, y1; bool needsKey; };
    static constexpr int kMaxHot = 32;
    HotRect hot[kMaxHot] = {};
    int hotCount = 0;
    void AddHot(float x0, float y0, float x1, float y1, bool needsKey = false) {
        if (hotCount < kMaxHot) hot[hotCount++] = {x0, y0, x1, y1, needsKey};
    }
    bool mouseLive = false;  // the overlay receives mouse input right now (F8, or over a hot rect)
};

// One page of the Settings window. The built-in pages are registered like any other, so
// plugins can add theirs later: the host owns the window, the list and the persistence.
struct SettingsPage {
    std::string id;     // stable key, e.g. "minimap" or "<plugin>.options"
    std::string title;  // shown in the list and as the page heading
    std::string group;  // list section heading; pages of one group sit together
    int order = 0;      // sort key within the list (stable)
    std::function<void()> draw;
};

class HudRenderer {
public:
    HudRenderer();
    void AddSettingsPage(SettingsPage page);
    // A dock panel owned by a plugin: a tab in the dock, hover peek, pin, drag and a remembered position,
    // exactly like the built-in panels. `id` is unique ("<plugin>.<panel>"); `defaultSize` > 0 = resizable.
    void AddPluginPanel(std::string id, std::string title, std::function<void()> draw, ImVec2 defaultSize);
    // "show in dock / keep open / reset position" for one plugin panel (the plugin's Settings page).
    void DrawPluginPanelSettings(const std::string& id);
    // A plugin switched off (Settings > Plugins) takes its dock tabs away; the panel's own "show in dock" is untouched.
    void SetPluginPanelOff(const std::string& id, bool off);
    // A movable box of a plugin: `draw(origin, &size)` is called once per drawn frame with the box's top left corner in
    // pixels and says how much room it used; `defaultPos` = where the corner is until the user moves it, as a fraction of
    // the screen. While boxes are being moved (SetEditBoxes) each one gets a frame and a title and can be dragged.
    using BoxDraw = std::function<void(ImVec2 origin, ImVec2* size)>;
    struct BoxLook {  // what the plugin suggests; unset = the host's standard look
        bool hasFill = false, hasBorder = false;
        uint32_t fillArgb = 0, borderArgb = 0;  // 0xAARRGGBB
        float padding = 0.f;                     // <= 0: standard
    };
    void AddPluginBox(std::string id, std::string title, BoxDraw draw, ImVec2 defaultPos, BoxLook look = {});
    // "move it" and the colour pickers of one box (the plugin's Settings page)
    void DrawPluginBoxSettings(const std::string& id);
    void SetPluginBoxOff(const std::string& id, bool off);  // its plugin is switched off
    [[nodiscard]] size_t PluginBoxCount() const { return pluginBoxes_.size(); }
    void SetEditBoxes(bool on) { editBoxes_ = on; }
    [[nodiscard]] bool EditingBoxes() const { return editBoxes_; }
    // Shows the Settings window pinned open on the page with this id (nothing is saved); false if unknown.
    bool OpenSettingsPage(const std::string& id);
    void Draw(const WorldSnapshot& snap, HudOptions& opt, double fps, const char* sourceName);
    // Loads the layout from `path` (defaults if missing); the calibration panel saves there.
    void SetLayoutPath(const std::filesystem::path& path);
    // Scene shapes for the map prediction (scene_cells.bin); false if missing.
    bool LoadSceneCells(const std::filesystem::path& path) { return sceneCells_.Load(path); }
    // The shapes the reader learned from the game itself (scenes of a newer game version than scene_cells.bin); merged
    // now and again whenever the file changes.
    void SetLearnedCellsPath(const std::filesystem::path& path) { learnedCellsPath_ = path; }
    // Hotkey bindings for main.cpp: re-register when TakeHotkeysDirty(); while a key is being
    // captured in Settings the owner must ignore hotkey presses.
    const uint8_t* hotkeys() const { return layout_.hotkeys; }
    // Virtual key that must be held for the mouse to reach panels and the dock; 0 = no key needed.
    int InteractVk() const {
        constexpr int vks[] = {0x12 /* VK_MENU */, 0x11 /* VK_CONTROL */, 0x10 /* VK_SHIFT */, 0};
        return vks[std::clamp(layout_.interactKey, 0, 3)];
    }
    // The hotkeys of the plugins' dock panels (every plugin panel gets one to bind in Settings > Hotkeys), in registration order.
    static constexpr int kMaxPluginHotkeys = 32;
    std::vector<uint8_t> PluginPanelHotkeys() const {
        std::vector<uint8_t> v;
        for (const PluginPanel& p : pluginPanels_)
            if (v.size() < kMaxPluginHotkeys) v.push_back(PluginHotkeyOf(p));
        return v;
    }
    bool TakeHotkeysDirty() { const bool d = hotkeysDirty_; hotkeysDirty_ = false; return d; }
    bool capturingHotkey() const { return captureHotkey_ >= 0; }
    bool readerAutostart() const { return layout_.readerAutostart; }
    int readerHz() const { return layout_.readerHz; }
    const SafeArea& safeArea() const { return layout_.safeArea; }
    const SalvageRules& salvageRules() const { return layout_.salvageRules; }
    const CubeRules& cubeRules() const { return layout_.cubeRules; }

private:
    friend struct HudTest;  // src/tests/test_overlay.cpp

    // The state of one panel, wherever it lives: built-in panels keep it in layout_ and the arrays
    // below, plugin panels in layout_.pluginPanels and their PluginPanel.
    struct PanelView {
        bool* pinned;
        float *x, *y, *w, *h;  // saved position / size (fractions of the window); x < 0 = docked
        ImVec2 *pos, *size;    // last frame's window rect (size.x == 0: collapsed, no hover area)
        float* hoverUntil;     // linger after the cursor leaves
        bool *resizable, *moved;
        bool peekable;         // opens on hover (Settings only opens when pinned)
    };
    struct PluginPanel {
        std::string id, title, label;  // label = title##id, the ImGui window name
        std::function<void()> draw;
        ImVec2 defaultSize;
        ImVec2 pos, size;
        float hoverUntil = 0.f;
        bool resizable = false, moved = false;
        bool off = false;  // its plugin is switched off
    };
    PanelView ViewOf(PanelId id);
    PanelView ViewOf(PluginPanel& p);
    // Looked up by id each time: "reset everything" replaces layout_, which would leave a stored pointer dangling.
    MinimapLayout::PluginPanelState& St(const PluginPanel& p) { return layout_.pluginPanels[p.id]; }
    uint8_t PluginHotkeyOf(const PluginPanel& p) const {
        const auto it = layout_.pluginPanels.find(p.id);
        return it == layout_.pluginPanels.end() ? uint8_t{0} : it->second.hotkey;
    }
    // Panel framework: returns true when the panel should draw its body.
    // `defaultSize` > 0 makes the panel user-resizable (size remembered).
    bool PanelOpenView(const PanelView& v, const HudOptions& opt, const char* title, ImVec2 defaultSize);
    void PanelEndView(const PanelView& v, bool wasOpen);
    // An open panel for the length of a scope: PanelEndView runs on every way out (early returns included).
    //   PanelScope panel(*this, PanelId::Items, opt, "Items");
    //   if (!panel) return;   // collapsed: nothing to draw
    class PanelScope {
    public:
        PanelScope(HudRenderer& r, PanelId id, const HudOptions& opt, const char* title,
                   ImVec2 defaultSize = ImVec2(0.f, 0.f))
            : r_(r), view_(r.ViewOf(id)), open_(r.PanelOpenView(view_, opt, title, defaultSize)) {}
        PanelScope(HudRenderer& r, PluginPanel& p, const HudOptions& opt)
            : r_(r), view_(r.ViewOf(p)), open_(r.PanelOpenView(view_, opt, p.label.c_str(), p.defaultSize)) {}
        ~PanelScope() { r_.PanelEndView(view_, open_); }
        PanelScope(const PanelScope&) = delete;
        PanelScope& operator=(const PanelScope&) = delete;
        explicit operator bool() const { return open_; }

    private:
        HudRenderer& r_;
        PanelView view_;
        bool open_;
    };
    std::deque<PluginPanel> pluginPanels_;
    struct PluginBox {
        std::string id, title;
        BoxDraw draw;
        ImVec2 defaultPos;
        BoxLook look;
        ImVec2 size;  // what it took last frame, padding included
        bool off = false;
    };
    std::deque<PluginBox> pluginBoxes_;
    bool editBoxes_ = false;
    void DrawPluginBoxes(HudOptions& opt);
    void DrawPluginPanel(PluginPanel& p, const HudOptions& opt);
    void DrawDock(const HudOptions& opt);
    void DrawSettings(const WorldSnapshot& snap, const HudOptions& opt);
    void RegisterBuiltinSettingsPages();
    void DrawGeneralSettings();
    void DrawPanelSettings(int panel);  // the shared "show in dock / pinned / reset position" part
    void SaveLayout();  // layout_.Save + status line
    void DrawMinimapSettings();
    bool minimapFound_ = false;  // last frame: the game's minimap control was used for placement
    void DrawHotkeySettings();
    void DrawLabelSettings();
    void DrawProfileSettings();
    void DrawItemSettings();
    void DrawItemSearch(const WorldSnapshot& snap, HudOptions& opt);
    // The reader only reports the stash tab that is open, so the overlay remembers what it saw
    // in each tab (global index page * 5 + tab) while the user browses; session only.
    void UpdateStashCache(const WorldSnapshot& snap);
    std::vector<ItemSnapshot> stashCache_[64];
    bool stashSeen_[64] = {};
    int pageTabCount_[4] = {};  // tabs a page has, learned while the page is shown (0 = unknown)
    int lastStashTab_ = -1;
    double stashTabSince_ = 0.0;
    char searchQuery_[64] = {};
    bool stashWasOpen_ = false;  // to clear the search when the stash closes
    void DrawDropSettings();
    // Runs: one per rift or stay in another place, with their own drop counts.
    struct RunEntry {
        char start[9] = {};  // local wall-clock HH:MM:SS
        double seconds = 0.0;
        int rift = 0;        // RiftTracker's number; 0 = no rift
        bool greater = false;
        uint32_t place = 0;  // outside of rifts: WorldSnapshot::worldSnoId
        int drops = 0, ancient = 0, primal = 0;
    };
    void UpdateRuns(const WorldSnapshot& snap);
    void ResetSession();
    void DrawRunTimer(const WorldSnapshot& snap);
    RiftTracker rift_;
    std::vector<RunEntry> runs_;  // finished runs, oldest first
    RunEntry run_;                // the current one
    bool haveRun_ = false;
    double runStartT_ = 0.0, sessionStartT_ = -1.0;
    int sessDrops_ = 0, sessAncient_ = 0, sessPrimal_ = 0, sessBonus_ = 0;  // legendary/set, ancient, primal, bonus
    void DrawReaderSettings();
    void DrawDiagnostics(const WorldSnapshot& snap, const HudOptions& opt, double fps);
    double resetArmedUntil_ = 0.0;  // first click of "reset everything"
    bool ExportDropsCsv(const std::filesystem::path& path) const;
    double healthBadSince_ = 0.0;  // when the reader first reported a source it cannot read (0 = all well)
    double flashUntil_ = 0.0;   // drop alert: screen-border flash
    uint32_t flashRgb_ = 0;
    std::vector<std::string> profiles_;  // names of d3hud.<name>.ini next to d3hud.ini
    bool profilesDirty_ = true;
    char profileName_[32] = {};
    bool hotkeysDirty_ = true;
    double salvageArmedUntil_ = 0.0;  // first click of a confirmed salvage start
    double cubeArmedUntil_ = 0.0;     // first click of a confirmed cube start
    bool captureReady_ = false;  // no key held since the capture began
    bool hotkeyPageDrawn_ = false;  // in the last frame
    int captureHotkey_ = -1;  // hotkey action waiting for a key press, or -1
    void DrawSalvageSettings();
    static constexpr int kPanels = MinimapLayout::kPanelCount;
    ImVec2 panelPos_[kPanels] = {};   // last frame's window rect (min)
    ImVec2 panelSize_[kPanels] = {};
    float panelHoverUntil_[kPanels] = {};  // linger after the cursor leaves
    bool panelResizable_[kPanels] = {};
    bool panelMoved_[kPanels] = {};        // title-bar drag in progress; saved on release
    int settingsTab_ = 0;  // index into settingsPages_
    std::vector<SettingsPage> settingsPages_;
    float activeWorldRadius_ = 156.0f;  // the zoom the minimap used last frame
    ImVec2 dockPos_ = {}, dockSize_ = {};  // last frame's dock rect (auto-hide keeps testing it)

    void DrawMinimap(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawBigMap(const WorldSnapshot& snap, const HudOptions& opt);
    // Map prediction: the current world's walkable scene cells, mapped by `toPx`
    // (world -> pixels); cells whose centre fails `keep` are skipped.
    template <typename ToPx, typename Keep>
    void DrawScenes(const WorldSnapshot& snap, ImDrawList* dl, ToPx toPx, Keep keep);
    SceneCells sceneCells_;
    std::filesystem::path learnedCellsPath_;
    std::filesystem::file_time_type learnedCellsTime_{};
    double learnedCellsCheckAt_ = 0.0;
    void MergeLearnedCells();
    void DrawActorPanel(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawSalvagePanel(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawHoveredItem(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawItemBadges(const WorldSnapshot& snap);
    void UpdateDrops(const WorldSnapshot& snap);
    void DrawGroundLabels(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawDropsPanel(const WorldSnapshot& snap, const HudOptions& opt);
    void DrawAutoSalvage(const WorldSnapshot& snap, HudOptions& opt);
    void DrawCubePanel(const WorldSnapshot& snap, HudOptions& opt);
    void DrawCubeSettings();
    bool editSafeArea_ = false;

    // Session log of legendary/set items seen on the ground (newest last).
    struct DropEntry {
        ItemSnapshot item;
        char time[9] = {};  // local wall-clock HH:MM:SS when first seen
    };
    std::vector<DropEntry> drops_;
    std::unordered_map<uint64_t, uint32_t> dropsSeen_;  // item (acd) id -> its SNO, of every drop counted this session
    void DrawInfo(const WorldSnapshot& snap, const HudOptions& opt, double fps, const char* sourceName);
    int selectedRow_ = -1;
    ImGuiTextFilter filter_;
    MinimapLayout layout_;
    std::filesystem::path layoutPath_;
    const char* layoutStatus_ = "";
};

}  // namespace d3hud
