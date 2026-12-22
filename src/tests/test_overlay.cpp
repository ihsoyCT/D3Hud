// Tests of the overlay's code, run via CTest: the two mouse runners against a fake game, and the HUD drawn by a Dear ImGui
// without a window or a graphics device. Nothing in this program can reach the real mouse, keyboard or game.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "Check.h"
#include "CubeCraft.h"
#include "CubeRunner.h"
#include "GameInput.h"
#include "HudRenderer.h"
#include "PluginHost.h"
#include "Salvage.h"
#include "SalvageRunner.h"
#include "Snapshot.h"
#include "imgui.h"
#include "imgui_internal.h"  // ActivateItemByID

using namespace d3hud;

// ---- the runners against a fake game ------------------------------------------------------------------

namespace {

constexpr float kViewW = 1920.f, kViewH = 1080.f;
// where the game's controls are (its own UI units, like in UiLayout)
constexpr UiRect kGrid{1000.f, 600.f, 1500.f, 900.f};
constexpr UiRect kAnvil{300.f, 300.f, 360.f, 360.f}, kAllBlue{400.f, 300.f, 440.f, 340.f}, kAllYellow{460.f, 300.f, 500.f, 340.f};
constexpr UiRect kPromptOk{700.f, 500.f, 800.f, 540.f};
constexpr UiRect kFill{200.f, 700.f, 260.f, 740.f}, kTransmute{300.f, 700.f, 380.f, 740.f};
constexpr UiRect kPagePrev{420.f, 700.f, 450.f, 730.f}, kPageNext{460.f, 700.f, 490.f, 730.f};
constexpr uint32_t kUpgradePage = 3;

// A game made of rectangles: it holds the items, answers clicks the way the real one does and fills a snapshot like the
// reader. Its clock moves only when a test says so.
class FakeGame final : public GameInput {
public:
    struct Item {
        uint64_t id = 0;
        ItemRarity rarity = ItemRarity::Rare;
        int x = 0, y = 0;
        bool refused = false;  // the cube gives it back
    };

    // --- what Windows answers ---
    uint64_t now = 1'000'000;
    DesktopPoint origin;  // the top left corner of the game's picture on the desktop
    DesktopPoint cursor{500, 500};
    bool exists = true, focused = true, esc = false;
    int clicks = 0;

    [[nodiscard]] uint64_t NowMs() const override { return now; }
    [[nodiscard]] bool GameExists() const override { return exists; }
    [[nodiscard]] bool GameHasFocus() const override { return focused; }
    void FocusGame() override { focused = true; }
    [[nodiscard]] bool EscPressed() const override { return esc; }
    [[nodiscard]] bool Cursor(DesktopPoint* out) const override {
        *out = cursor;
        return true;
    }
    void MoveCursor(DesktopPoint p) override { cursor = p; }
    void ViewSize(float* w, float* h) const override {
        *w = kViewW;
        *h = kViewH;
    }
    [[nodiscard]] DesktopPoint ToDesktop(float x, float y) const override {
        return {origin.x + static_cast<long>(x), origin.y + static_cast<long>(y)};
    }
    void Click(bool right) override {
        ++clicks;
        const float x = static_cast<float>(cursor.x - origin.x), y = static_cast<float>(cursor.y - origin.y);
        if (salvageOpen) ClickAtSmith(x, y, right);
        if (cubeOpen) ClickAtCube(x, y, right);
    }

    // --- the game ---
    bool salvageOpen = false, cubeOpen = false;
    bool cursorLost = false;  // the anvil's salvage cursor does not work: clicked items stay
    std::vector<Item> items;
    int upgraded = 0;
    std::unique_ptr<WorldSnapshot> snap = std::make_unique<WorldSnapshot>();

    void Fill(int count, ItemRarity rarity) {
        items.clear();
        for (int i = 0; i < count; ++i) items.push_back({static_cast<uint64_t>(i + 1), rarity, i / kBackpackRows, i % kBackpackRows});
    }
    // One frame later, with a new snapshot.
    void Frame() {
        now += 16;
        UiLayout& u = snap->ui;
        u.salvageOpen = salvageOpen;
        u.cubeOpen = u.cubeRecipesOpen = cubeOpen;
        u.inventoryOpen = salvageOpen || cubeOpen;
        u.backpack = kGrid;
        u.salvageButton = kAnvil;
        u.salvageMagicButton = kAllBlue;
        u.salvageRareButton = kAllYellow;
        u.confirmOpen = prompt_ != 0;
        u.confirmOk = kPromptOk;
        u.cubeFillButton = kFill;
        u.cubeTransmuteButton = kTransmute;
        u.cubePageNext = kPageNext;
        u.cubePagePrev = kPagePrev;
        u.cubePageSig[0] = page_;
        u.cubePageSig[1] = 77;
        snap->wallet.valid = 1;
        for (uint32_t& m : snap->wallet.materials) m = 100000;
        if (now - inventoryAt_ < 200) return;  // the reader's rate at the anvil and the cube
        inventoryAt_ = now;
        snap->itemCount = 0;
        for (const Item& g : items) {
            ItemSnapshot& it = snap->items[snap->itemCount++];
            it = ItemSnapshot{};
            it.id = g.id;
            it.location = kItemLocationBackpack;
            it.gridX = static_cast<uint8_t>(g.x);
            it.gridY = static_cast<uint8_t>(g.y);
            it.height = 1;
            it.rarity = g.rarity;
            it.identified = 1;
            strcpy_s(it.typeName, "Ring");
            strcpy_s(it.name, "Some Ring");
        }
    }

private:
    static bool Hit(const UiRect& ui, float x, float y) {
        const UiRect r = UiToScreen(ui, kViewW, kViewH);
        return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1;
    }
    std::vector<Item>::iterator ItemAt(float x, float y) {
        return std::find_if(items.begin(), items.end(), [&](const Item& g) {
            UiRect r;
            return ItemScreenRect(snap->ui, kItemLocationBackpack, static_cast<uint8_t>(g.x), static_cast<uint8_t>(g.y), 1, &r) && Hit(r, x, y);
        });
    }
    void ClickAtSmith(float x, float y, bool right) {
        if (right) return;
        if (prompt_ != 0) {  // everything else waits for the answer
            if (!Hit(kPromptOk, x, y)) return;
            std::erase_if(items, [this](const Item& g) { return g.id == prompt_; });
            prompt_ = 0;
        } else if (Hit(kAnvil, x, y)) {
            armed_ = !cursorLost;
        } else if (Hit(kAllBlue, x, y) || Hit(kAllYellow, x, y)) {
            const ItemRarity all = Hit(kAllBlue, x, y) ? ItemRarity::Magic : ItemRarity::Rare;
            std::erase_if(items, [all](const Item& g) { return g.rarity == all; });
        } else if (const auto it = ItemAt(x, y); it != items.end() && armed_) {
            if (it->rarity == ItemRarity::Legendary) prompt_ = it->id;
            else items.erase(it);
        }
    }
    void ClickAtCube(float x, float y, bool right) {
        if (right) {
            if (const auto it = ItemAt(x, y); it != items.end() && !inCube_) {
                cubed_ = *it;
                inCube_ = true;
                items.erase(it);
            }
            return;
        }
        if (Hit(kFill, x, y)) filled_ = inCube_;
        if (Hit(kTransmute, x, y) && inCube_ && filled_ && page_ == kUpgradePage) {
            if (!cubed_.refused) {
                ++upgraded;
                cubed_ = {1000 + static_cast<uint64_t>(upgraded), ItemRarity::Legendary, cubed_.x, cubed_.y};
            }
            filled_ = false;
        }
        const bool next = Hit(kPageNext, x, y), prev = Hit(kPagePrev, x, y);
        if (!next && !prev) return;
        page_ += next ? 1 : -1;
        if (inCube_) items.push_back(cubed_);  // turning the page puts what is in the cube back into the backpack
        inCube_ = false;
    }

    uint64_t inventoryAt_ = 0;
    bool armed_ = false;
    uint64_t prompt_ = 0;  // the legendary the game asks about
    uint32_t page_ = kUpgradePage;
    Item cubed_;
    bool inCube_ = false, filled_ = false;
};

// Runs a runner to its end (at most `seconds` of the fake clock); `meanwhile(ms since the start)` is what the user does.
using Meanwhile = std::function<void(uint64_t)>;

std::string Salvage(FakeGame& game, const SalvageRules& rules, const Meanwhile& meanwhile = nullptr, int seconds = 120) {
    game.salvageOpen = true;
    game.Frame();
    SalvageRunner runner(game);
    runner.Start();
    const uint64_t start = game.now;
    while (runner.Active() && game.now - start < static_cast<uint64_t>(seconds) * 1000) {
        if (meanwhile) meanwhile(game.now - start);
        game.Frame();
        runner.Tick(*game.snap, SafeArea{}, rules);
    }
    return runner.Active() ? "still running" : runner.status();
}

std::string Upgrade(FakeGame& game, const CubeRules& rules, const Meanwhile& meanwhile = nullptr, int seconds = 120,
                    const SafeArea& safe = {}) {
    game.cubeOpen = true;
    game.Frame();
    CubeRunner runner(game);
    runner.Start();
    const uint64_t start = game.now;
    while (runner.Active() && game.now - start < static_cast<uint64_t>(seconds) * 1000) {
        if (meanwhile) meanwhile(game.now - start);
        game.Frame();
        runner.Tick(*game.snap, {rules, safe, SalvageRules{}});
    }
    return runner.Active() ? "still running" : runner.status();
}

CubeRules TaughtCube() {
    CubeRules rules;
    rules.upgradeSig[0] = kUpgradePage;
    rules.upgradeSig[1] = 77;
    return rules;
}

SalvageRules OneByOne() {
    SalvageRules rules;
    rules.useGameSalvageAll = false;
    return rules;
}

}  // namespace

static void TestRunnersWork() {
    {
        FakeGame game;
        game.Fill(40, ItemRarity::Rare);
        CHECK(Salvage(game, OneByOne()) == "done: 40 item(s) salvaged");
        CHECK(game.items.empty() && game.clicks == 41);  // the anvil and one click per item
    }
    {
        FakeGame game;
        game.Fill(6, ItemRarity::Legendary);  // each one asks first
        CHECK(Salvage(game, OneByOne()) == "done: 6 item(s) salvaged" && game.items.empty());
    }
    {
        FakeGame game;
        game.Fill(40, ItemRarity::Rare);
        CHECK(Salvage(game, SalvageRules{}) == "done: 40 item(s) salvaged");
        CHECK(game.items.empty() && game.clicks == 1);  // the game's own "salvage all yellow"
    }
    {
        FakeGame game;
        game.Fill(10, ItemRarity::Rare);
        game.items[2].refused = game.items[5].refused = true;
        CHECK(Upgrade(game, TaughtCube()) == "done: 8 rare(s) upgraded");
        CHECK(game.upgraded == 8 && game.items.size() == 10);  // the two refused ones are tried once and left alone
    }
    {
        FakeGame game;
        game.Fill(10, ItemRarity::Rare);  // two columns: 6 items and 4
        SafeArea safe;
        for (int y = 0; y < kBackpackRows; ++y) safe.Toggle(0, y);
        CHECK(Upgrade(game, TaughtCube(), nullptr, 120, safe) == "done: 4 rare(s) upgraded");
        CHECK(std::ranges::count_if(game.items, [](const FakeGame::Item& i) { return i.x == 0 && i.rarity == ItemRarity::Rare; }) == 6);
    }
    {
        FakeGame game;
        game.exists = false;
        CHECK(Salvage(game, OneByOne()).starts_with("needs the game window") && game.clicks == 0);
        CHECK(Upgrade(game, TaughtCube()).starts_with("needs the game window") && game.clicks == 0);
    }
}

// The user takes the mouse: the run stops, wherever on the desktop the game is. On a monitor left of or above the main
// one the coordinates are negative, which the runners once took for "the mouse was not placed yet".
static void TestRunnersYieldTheMouse() {
    for (const DesktopPoint origin : {DesktopPoint{0, 0}, DesktopPoint{1920, 0}, DesktopPoint{-1920, 0}, DesktopPoint{0, -1080}, DesktopPoint{-2560, -300}}) {
        for (const bool cube : {false, true}) {
            FakeGame game;
            game.origin = origin;
            game.cursor = {origin.x + 500, origin.y + 500};
            game.Fill(40, ItemRarity::Rare);
            size_t leftWhenMoved = 0;
            int clicksWhenMoved = 0;
            const Meanwhile pull = [&](uint64_t ms) {
                if (ms < 1000) return;
                if (leftWhenMoved == 0) {
                    leftWhenMoved = game.items.size();
                    clicksWhenMoved = game.clicks;
                }
                game.cursor = {origin.x + 40, origin.y + 40};  // and keeps pulling it into the corner
            };
            const std::string status = cube ? Upgrade(game, TaughtCube(), pull) : Salvage(game, OneByOne(), pull);
            CHECK(status.starts_with("stopped") && status.ends_with("mouse moved"));
            CHECK(game.clicks == clicksWhenMoved && game.items.size() == leftWhenMoved && leftWhenMoved > 0);
        }
    }
}

// The other reasons to stop (AGENTS.md, "Safety boundaries").
static void TestRunnersStop() {
    const auto after = [](uint64_t at, const std::function<void()>& what) {
        return [at, what](uint64_t ms) { if (ms >= at) what(); };
    };
    for (const bool cube : {false, true}) {
        const auto run = [cube](FakeGame& game, const Meanwhile& meanwhile) {
            game.Fill(40, ItemRarity::Rare);
            return cube ? Upgrade(game, TaughtCube(), meanwhile) : Salvage(game, OneByOne(), meanwhile);
        };
        FakeGame esc;
        CHECK(run(esc, after(1000, [&] { esc.esc = true; })).ends_with(": Esc") && !esc.items.empty());
        FakeGame focus;
        CHECK(run(focus, after(2000, [&] { focus.focused = false; })).ends_with("game lost focus") && !focus.items.empty());
        FakeGame closed;
        CHECK(run(closed, after(1000, [&] { closed.salvageOpen = closed.cubeOpen = false; })).ends_with("closed") && !closed.items.empty());
    }
    {
        FakeGame game;
        game.Fill(40, ItemRarity::Rare);
        game.cursorLost = true;  // clicked items stay where they are
        CHECK(Salvage(game, OneByOne()).find("an item did not salvage") != std::string::npos && game.items.size() == 40);
    }
    {
        FakeGame game;
        game.Fill(40, ItemRarity::Rare);
        SalvageRules rules = OneByOne();
        rules.maxPerRun = 7;
        CHECK(Salvage(game, rules) == "done: 7 item(s) salvaged (run limit reached)" && game.items.size() == 33);
    }
    {
        FakeGame game;
        game.Fill(20, ItemRarity::Rare);
        CubeRules rules = TaughtCube();
        rules.maxPerRun = 5;
        CHECK(Upgrade(game, rules) == "done: 5 rare(s) upgraded (run limit reached)" && game.upgraded == 5);
        FakeGame refusing;
        refusing.Fill(10, ItemRarity::Rare);
        for (FakeGame::Item& it : refusing.items) it.refused = true;
        CHECK(Upgrade(refusing, TaughtCube()).find("refused 3 items in a row") != std::string::npos);
        FakeGame untaught;
        untaught.Fill(10, ItemRarity::Rare);
        CHECK(Upgrade(untaught, CubeRules{}).find("page you taught me") != std::string::npos && untaught.clicks == 0);
    }
}

// ---- the HUD, drawn without a window ------------------------------------------------------------------

namespace d3hud {
// A HudRenderer with its own Dear ImGui and its own settings file. Being its friend, it can look at what the HUD remembers
// and draw one settings page alone.
struct HudTest {
    std::filesystem::path dir;
    HudRenderer hud;
    PluginHost* plugins = nullptr;  // hears of every frame, like in the overlay's main loop
    HudOptions options;
    std::unique_ptr<WorldSnapshot> snap = std::make_unique<WorldSnapshot>();
    float width = 1920.f, height = 1080.f;

    explicit HudTest(const char* name) : dir(std::filesystem::temp_directory_path() / "d3hud_overlay_tests" / name) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;  // nobody uploads them
        hud.SetLayoutPath(Ini());
        options.mouseLive = true;
    }
    ~HudTest() {
        ImGui::DestroyContext();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    HudTest(const HudTest&) = delete;
    HudTest& operator=(const HudTest&) = delete;

    std::filesystem::path Ini() const { return dir / "d3hud.ini"; }
    MinimapLayout& layout() { return hud.layout_; }
    std::string status() const { return hud.layoutStatus_; }

    // What the settings file says about a key; "" = nothing.
    std::string Saved(const std::string& key) const {
        std::ifstream in(Ini());
        for (std::string line; std::getline(in, line);)
            if (line.starts_with(key + "=")) return line.substr(key.size() + 1);
        return "";
    }

    void Begin() {
        ImGui::GetIO().DisplaySize = ImVec2(width, height);
        ImGui::GetIO().DeltaTime = 1.f / 60.f;
        ImGui::NewFrame();
        ++snap->frameIndex;
        if (plugins != nullptr) plugins->OnFrame(*snap, width, height);
    }
    void Frame(int count = 1) {
        for (int i = 0; i < count; ++i) {
            Begin();
            options.hotCount = 0;
            hud.Draw(*snap, options, 60.0, "test");
            ImGui::Render();
        }
    }
    // Draws one settings page by its id; `press` = the label of a button or checkbox on it to click.
    void Page(const char* id, const char* press = nullptr) {
        const auto page = std::ranges::find(hud.settingsPages_, id, &SettingsPage::id);
        CHECK(page != hud.settingsPages_.end());
        if (page == hud.settingsPages_.end()) return;
        for (int frame = 0; frame < 3; ++frame) {  // a click asked for in one frame happens in the next
            Begin();
            ImGui::SetNextWindowSize(ImVec2(1000.f, 1000.f));
            ImGui::Begin("page");
            if (press != nullptr && frame == 0) ImGui::ActivateItemByID(ImGui::GetID(press));
            page->draw();
            ImGui::End();
            ImGui::Render();
        }
    }
    // A window the HUD drew in the last frame; null when it was not there.
    static ImGuiWindow* Window(const char* name) {
        ImGuiWindow* w = ImGui::FindWindowByName(name);
        return w != nullptr && w->Active ? w : nullptr;
    }
    // Clicks a button of such a window; it hears of it in the next frame, which this draws.
    void Press(const char* window, const char* label) {
        ImGuiWindow* w = Window(window);
        CHECK(w != nullptr);
        if (w == nullptr) return;
        ImGui::ActivateItemByID(w->GetID(label));
        Frame();
    }
    // How many vertices of the last frame have this colour (0xRRGGBB), whatever their opacity.
    static int Painted(uint32_t rgb) {
        const ImU32 want = IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 0);
        int n = 0;
        for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists)
            for (const ImDrawVert& v : list->VtxBuffer) n += (v.col & ~IM_COL32_A_MASK) == want;
        return n;
    }
    // What the HUD holds of plugins: their dock panels, boxes and settings pages (without the host's own page).
    size_t PluginParts() const {
        return hud.pluginPanels_.size() + hud.pluginBoxes_.size() +
               static_cast<size_t>(std::ranges::count_if(hud.settingsPages_, [](const SettingsPage& p) { return p.id.contains('.') && !p.id.starts_with("panel."); }));
    }
    void WritePlugin(const std::string& name, const std::string& mainLua) {
        std::filesystem::create_directories(dir / "plugins" / name);
        std::ofstream(dir / "plugins" / name / "plugin.lua") << "return { name = '" << name << "', version = '1', api = 1 }";
        std::ofstream(dir / "plugins" / name / "main.lua") << mainLua;
    }
    ActorSnapshot& AddActor(ActorKind kind, float x, float y, const char* name) {
        ActorSnapshot& a = snap->actors[snap->actorCount++];
        a = ActorSnapshot{};
        a.id = snap->actorCount;
        a.kind = kind;
        a.world = {x, y};
        strcpy_s(a.name, name);
        return a;
    }
};
}  // namespace d3hud

// Copies of an elite are dots like any other monster on both maps, and the ring goes to the nearest real one.
static void TestMapMarkers() {
    constexpr uint32_t kRareRgb = 0xABCD01, kTrashRgb = 0x01ABCD;  // colours nothing else on the screen has
    HudTest t("markers");
    t.layout().kinds[static_cast<int>(ActorKind::Rare)].rgb = kRareRgb;
    t.layout().kinds[static_cast<int>(ActorKind::Trash)].rgb = kTrashRgb;
    t.layout().eliteRing = false;
    for (const bool bigMap : {false, true}) {
        t.snap->ui.bigMapOpen = bigMap;
        t.snap->actorCount = 0;
        t.AddActor(ActorKind::Rare, 30.f, 0.f, "Real");
        t.Frame();
        const int one = HudTest::Painted(kRareRgb);
        CHECK(one > 0 && HudTest::Painted(kTrashRgb) == 0);
        t.AddActor(ActorKind::Rare, 10.f, 0.f, "Copy").itemFlags = kActorFlagIllusion;
        t.Frame();
        CHECK(HudTest::Painted(kRareRgb) == one && HudTest::Painted(kTrashRgb) > 0);
    }
    // the ring: around a copy it would be drawn, too, if it were the only one
    t.snap->ui.bigMapOpen = false;
    t.snap->actorCount = 0;
    t.AddActor(ActorKind::Rare, 10.f, 0.f, "Copy").itemFlags = kActorFlagIllusion;
    const auto vertices = [&t](bool ring) {
        t.layout().eliteRing = ring;
        t.Frame();
        return ImGui::GetDrawData()->TotalVtxCount;
    };
    CHECK(vertices(true) == vertices(false));
    t.snap->actors[0].itemFlags = 0;
    CHECK(vertices(true) > vertices(false));
}

// With the settings of a new installation nothing is destroyed by a single click, and what the user put out of reach is
// not even counted.
static void TestDestructiveButtonsAskFirst() {
    HudTest t("buttons");
    SalvageStatus anvil;
    CubeStatus cube;
    t.options.salvage = &anvil;
    t.options.cube = &cube;
    FakeGame game;
    game.Fill(8, ItemRarity::Rare);  // two columns: 6 items and 2
    game.salvageOpen = true;
    game.Frame();
    *t.snap = *game.snap;
    t.Frame(2);
    t.Press("##salvage_button", "Salvage 8 item(s)");
    CHECK(!anvil.startClicked);
    t.Press("##salvage_button", "Click again: salvage 8!");
    CHECK(anvil.startClicked && !cube.startClicked);

    game.salvageOpen = false;
    game.cubeOpen = true;
    game.now += 1000;
    game.Frame();
    *t.snap = *game.snap;
    t.layout().cubeRules.upgradeSig[0] = TaughtCube().upgradeSig[0];
    t.layout().cubeRules.upgradeSig[1] = TaughtCube().upgradeSig[1];
    for (int y = 0; y < kBackpackRows; ++y) t.layout().safeArea.Toggle(0, y);
    t.Frame(2);
    CHECK(HudTest::Window("##salvage_button") == nullptr);
    CHECK(HudTest::Window("##safe_toolbar") != nullptr);  // the safe area counts here, so it can be seen and changed here
    t.Press("##cube_panel", "Upgrade 2 rare(s)");
    CHECK(!cube.startClicked);
    t.Press("##cube_panel", "Click again: upgrade 2!");
    CHECK(cube.startClicked);
}

// What a settings page says about the file is true.
static void TestSettingsPagesSave() {
    HudTest t("pages");
    // ground labels: saved with the change itself
    CHECK(t.layout().labels.enabled && t.Saved("labels.enabled").empty());
    t.Page("labels", "label items on the ground");
    CHECK(!t.layout().labels.enabled && t.Saved("labels.enabled") == "0" && t.status() == "saved");
    t.Page("labels", "Reset labels");
    CHECK(t.layout().labels.enabled && t.Saved("labels.enabled") == "1" && t.status() == "saved");
    // minimap: tried out first, saved with the button; until then the page does not call it saved
    CHECK(t.layout().eliteRing);
    t.Page("minimap", "ring on the nearest rare/champion");
    CHECK(!t.layout().eliteRing && t.Saved("eliteRing") == "1" && t.status().find("not saved") != std::string::npos);
    t.Page("minimap", "Save");
    CHECK(t.Saved("eliteRing") == "0" && t.status() == "saved");
}

// The real plugin host: a plugin whose main.lua gives up half way leaves nothing behind that the HUD would call later.
static void TestPluginsInTheHud() {
    // each part paints in a colour of its own
    const std::string everything =
        "d3hud.on('frame', function() d3hud.draw_rect(5, 5, 50, 50, 0xFFAB0101) end)\n"
        "d3hud.page{ id = 'page', title = 'Page', draw = function(ui) ui.text_colored(0xFFAB0202, 'page') end }\n"
        "d3hud.panel{ id = 'panel', title = 'Panel', draw = function(ui) ui.text('panel') end }\n"
        "d3hud.box{ id = 'box', title = 'Box', draw = function(x, y) d3hud.draw_rect(x, y, x + 10, y + 10, 0xFFAB0303) return 10, 10 end }\n";
    HudTest t("plugins");
    t.WritePlugin("broken", everything + "error('gave up')");
    t.WritePlugin("whole", everything);
    PluginHost host(t.hud);
    t.plugins = &host;
    host.LoadAll(t.dir / "plugins", t.dir / "plugins.ini");
    CHECK(host.plugins().size() == 2);
    if (host.plugins().size() != 2) return;
    CHECK(host.plugins()[0].plugin == nullptr && host.plugins()[0].error.find("gave up") != std::string::npos);
    CHECK(host.plugins()[1].plugin != nullptr && host.plugins()[1].error.empty());
    CHECK(t.PluginParts() == 3);  // those of the whole one
    t.Frame(3);
    CHECK(HudTest::Painted(0xAB0101) == 4 && HudTest::Painted(0xAB0303) == 4);  // one rectangle each
    t.Page("plugins");
    t.Page("whole.page");
    CHECK(HudTest::Painted(0xAB0202) > 0 && host.plugins()[1].plugin->errorCount() == 0);
}

int main() {
    TestRunnersWork();
    TestRunnersYieldTheMouse();
    TestRunnersStop();
    TestMapMarkers();
    TestDestructiveButtonsAskFirst();
    TestSettingsPagesSave();
    TestPluginsInTheHud();
    if (g_failures == 0) {
        std::print("all overlay tests passed\n");
        return 0;
    }
    std::print("{} test failure(s)\n", g_failures);
    return 1;
}
