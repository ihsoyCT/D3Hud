// Tests of the overlay's code, run via CTest: the two mouse runners against a fake game, and the HUD drawn by a Dear ImGui
// without a window or a graphics device. Nothing in this program can reach the real mouse, keyboard or game.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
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
    bool focusRefused = false;       // Windows does not give the game the focus when it is asked to
    int clicks = 0;
    int clicksElsewhere = 0;         // while another window has the focus

    [[nodiscard]] uint64_t NowMs() const override { return now; }
    [[nodiscard]] bool GameExists() const override { return exists; }
    [[nodiscard]] bool GameHasFocus() const override { return focused; }
    void FocusGame() override { focused = focused || !focusRefused; }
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
        if (!focused) {
            ++clicksElsewhere;
            return;
        }
        const float x = static_cast<float>(cursor.x - origin.x), y = static_cast<float>(cursor.y - origin.y);
        if (salvageOpen) ClickAtSmith(x, y, right);
        if (cubeOpen) ClickAtCube(x, y, right);
    }

    // --- the game ---
    bool salvageOpen = false, cubeOpen = false;
    bool cursorLost = false;  // the anvil's salvage cursor does not work: clicked items stay
    bool promptStuck = false;     // the OK of the game's question does nothing
    bool otherQuestion = false;   // a question about something else is open
    int otherAnswers = 0;         // it was clicked away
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
        u.confirmOpen = prompt_ != 0 || otherQuestion;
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
        if (otherQuestion) {
            otherAnswers += Hit(kPromptOk, x, y);
            return;
        }
        if (prompt_ != 0) {  // everything else waits for the answer
            if (!Hit(kPromptOk, x, y) || promptStuck) return;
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

// Nothing is clicked unless the game has the focus: the click would go to the window in front of it.
static void TestRunnersNeedTheFocus() {
    for (const bool cube : {false, true}) {
        const auto run = [cube](FakeGame& game, const Meanwhile& meanwhile) {
            game.Fill(10, ItemRarity::Rare);
            return cube ? Upgrade(game, TaughtCube(), meanwhile) : Salvage(game, OneByOne(), meanwhile);
        };
        FakeGame refused;
        refused.focused = false;
        refused.focusRefused = true;
        CHECK(run(refused, nullptr).ends_with("the game did not get the focus") && refused.clicks == 0);
        FakeGame late;  // it takes Windows a second
        late.focused = false;
        late.focusRefused = true;
        CHECK(run(late, [&](uint64_t ms) { late.focused = ms >= 1000; }).starts_with("done: 10 "));
        CHECK(late.clicks > 0 && late.clicksElsewhere == 0);
        FakeGame lost;  // taken away again soon after the start
        CHECK(run(lost, [&](uint64_t ms) { lost.focused = ms < 500; }).ends_with("game lost focus"));
        CHECK(lost.clicks > 0 && lost.clicksElsewhere == 0);
    }
}

// The run limit also holds for the game's own "salvage all" buttons, which take every item of a colour at once.
static void TestSalvageRunLimit() {
    SalvageRules rules;
    CHECK(rules.useGameSalvageAll);
    rules.maxPerRun = 5;
    {
        FakeGame game;
        game.Fill(20, ItemRarity::Rare);
        CHECK(Salvage(game, rules) == "done: 5 item(s) salvaged (run limit reached)" && game.items.size() == 15);
    }
    {
        FakeGame game;
        game.Fill(5, ItemRarity::Rare);  // just as many as allowed: the button may do it
        CHECK(Salvage(game, rules) == "done: 5 item(s) salvaged" && game.items.empty() && game.clicks == 1);
    }
    {
        FakeGame game;
        game.Fill(20, ItemRarity::Rare);
        for (int i = 0; i < 3; ++i) game.items[i].rarity = ItemRarity::Magic;
        CHECK(Salvage(game, rules) == "done: 5 item(s) salvaged (run limit reached)");
        CHECK(game.items.size() == 15 && std::ranges::none_of(game.items, [](const FakeGame::Item& i) { return i.rarity == ItemRarity::Magic; }));
    }
    {
        FakeGame game;
        game.Fill(10, ItemRarity::Rare);
        for (int i = 0; i < 5; ++i) game.items[i].rarity = ItemRarity::Magic;  // the limit is used up by the blue ones
        CHECK(Salvage(game, rules) == "done: 5 item(s) salvaged (run limit reached)" && game.items.size() == 5 && game.clicks == 1);
    }
}

// The game's "are you sure?": answered when our own click raised it, and not for ever.
static void TestSalvageQuestions() {
    {
        FakeGame game;
        game.Fill(6, ItemRarity::Legendary);
        game.promptStuck = true;
        CHECK(Salvage(game, OneByOne()).ends_with("a question of the game stays open"));
        CHECK(game.items.size() == 6 && game.clicks < 30 && game.now < 1'000'000 + 10'000);
    }
    {
        FakeGame game;
        game.Fill(6, ItemRarity::Rare);
        game.otherQuestion = true;  // "delete this item?", say: open since before the run
        CHECK(Salvage(game, OneByOne()).ends_with("a question of the game stays open") && game.clicks == 0);
    }
    {
        FakeGame game;
        game.Fill(6, ItemRarity::Rare);
        game.otherQuestion = true;  // answered by the user in time: the run goes on
        CHECK(Salvage(game, OneByOne(), [&](uint64_t ms) { if (ms > 1500) game.otherQuestion = false; }) == "done: 6 item(s) salvaged");
        CHECK(game.otherAnswers == 0 && game.items.empty());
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
    float delta = 1.f / 60.f;  // seconds per frame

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
        ImGui::GetIO().DeltaTime = delta;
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
    // Draws one settings page by its id; `press` = the label of a button or checkbox on it to click, `row` = the name of the
    // table row or list entry it belongs to. `typed` is what is then typed at the end of a text field.
    void Page(const char* id, const char* press = nullptr, const char* row = nullptr, const std::string& typed = "") {
        const auto page = std::ranges::find(hud.settingsPages_, id, &SettingsPage::id);
        CHECK(page != hud.settingsPages_.end());
        if (page == hud.settingsPages_.end()) return;
        for (int frame = 0; frame < (typed.empty() ? 3 : 8); ++frame) {  // a click asked for in one frame happens in the next
            if (!typed.empty() && (frame == 3 || frame == 4)) ImGui::GetIO().AddKeyEvent(ImGuiKey_End, frame == 3);
            if (frame == 5) ImGui::GetIO().AddInputCharactersUTF8(typed.c_str());
            Begin();
            ImGui::SetNextWindowSize(ImVec2(1000.f, 1000.f));
            ImGui::Begin("page");
            if (press != nullptr && frame == 0) {
                if (row != nullptr) ImGui::PushID(row);
                ImGui::ActivateItemByID(ImGui::GetID(press));
                if (row != nullptr) ImGui::PopID();
            }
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
    // What was written in the last frame, without spaces, one line per window. Read back from the glyphs that were drawn; draw
    // a few frames first, until every glyph has its place in the font texture.
    static std::string Shown() {
        std::map<std::pair<float, float>, char> glyphs;  // by the texture position of the top left corner
        auto& baked = ImGui::GetIO().Fonts->Builder->BakedPool;
        for (int i = 0; i < baked.Size; ++i)
            for (const ImFontGlyph& g : baked[i].Glyphs)
                if (g.Visible && g.Codepoint < 128) glyphs[{g.U0, g.V0}] = static_cast<char>(g.Codepoint);
        std::string drawn;
        for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
            for (const ImDrawVert& v : list->VtxBuffer)
                if (const auto g = glyphs.find({v.uv.x, v.uv.y}); g != glyphs.end()) drawn += g->second;
            drawn += '\n';
        }
        return drawn;
    }
    static bool Shows(std::string text) {
        std::erase(text, ' ');
        return Shown().find(text) != std::string::npos;
    }
    // Pins one of the HUD's own panels, large enough for everything in it.
    void Pin(PanelId id) {
        const int p = static_cast<int>(id);
        layout().panelPinned[p] = true;
        layout().panelX[p] = layout().panelY[p] = 0.05f;
        layout().panelW[p] = 0.6f;
        layout().panelH[p] = 0.9f;
    }
    // Opens a section (a collapsing header) of a window.
    static void Unfold(const char* window, const char* header) {
        ImGuiWindow* w = Window(window);
        CHECK(w != nullptr);
        if (w != nullptr) w->StateStorage.SetInt(w->GetID(header), 1);
    }
    ItemSnapshot& AddItem(const char* name, const char* type, int location, int x = 0, int y = 0) {
        ItemSnapshot& it = snap->items[snap->itemCount++];
        it = ItemSnapshot();
        it.id = 1000u + snap->itemCount;
        it.snoId = 7;
        it.rarity = ItemRarity::Legendary;
        it.identified = 1;
        it.location = static_cast<uint8_t>(location);
        it.gridX = static_cast<uint8_t>(x);
        it.gridY = static_cast<uint8_t>(y);
        it.height = 1;
        strcpy_s(it.name, name);
        strcpy_s(it.typeName, type);
        return it;
    }
    auto Runs() const { return hud.runs_; }
    auto Run() const { return hud.run_; }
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
    std::vector<std::string> PluginPages() const {
        std::vector<std::string> ids;
        for (const SettingsPage& p : hud.settingsPages_)
            if (p.id.contains('.') && !p.id.starts_with("panel.")) ids.push_back(p.id);
        return ids;
    }
    void PinPlugins() {
        for (const auto& p : hud.pluginPanels_) hud.layout_.pluginPanels[p.id].pinned = true;
    }
    MinimapLayout::PluginPanelState& PanelState(const char* id) { return hud.layout_.pluginPanels[id]; }
    void AddPanel(const char* id) { hud.AddPluginPanel(id, id, [] { ImGui::TextUnformatted("panel"); }, ImVec2(300.f, 200.f)); }
    void AddBox(const char* id) {
        hud.AddPluginBox(id, id, [](ImVec2, ImVec2* size) { *size = ImVec2(50.f, 20.f); }, ImVec2(0.1f, 0.1f));
    }
    // Opens Settings on a page, waiting for a new hotkey, as after a click on one of the keys there.
    void CaptureHotkey() {
        CHECK(hud.OpenSettingsPage("hotkeys"));
        Frame();
        hud.captureHotkey_ = 0;
        hud.captureReady_ = false;  // as long as this is false a key pressed right now, on the real keyboard, is ignored
        Frame();
        hud.captureReady_ = false;
    }
    int Drops() const { return hud.sessDrops_; }
    size_t DropLog() const { return hud.drops_.size(); }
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

// Loading a profile brings everything back that was saved with it, the plugins' panels and boxes included.
static void TestProfileKeepsPlugins() {
    HudTest t("profiles");
    {
        std::ofstream f(t.Ini());
        f << "pluginpanel.dps.main.pinned=1\npluginpanel.dps.main.hotkey=119\npluginpanel.dps.main.x=0.25\npluginpanel.dps.main.y=0.5\n"
             "pluginbox.dps.bar.x=0.7\npluginbox.dps.bar.y=0.2\npluginpanel.gone.main.x=0.33\npluginbox.gone.box.x=0.44\n";
    }
    std::ofstream(t.dir / L"d3hud.\u043F\u0440\u043E\u0444\u0438\u043B\u044C \u65E5\u672C.ini") << "uiScale=1.5\n";  // named by the user
    t.hud.SetLayoutPath(t.Ini());
    t.AddPanel("dps.main");
    t.AddBox("dps.bar");
    t.Frame();
    CHECK(t.PanelState("dps.main").x == 0.25f && t.PanelState("dps.main").hotkey == 119);
    // "gone" is a plugin that is not here today (switched to another folder, or it failed to load): its places are kept
    t.Page("labels", "label items on the ground");  // any change that saves
    CHECK(t.Saved("pluginpanel.dps.main.x") == "0.2500" && t.Saved("pluginbox.dps.bar.x") == "0.7000");
    CHECK(t.Saved("pluginpanel.gone.main.x") == "0.3300" && t.Saved("pluginbox.gone.box.x") == "0.4400");

    std::filesystem::copy_file(t.Ini(), t.dir / "d3hud.farm.ini");
    t.PanelState("dps.main").x = 0.9f;  // moved since
    t.layout().pluginBoxes["dps.bar"].x = 0.1f;
    t.AddPanel("newer.main");  // the profile does not know this one
    t.PanelState("newer.main").x = 0.6f;
    t.Page("profiles", "Load", "farm");
    CHECK(t.status() == "profile loaded" && !t.layout().labels.enabled);
    CHECK(t.PanelState("dps.main").x == 0.25f && t.PanelState("dps.main").pinned && t.PanelState("dps.main").hotkey == 119);
    CHECK(t.layout().pluginBoxes["dps.bar"].x == 0.7f && t.PanelState("newer.main").x == 0.6f);
    t.Frame();
    CHECK(t.Saved("pluginpanel.dps.main.x") == "0.2500" && t.Saved("pluginbox.dps.bar.x") == "0.7000" && t.Saved("pluginpanel.newer.main.x") == "0.6000");

    // the one with the name no ANSI code page can hold, which closed the overlay when this page was opened
    t.Page("profiles", "Load", "\xD0\xBF\xD1\x80\xD0\xBE\xD1\x84\xD0\xB8\xD0\xBB\xD1\x8C \xE6\x97\xA5\xE6\x9C\xAC");
    CHECK(t.layout().uiScale == 1.5f && t.PanelState("dps.main").x == 0.25f);
    t.Page("profiles", "Delete", "farm");
    CHECK(!std::filesystem::exists(t.dir / "d3hud.farm.ini"));
}

// While a hotkey is being captured the global hotkeys are off, so the capture must not outlive its page.
static void TestHotkeyCaptureEnds() {
    const auto after = [](const std::function<void(HudTest&)>& what) {
        HudTest t("hotkeys");
        t.CaptureHotkey();
        CHECK(t.hud.capturingHotkey());
        what(t);
        t.Frame(2);
        return t.hud.capturingHotkey();
    };
    CHECK(!after([](HudTest& t) { t.layout().panelPinned[static_cast<int>(PanelId::Settings)] = false; }));  // closed with its X
    CHECK(!after([](HudTest& t) { CHECK(t.hud.OpenSettingsPage("general")); }));
    CHECK(!after([](HudTest& t) { t.options.showPanels = false; }));
    CHECK(!after([](HudTest& t) { t.width = t.height = 0.f; }));
}

// A drop counts once, whatever happens to the log.
static void TestDropsCountOnce() {
    HudTest t("drops");
    t.snap->itemCount = 5;
    for (int i = 0; i < 5; ++i) {
        ItemSnapshot& it = t.snap->items[i];
        it.id = 100 + i;
        it.snoId = 7;
        it.location = kItemLocationGround;
        it.rarity = ItemRarity::Legendary;
    }
    t.layout().drops.maxEntries = 3;
    t.Frame(5);
    CHECK(t.Drops() == 5 && t.DropLog() == 3);
    t.Page("panel.drops", "Clear log");
    CHECK(t.DropLog() == 0);
    t.Frame(5);
    CHECK(t.Drops() == 5 && t.DropLog() == 0);
    t.snap->items[0].snoId = 8;  // another item with an id the game had given out before
    t.Frame(5);
    CHECK(t.Drops() == 6 && t.DropLog() == 1);
}

// Minimising the game (its picture is 0 x 0 then) leaves the panels as they were.
static void TestMinimisedGame() {
    HudTest t("minimised");
    t.AddPanel("dps.main");
    t.PanelState("dps.main") = {.pinned = true, .x = 0.2f, .y = 0.3f, .w = 0.3f, .h = 0.4f};
    CHECK(t.hud.OpenSettingsPage("general"));
    t.Frame(5);
    const int settings = static_cast<int>(PanelId::Settings);
    const float w = t.layout().panelW[settings], h = t.layout().panelH[settings];
    CHECK(w > 0.3f && w < 1.f && h > 0.3f && h < 1.f);
    CHECK(std::fabs(t.PanelState("dps.main").w - 0.3f) < 0.01f);
    for (const auto& [width, height] : {std::pair{0.f, 0.f}, std::pair{160.f, 28.f}}) {
        t.width = width;
        t.height = height;
        t.Frame(5);
        t.width = 1920.f;
        t.height = 1080.f;
        t.Frame(5);
        CHECK(t.layout().panelW[settings] == w && t.layout().panelH[settings] == h);
        CHECK(std::fabs(t.PanelState("dps.main").w - 0.3f) < 0.01f && std::fabs(t.PanelState("dps.main").h - 0.4f) < 0.01f);
        CHECK(t.PanelState("dps.main").x == 0.2f && t.PanelState("dps.main").y == 0.3f);
    }
}

// The Items panel says what the salvage rules think of each item, and plugins are told the same.
static void TestItemVerdicts() {
    HudTest t("verdicts");
    t.layout().safeArea.Toggle(0, 0);
    t.AddItem("Goldwrap", "Belt", kItemLocationBackpack, 3);
    t.AddItem("Nemesis Bracers", "Bracers", kItemLocationBackpack, 0, 0);
    t.AddItem("Aughild's Rule", "Bracers", kItemLocationBackpack, 4).primal = 1;
    t.AddItem("Focus", "Ring", 11);
    t.WritePlugin("verdicts",
                  "d3hud.on('frame', function()\n"
                  "  for i = 1, d3hud.frame().item_count do\n"
                  "    d3hud.draw_rect(i, 5, i + 1, 6, 0xFFAB1000 + 16 * i + d3hud.item(i).verdict)\n"
                  "  end\n"
                  "end)\n");
    PluginHost host(t.hud);
    t.plugins = &host;
    host.LoadAll(t.dir / "plugins", t.dir / "plugins.ini");
    t.Pin(PanelId::Items);
    t.Frame(4);
    CHECK(HudTest::Shows("Goldwrap") && HudTest::Shows("Legendary-salvage"));  // "-": not ancient
    CHECK(HudTest::Shows("Legendary-safearea") && HudTest::Shows("Primalprimal"));
    CHECK(!HudTest::Shows("JUNK") && !HudTest::Shows("KEEP"));
    CHECK(HudTest::Painted(0xAB1011) == 4 && HudTest::Painted(0xAB1022) == 4 && HudTest::Painted(0xAB1032) == 4 && HudTest::Painted(0xAB1040) == 4);
}

// A rift is one run with all its floors and its loot, and the line at the top of the screen keeps its pace.
static void TestRiftIsOneRun() {
    constexpr uint32_t kTown = 161507, kFloor1 = 20, kFloor2 = 30;
    HudTest t("runs");
    t.delta = 0.1f;
    t.Pin(PanelId::Drops);
    t.layout().drops.showRunTimer = true;
    float progress = 0.f;
    const auto go = [&](double seconds, int bar, uint32_t place, float gain = 0.f) {
        const int n = static_cast<int>(seconds * 10.0 + 0.5);
        for (int i = 0; i < n; ++i) {
            progress += gain / n;
            t.snap->ui.riftOpen = static_cast<uint8_t>(bar);
            t.snap->ui.riftProgress = progress;
            t.snap->worldSnoId = place;
            t.Frame();
        }
    };
    const auto drop = [&](const char* name) { t.AddItem(name, "Ring", kItemLocationGround); };
    go(40.5, 0, kTown);
    CHECK(HudTest::Shows("Run 00:40") && !HudTest::Shows("ETA"));
    go(60.5, 2, kFloor1, 0.3f);
    CHECK(HudTest::Shows("Rift 30%   ETA 02:") && HudTest::Shows("GR timer 13:59 left (est.)") && HudTest::Shows("Run 01:00"));
    drop("Focus");
    go(6, 0, kFloor2);
    go(54, 2, kFloor2, 0.3f);
    CHECK(HudTest::Shows("Rift 60%   ETA 01:") && HudTest::Shows("GR timer 12:59 left (est.)"));
    go(40, 0, kTown);  // to the stash and back
    go(60, 2, kFloor2, 0.4f);
    CHECK(HudTest::Shows("Rift 100%   guardian") && !HudTest::Shows("ETA"));
    drop("Restraint");
    go(20, 0, kFloor2);  // dead, picking up what it left
    drop("Halo of Lyrse");
    go(1, 0, kFloor2);
    CHECK(t.Run().rift == 1 && t.Run().drops == 3 && std::fabs(t.Run().seconds - 180.0) < 1.0);
    go(60, 0, kTown);
    progress = 0.f;
    go(60, 2, kFloor1, 0.2f);
    int rifts = 0;
    for (const auto& r : t.Runs()) rifts += r.rift != 0 && r.seconds > 1.0;
    CHECK(rifts == 1 && t.Run().rift == 2 && t.Run().drops == 0);
    HudTest::Unfold("Drops", "Runs");
    t.Frame(3);
    CHECK(HudTest::Shows("GreaterRift(now)") && HudTest::Shows("03:00300GreaterRift") && !HudTest::Shows("place"));  // time, 3 drops, 0, 0
    t.Page("panel.drops", "list stays outside of rifts too (bounties, town)");
    CHECK(t.Saved("drops.runsElsewhere") == "1");
    t.Frame(3);
    CHECK(HudTest::Shows("place 161507"));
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

// Every plugin of the release in the real host, through 20 seconds of a greater rift with a level-up in the middle: it loads,
// and its events, boxes, panel and pages run without an error.
static void TestBundledPlugins() {
    HudTest t("bundled");
    PluginHost host(t.hud);
    t.plugins = &host;
    host.LoadAll(std::filesystem::path(D3HUD_SOURCE_DIR) / "plugins", t.dir / "plugins.ini");
    CHECK(host.plugins().size() >= 10);
    WorldSnapshot& s = *t.snap;
    s.worldSnoId = 20;
    s.ui.riftOpen = 2;
    s.ui.riftTimerFraction = 0.1f;
    s.ui.minimapOpen = s.ui.inventoryOpen = 1;
    for (const ActorKind kind : {ActorKind::Champion, ActorKind::Rare, ActorKind::Boss, ActorKind::Trash, ActorKind::Pylon}) {
        ActorSnapshot& a = t.AddActor(kind, 5.f + s.actorCount, 5.f, "x1_Fallen_Champion");
        a.affixMask = kind == ActorKind::Rare ? 0xFFu : 0u;
    }
    strcpy_s(t.AddActor(ActorKind::GroundEffect, 8.f, 8.f, "").name, "monsteraffix_molten_deathstart_proxy");
    s.effects[0] = {.sno = 324770, .startTick = 6000, .endTick = 9600};  // the Demon Hunter's cheat death is on cooldown
    s.effectCount = 1;
    s.player.valid = 1;
    s.player.heroClass = 3;
    s.player.level = 70;
    s.wallet.valid = 1;
    s.cube.valid = 1;
    t.delta = 0.1f;
    t.PinPlugins();
    for (int i = 0; i < 200; ++i) {
        s.timestampMs = 1000.0 + 100.0 * i;
        s.gameTick = 6000 + 6 * i;
        s.ui.riftProgress = i / 250.f;
        s.player.paragonLevel = i < 100 ? 800 : 801;
        s.player.paragonXpToNext = (i < 100 ? 100ull : 5100ull) * 1'000'000 - i * 1'000'000ull;
        for (int a = 0; a < 3; ++a) s.actors[a].currentHp = 1000.f - 4.f * i, s.actors[a].maxHp = 1000.f;
        t.Frame();
    }
    CHECK(HudTest::Shows("gained in 0:00:19: 19") && HudTest::Shows("Awareness") && HudTest::Shows("this fight 2.39K"));
    for (const std::string& id : t.PluginPages()) t.Page(id.c_str());
    for (const PluginHost::Entry& e : host.plugins()) {
        CHECK(e.plugin != nullptr && e.plugin->errorCount() == 0);
        if (e.plugin == nullptr || e.plugin->errorCount() > 0)
            fprintf(stderr, "%s: %s\n", e.folder.c_str(), e.plugin == nullptr ? e.error.c_str() : e.plugin->lastError().c_str());
    }
}

// A long text setting (the ground effects list has 610 characters) survives being edited on the options page.
static void TestLongPluginText() {
    HudTest t("longtext");
    t.WritePlugin("long", "d3hud.setting{ key = 'list', type = 'string', default = string.rep('abcde', 200), label = 'List' }\n"
                          "d3hud.on('frame', function() d3hud.draw_rect(5, 5, 50, 50, 0xFFAB0000 + #d3hud.get('list')) end)\n");
    PluginHost host(t.hud);
    t.plugins = &host;
    host.LoadAll(t.dir / "plugins", t.dir / "plugins.ini");
    t.Frame(2);
    CHECK(HudTest::Painted(0xAB0000 + 1000) == 4);
    t.Page("long.settings", "List", "long.list", "xyz");
    t.Frame(2);
    CHECK(HudTest::Painted(0xAB0000 + 1003) == 4);
}

int main() {
    TestRunnersWork();
    TestRunnersYieldTheMouse();
    TestRunnersStop();
    TestRunnersNeedTheFocus();
    TestSalvageRunLimit();
    TestSalvageQuestions();
    TestMapMarkers();
    TestDestructiveButtonsAskFirst();
    TestSettingsPagesSave();
    TestProfileKeepsPlugins();
    TestHotkeyCaptureEnds();
    TestDropsCountOnce();
    TestMinimisedGame();
    TestItemVerdicts();
    TestRiftIsOneRun();
    TestPluginsInTheHud();
    TestBundledPlugins();
    TestLongPluginText();
    if (g_failures == 0) {
        std::print("all overlay tests passed\n");
        return 0;
    }
    std::print("{} test failure(s)\n", g_failures);
    return 1;
}
