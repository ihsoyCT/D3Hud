// D3Hud.Reader — process attach, AOB scanning, offset resolution, memory capture.
//
//   D3Hud.Reader --list [filter]                 list processes
//   D3Hud.Reader --attach <pid|name>             attach, dump modules + offsets
//   D3Hud.Reader --capture <dir>                 dump readable private regions (M1a)
//   D3Hud.Reader --attach <name> --actors        dump classified actors (minimap source)
//   D3Hud.Reader --attach <name> --items         list equipped + backpack items
//   D3Hud.Reader --attach <name> --publish       live snapshots -> overlay ring
//                [--sno <path>]                  actor SNO table (default: next to exe)
//   D3Hud.Reader --scan-file <file> <pattern>    offline AOB scan (dumps, game exe)
//   D3Hud.Reader --selftest                      spawn marker child, find it, verify
//   D3Hud.Reader --marker-child <addr-file>      internal: sacrificial child for --selftest
#include "Win32.h"
#include <timeapi.h>

#include <algorithm>
#include <bit>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <set>
#include <print>
#include <map>
#include <string>
#include <unordered_map>

#include <vector>

#include "AcdTable.h"
#include "ActorList.h"
#include "AttribTable.h"
#include "MonsterAffixes.h"
#include "BasesCache.h"
#include "SceneTable.h"
#include "AobScanner.h"
#include "Offsets.h"
#include "Paths.h"
#include "PlayerTracker.h"
#include "Process.h"
#include "SharedRing.h"
#include "GroundEffects.h"
#include "InventoryPace.h"
#include "PlayerStats.h"
#include "SharedScan.h"
#include "SnoTable.h"
#include "UiControls.h"
#include "ArmoryTable.h"
#include "CubeTable.h"
#include "ItemReader.h"
#include "WalletTable.h"

using namespace d3hud;

// 16-byte unique marker embedded by --marker-child children.
static const uint8_t kMarker[16] = {0x44, 0x33, 0x48, 0x55, 0x44, 0x4D, 0x31, 0x4D,
                                    0x41, 0x52, 0x4B, 0x45, 0x52, 0x00, 0xDE, 0xAD};

static int RunMarkerChild() {
    // Allocate a page, drop the marker at a semi-random offset, print the
    // address, and idle so the parent can scan us.
    uint8_t* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE,
                                                       PAGE_READWRITE));
    if (page == nullptr) return 1;
    const size_t off = 1000;
    memcpy(page + off, kMarker, sizeof(kMarker));
    std::print("MARKER 0x{:X}\n", static_cast<unsigned long long>(
                                  reinterpret_cast<uintptr_t>(page + off)));
    fflush(stdout);
    Sleep(60000);
    return 0;
}

static int Selftest() {
    // Spawn a child of ourselves carrying the marker, attach, scan, verify the
    // address match is exact. Proves: OpenProcess, region walk, RPM, scanner.
    std::wstring cmd = L"\"" + ExePath().wstring() + L"\" --marker-child";  // quoted: the path may contain spaces
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NEW_CONSOLE, nullptr,
                        nullptr, &si, &pi)) {
        std::print(stderr, "FATAL: cannot spawn marker child\n");
        return 1;
    }
    // Read the child's stdout? Simpler: poll our own... no — child prints to its
    // console. Instead: scan first, then validate the marker reads back correctly.
    const UniqueHandle childProcess(pi.hProcess), childThread(pi.hThread);  // closed on every return below
    Sleep(500);
    auto proc = Process::OpenByPid(pi.dwProcessId);
    if (!proc) {
        std::print(stderr, "FATAL: cannot open child process\n");
        TerminateProcess(pi.hProcess, 1);
        return 1;
    }
    Pattern pat;
    Pattern::Parse("44 33 48 55 44 4D 31 4D 41 52 4B 45 52 00 DE AD", &pat);
    std::print("scanning child pid {} for marker...\n",
           static_cast<unsigned long>(pi.dwProcessId));
    auto hits = ScanProcess(*proc, pat, nullptr, 4);
    bool ok = false;
    uint64_t markerAddr = 0;
    for (uint64_t h : hits) {
        uint8_t back[16] = {};
        if (proc->Read(h, back, 16) && memcmp(back, kMarker, 16) == 0) {
            ok = true;
            markerAddr = h;
            break;
        }
    }
    std::print("selftest: {} hit(s), marker {} at 0x{:X}\n", hits.size(), ok ? "VERIFIED" : "FAILED",
           static_cast<unsigned long long>(markerAddr));
    TerminateProcess(pi.hProcess, 0);
    return ok ? 0 : 2;
}

static void EnsureDir(std::string path) {
    // create every component ("a\\b\\c"), ignoring errors for existing parts
    for (size_t i = 1; i < path.size(); ++i) {
        if (path[i] == '\\' || path[i] == '/') {
            CreateDirectoryA(path.substr(0, i).c_str(), nullptr);
        }
    }
    CreateDirectoryA(path.c_str(), nullptr);
}

static int Capture(Process& proc, const char* outDir) {
    EnsureDir(outDir);
    const std::string probe = std::string(outDir) + "\\index.txt";
    if (GetFileAttributesA(probe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::print(stderr,
                "FATAL: capture '{}' already exists - refusing to overwrite. Use a new name.\n",
                outDir);
        return 1;
    }
    std::string idxPath = std::string(outDir) + "\\index.txt";
    FILE* idx = nullptr;
    fopen_s(&idx, idxPath.c_str(), "w");
    if (idx == nullptr) {
        std::print(stderr, "FATAL: cannot write {}\n", idxPath.c_str());
        return 1;
    }
    std::print(idx, "# region_id base size protect type file_offset\n");
    std::print("capturing readable regions of pid {} ({}) -> {}\n",
           static_cast<unsigned long>(proc.pid()), proc.name().c_str(), outDir);
    auto regions = proc.Regions();
    uint64_t total = 0, dumped = 0;
    int id = 0;
    FILE* blob = nullptr;
    fopen_s(&blob, (std::string(outDir) + "\\regions.bin").c_str(), "wb");
    if (blob == nullptr) {
        fclose(idx);
        return 1;
    }
    // Giant private regions are the game's allocator arenas - they must be captured. Read in
    // chunks (one index entry per chunk) so one unreadable page only drops its own sub-chunk.
    const size_t kChunk = 16u << 20, kSubChunk = 64u << 10;
    auto dumpRange = [&](const RegionInfo& r, uint64_t base, size_t size) -> bool {
        std::vector<uint8_t> data = proc.ReadVec(base, size);
        if (data.empty()) return false;
        const uint64_t fileOff = static_cast<uint64_t>(_ftelli64(blob));
        fwrite(data.data(), 1, data.size(), blob);
        std::print(idx, "{} 0x{:X} {} 0x{:X} 0x{:X} 0x{:X}\n", id, static_cast<unsigned long long>(base),
                size, r.protect, r.type, static_cast<unsigned long long>(fileOff));
        dumped += data.size();
        id++;
        if ((id % 256) == 0) std::print("  {} regions, {} MB...\n", id, dumped >> 20);
        return true;
    };
    uint64_t skippedMapped = 0, unreadable = 0;
    for (const RegionInfo& r : regions) {
        total += r.size;
        if (r.type == MEM_MAPPED && r.size > (64u << 20)) {  // big mapped files: not game state
            skippedMapped += r.size;
            continue;
        }
        for (size_t off = 0; off < r.size; off += kChunk) {
            const size_t n = std::min(kChunk, r.size - off);
            if (dumpRange(r, r.base + off, n)) continue;
            for (size_t sub = 0; sub < n; sub += kSubChunk) {
                const size_t m = std::min(kSubChunk, n - sub);
                if (!dumpRange(r, r.base + off + sub, m)) unreadable += m;
            }
        }
    }
    fclose(blob);
    fclose(idx);
    std::print("capture done: {} regions, {} MB of {} MB committed-readable "
           "(skipped {} MB big mapped files, {} MB unreadable)\n",
           id, dumped >> 20, total >> 20, skippedMapped >> 20, unreadable >> 20);
    return 0;
}

static std::filesystem::path DefaultSnoPath() { return ExeDir() / "sno_actors.tsv"; }

static std::filesystem::path ExeSiblingPath(const char* file) { return ExeDir() / file; }

// The areas monsters leave on the ground are the actors named in the groundeffects plugin's "list" setting. The overlay
// keeps the settings in plugins.ini; this reads them from there (no list saved yet: the built-in one) and again whenever
// the file changes, so a name added in the overlay is picked up in a few seconds.
static void RefreshGroundEffectNames(bool force) {
    static std::filesystem::file_time_type seen{};
    static ULONGLONG checkedAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (!force && now - checkedAt < 3000) return;
    checkedAt = now;
    const std::filesystem::path path = ExeSiblingPath("plugins.ini");
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (!force && (ec || stamp == seen)) return;
    seen = ec ? std::filesystem::file_time_type{} : stamp;
    std::string text;
    if (File f = OpenFile(path, L"rb")) {
        char buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) text.append(buf, n);
    }
    std::string list;
    if (!IniValue(text, "groundeffects.list", &list)) list = kDefaultGroundEffects;
    std::vector<std::string> names;
    for (const GroundEffectSpec& s : ParseGroundEffects(list)) names.push_back(s.name);
    SetGroundEffectNames(names);
    std::print("ground effects: {} name(s) from the groundeffects plugin's list\n", names.size());
}

// Classified, drawable actors -> snapshot. The local player is the one of the
// Player actors that PickLocalPlayer names (ownerAcd, lastAcd, hint); *player receives it.
// Classify, then refine monsters by their ACD quality (champion/rare/...).
// Returns false if not drawn; *unresolved is set for monsters whose ACD record
// was not found in any known block.
static bool ClassifyWithQuality(const Process& proc, const AcdTable* acds, const SnoInfo* info,
                                const RawActor& a, ActorKind* kind, uint32_t* quality,
                                bool* unresolved) {
    *quality = 0xFFFFFFFF;
    *unresolved = false;
    if (info == nullptr || !ClassifyActor(info->kind, info->name, a.hasAcd(), a.dead, kind))
        return false;
    if (acds != nullptr && info->kind == "Monster" && a.hasAcd()) {
        if (acds->Quality(proc, a.acd, quality))
            *kind = ApplyMonsterQuality(*kind, *quality);
        else
            *unresolved = true;
    }
    return true;
}

// Pylon/shrine already clicked? Reads Gizmo_State / Gizmo_Has_Been_Operated
// from the gizmo's attribute group; *state/*operated get the raw values
// (0xFFFFFFFF = unreadable). Unknown counts as unused, so it stays visible.
static bool GizmoUsed(const Process& proc, const AcdTable* acds, const AttribTable* attribs,
                      const RawActor& a, uint32_t* state = nullptr, uint32_t* operated = nullptr) {
    uint32_t st = 0xFFFFFFFF, op = 0xFFFFFFFF;
    AcdItemRecord r;
    if (acds != nullptr && attribs != nullptr && a.hasAcd() && acds->ReadItem(proc, a.acd, &r)) {
        const auto res = attribs->Get(proc, r.attribGroup, kAttrGizmoState, &st);
        if (res == AttribTable::Result::Unresolved) st = 0xFFFFFFFF;
        else if (res == AttribTable::Result::NotFound) st = 0;
        if (res != AttribTable::Result::Unresolved) op = 0;
        if (op == 0 && attribs->Get(proc, r.attribGroup, kAttrGizmoOperated, &op) != AttribTable::Result::Found)
            op = 0;
    }
    if (state != nullptr) *state = st;
    if (operated != nullptr) *operated = op;
    return (st != 0xFFFFFFFF && st != 0) || (op != 0xFFFFFFFF && op != 0);
}

// Current and maximum life of a monster from its attribute group (floats stored as u32). False when the
// group is not located yet or the monster has no life attribute; the values are then left alone.
// *missingGroup receives the attribute group id when no known block holds it (the caller adds it to the
// next attribute block scan).
static bool MonsterHp(const Process& proc, const AcdTable* acds, const AttribTable* attribs, const RawActor& a,
                      float* cur, float* max, uint32_t* missingGroup = nullptr) {
    AcdItemRecord r;
    uint32_t c = 0, m = 0;
    if (acds == nullptr || attribs == nullptr || !a.hasAcd() || !acds->ReadItem(proc, a.acd, &r)) return false;
    const AttribTable::Result res = attribs->Get(proc, r.attribGroup, kAttrHitpointsCur, &c);
    if (res == AttribTable::Result::Unresolved && missingGroup != nullptr) *missingGroup = r.attribGroup;
    if (res != AttribTable::Result::Found) return false;
    if (attribs->Get(proc, r.attribGroup, kAttrHitpointsMaxTotal, &m) != AttribTable::Result::Found) return false;
    memcpy(cur, &c, sizeof(float));
    memcpy(max, &m, sizeof(float));
    return std::isfinite(*cur) && std::isfinite(*max) && *max > 0.f;
}

// Is this elite or boss only a copy of another monster? An Illusionist's illusions carry the Illusionist cast buff
// (HasIllusionMarker), a guardian's clones are actors with "_Clone" in their SNO name (TerrorDemon_Clone_A, ...).
// The answer never changes for an actor, so it is read once per ACD id; an unreadable attribute group is asked again.
static bool IsIllusion(const Process& proc, const AcdTable* acds, const AttribTable* attribs, const RawActor& a,
                       const SnoInfo& info) {
    if (info.name.find("_Clone") != std::string::npos) return true;
    if (acds == nullptr || attribs == nullptr || !a.hasAcd()) return false;
    static thread_local std::unordered_map<uint32_t, bool> known;
    if (const auto it = known.find(a.acd); it != known.end()) return it->second;
    AcdItemRecord r;
    std::vector<AttribEntry> entries;
    if (!acds->ReadItem(proc, a.acd, &r) || r.attribGroup == 0 ||
        attribs->Enumerate(proc, r.attribGroup, &entries) != AttribTable::Result::Found)
        return false;
    if (known.size() > 8192) known.clear();  // ACD ids are reused over a long session
    return known[a.acd] = HasIllusionMarker(entries);
}

static int FillActors(const Process& proc, const AcdTable* acds, const AttribTable* attribs,
                      const std::vector<RawActor>& raw, const SnoTable& sno,
                      uint32_t ownerAcd, uint32_t lastAcd, Vec2 hint, WorldSnapshot* snap, RawActor* player, bool* havePlayer,
                      std::vector<uint32_t>* hpMissingGroups = nullptr) {
    *havePlayer = false;
    std::vector<const RawActor*> players;
    int unresolvedCount = 0;
    snap->actorCount = 0;
    snap->health.actorsDropped = 0;
    // A Necromancer's corpses can lie around by the dozen: they come last, so that they never take a monster's place.
    std::vector<const RawActor*> order, corpses;
    order.reserve(raw.size());
    for (const RawActor& a : raw) {
        const SnoInfo* info = sno.Find(a.sno);
        (info != nullptr && IsNecromancerCorpse(info->name) ? corpses : order).push_back(&a);
    }
    order.insert(order.end(), corpses.begin(), corpses.end());
    for (const RawActor* actor : order) {
        const RawActor& a = *actor;
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        if (!ClassifyWithQuality(proc, acds, info, a, &kind, &quality, &unresolved)) continue;
        unresolvedCount += unresolved;
        if (kind == ActorKind::Player) players.push_back(&a);
        if (snap->actorCount >= kMaxActors) {
            if (snap->health.actorsDropped < 0xFFFF) ++snap->health.actorsDropped;  // a huge pack: say so instead of hiding it
            continue;
        }
        ActorSnapshot& s = snap->actors[snap->actorCount++];
        s.id = a.id;
        s.world = {a.x, a.z};
        s.height = a.y;
        s.heading = a.heading;
        s.kind = kind;
        strncpy_s(s.name, info->name.c_str(), _TRUNCATE);
        s.itemFlags = 0;
        s.currentHp = s.maxHp = 0.f;  // 0 = unknown (only elites and bosses are read)
        s.affixMask = 0;
        s.affixCount = 0;
        s.rarePrefix = s.rareSuffix = 0;
        if (kind == ActorKind::Champion || kind == ActorKind::Rare || kind == ActorKind::Boss) {
            uint32_t missing = 0;
            (void)MonsterHp(proc, acds, attribs, a, &s.currentHp, &s.maxHp, &missing);  // unreadable: stays unknown
            if (missing != 0 && hpMissingGroups != nullptr) hpMissingGroups->push_back(missing);
            if (IsIllusion(proc, acds, attribs, a, *info)) s.itemFlags |= kActorFlagIllusion;
            if (kind == ActorKind::Rare && acds != nullptr && a.hasAcd())
                (void)acds->ReadRareName(proc, a.acd, &s.rarePrefix, &s.rareSuffix);  // not found: no name part
            uint32_t affixes = 0;
            if (acds != nullptr && a.hasAcd() && acds->ReadAffixMask(proc, a.acd, &affixes)) {
                s.affixMask = affixes;
                s.affixCount = static_cast<uint8_t>(std::popcount(affixes));
            }
        }
        if ((kind == ActorKind::Pylon || kind == ActorKind::Shrine) && GizmoUsed(proc, acds, attribs, a))
            s.itemFlags = kActorFlagUsed;
    }
    if (const RawActor* local = PickLocalPlayer(players, ownerAcd, lastAcd, hint)) {
        *player = *local;
        *havePlayer = true;
    }
    return unresolvedCount;
}

// Equipped + backpack items from the ACD table: equipped by slot, then the
// backpack row by row. Stash items go to *stash (optional; not published as a
// list - they would not fit kMaxItems - but needed when one is hovered).
// *groupIds receives every item's attribute group id (for AttribTable discovery);
// returns how many items' attribute groups could not be located. *ownerAcd receives the character that holds them.
static int BuildInventory(const Process& proc, const AcdTable& acds, const AttribTable& attribs,
                          const SnoTable& sno, const ItemNameTable& names,
                          std::vector<ItemSnapshot>* out, std::vector<uint32_t>* groupIds,
                          std::vector<ItemSnapshot>* stash = nullptr,
                          std::unordered_set<uint32_t>* annIds = nullptr,
                          const std::unordered_set<uint32_t>* armoryIds = nullptr, uint32_t* ownerAcd = nullptr) {
    out->clear();
    groupIds->clear();
    if (stash != nullptr) stash->clear();
    if (annIds != nullptr) annIds->clear();
    int unresolved = 0;
    std::vector<AcdItemRecord> placed;
    acds.ReadPlaced(proc, &placed);
    if (ownerAcd != nullptr) *ownerAcd = InventoryOwner(placed);
    std::unordered_map<uint32_t, uint8_t> gemRank;  // parent item's ACD id -> rank of the legendary gem in it
    for (const AcdItemRecord& r : placed) {
        if (annIds != nullptr && r.annId != 0 && r.annId != 0xFFFFFFFFu) annIds->insert(r.annId);  // what the Armory refers to
        const SnoInfo* info = sno.Find(r.sno);
        if (r.location == kItemLocationSocket && info != nullptr && r.parentAcd != 0 && r.parentAcd != 0xFFFFFFFFu &&
            info->name.find("Unique_Gem") != std::string::npos) {
            groupIds->push_back(r.attribGroup);  // the rank is an attribute of the gem: its group must be located too
            uint32_t rank = 0;
            if (attribs.Get(proc, r.attribGroup, kAttrJewelRank, &rank) == AttribTable::Result::Found && rank > 0)
                gemRank[r.parentAcd] = static_cast<uint8_t>(std::min<uint32_t>(rank, 255));
        }
        const bool inStash = r.location == kItemLocationStash;
        if (info == nullptr || info->kind != "Item" || (r.location > 13 && !inStash)) continue;
        if (inStash && stash == nullptr) continue;
        ItemSnapshot it;
        groupIds->push_back(r.attribGroup);
        if (!DescribeItem(proc, attribs, names, *info, r, &it)) unresolved++;
        it.location = static_cast<uint8_t>(r.location);
        it.gridX = static_cast<uint8_t>(std::clamp(r.x, 0, 255));
        it.gridY = static_cast<uint8_t>(std::clamp(r.y, 0, 255));
        it.armory = armoryIds != nullptr && armoryIds->count(r.annId) ? 1 : 0;
        (inStash ? stash : out)->push_back(it);
    }
    if (!gemRank.empty()) {
        auto mark = [&gemRank](std::vector<ItemSnapshot>& list) {
            for (ItemSnapshot& it : list) {
                const auto g = gemRank.find(static_cast<uint32_t>(it.id));
                if (g != gemRank.end()) it.gemRank = g->second;
            }
        };
        mark(*out);
        if (stash != nullptr) mark(*stash);
    }
    std::sort(out->begin(), out->end(), [](const ItemSnapshot& a, const ItemSnapshot& b) {
        const int ka = a.location == kItemLocationBackpack ? 100 : a.location;  // equipped first
        const int kb = b.location == kItemLocationBackpack ? 100 : b.location;
        if (ka != kb) return ka < kb;
        if (a.gridY != b.gridY) return a.gridY < b.gridY;
        return a.gridX < b.gridX;
    });
    if (out->size() > static_cast<size_t>(kMaxItems)) out->resize(kMaxItems);
    return unresolved;
}

// items_gbid.tsv lives next to sno_actors.tsv (both copied next to the exe).
static void LoadItemNames(const std::filesystem::path& snoPath, ItemNameTable* names) {
    const std::filesystem::path path = snoPath.parent_path() / "items_gbid.tsv";
    if (names->Load(path))
        std::print("item names: {} items ({})\n", names->size(), Utf8(path));
    else
        std::print(stderr, "cannot load item names '{}' - showing internal names\n", Utf8(path));
}

static bool LoadSno(const std::filesystem::path& path, SnoTable* sno) {
    if (sno->Load(path)) {
        std::print("sno table: {} actors ({})\n", sno->size(), Utf8(path));
        return true;
    }
    std::print(stderr, "cannot load sno table '{}' (use --sno <path>)\n", Utf8(path));
    return false;
}

static void WriteActorDump(const Process& proc, const AcdTable* acds, const AttribTable* attribs,
                           const std::vector<RawActor>& raw, const SnoTable& sno, Vec2 player,
                           uint64_t base);

static int DumpActors(const Process& proc, const std::filesystem::path& snoPath) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    std::print("{} live actors\n", raw.size());
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, true);
    for (const RawActor& a : raw) {
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        if (!ClassifyWithQuality(proc, &acds, info, a, &kind, &quality, &unresolved)) continue;
        std::print("  [{:4}] {:<10} {:<45} pos=({:8.2f}, {:8.2f}, {:6.2f}){}\n", a.slot, ActorKindName(kind),
               info->name.c_str(), a.x, a.z, a.y, unresolved ? "  (acd not found)" : "");
    }
    // attribute blocks, found through the groups of the actors whose attributes the dump shows
    AttribTable attribs;
    std::vector<uint32_t> groups;
    for (const RawActor& a : raw) {
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        AcdItemRecord r;
        if (!ClassifyWithQuality(proc, &acds, info, a, &kind, &quality, &unresolved) || !a.hasAcd()) continue;
        const bool wanted = kind == ActorKind::Player || kind == ActorKind::Champion || kind == ActorKind::Rare ||
                            kind == ActorKind::Boss || kind == ActorKind::Pylon || kind == ActorKind::Shrine;
        if (wanted && acds.ReadItem(proc, a.acd, &r)) groups.push_back(r.attribGroup);
    }
    attribs.Discover(proc, groups, true);
    Vec2 player = {};
    WorldSnapshot snap;
    RawActor p;
    bool havePlayer = false;
    std::vector<AcdItemRecord> placed;
    acds.ReadPlaced(proc, &placed);
    const uint32_t owner = InventoryOwner(placed);
    FillActors(proc, &acds, &attribs, raw, sno, owner, kNoAcd, player, &snap, &p, &havePlayer);
    if (havePlayer) player = {p.x, p.z};
    std::print("local player: acd {:08X}, the items' owner is {:08X}\n", havePlayer ? p.acd : kNoAcd, owner);
    WriteActorDump(proc, &acds, &attribs, raw, sno, player, base);
    return 0;
}

// Research probe (--affixes): for every champion / rare / boss in view, scan its ACD record for the
// GBIDs of the known monster affixes (MonsterAffixes.h) and say at which offsets they sit. The affix
// list of a monster is not decoded yet; run this next to elites and read the offsets. The raw record of
// each elite is also written to dumps/acd_<id>.bin for offline comparison.
static int ProbeAffixes(const Process& proc, const std::filesystem::path& snoPath) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, false);
    std::filesystem::create_directories(ExeDir() / "dumps");
    int elites = 0, withAffixes = 0;
    for (const RawActor& a : raw) {
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        if (!ClassifyWithQuality(proc, &acds, info, a, &kind, &quality, &unresolved)) continue;
        if (kind != ActorKind::Champion && kind != ActorKind::Rare && kind != ActorKind::Boss) continue;
        ++elites;
        std::vector<uint8_t> rec(kAcdStride);
        if (!a.hasAcd() || !acds.ReadRaw(proc, a.acd, rec.data())) {
            std::print("{:<8} {:<40} acd {:08X}: record not found\n", ActorKindName(kind), info->name, a.acd);
            continue;
        }
        std::print("{:<8} {:<40} acd {:08X} quality {}\n", ActorKindName(kind), info->name, a.acd, quality);
        bool any = false;
        for (uint32_t off = 0; off + 4 <= kAcdStride; off += 4) {
            uint32_t w;
            memcpy(&w, rec.data() + off, 4);
            if (const MonsterAffixInfo* af = FindMonsterAffix(w)) {
                std::print("    +0x{:03X}  {} ({})\n", off, af->name, w);
                any = true;
            }
        }
        withAffixes += any;
        if (!any) std::print("    no known affix id in the record\n");
        const std::filesystem::path out = ExeDir() / "dumps" / std::format("acd_{:08X}.bin", a.acd);
        if (File f = OpenFile(out, L"wb")) fwrite(rec.data(), 1, rec.size(), f);
    }
    std::print("{} elites in view, {} with affix ids found in their ACD record\n", elites, withAffixes);
    if (elites == 0) std::print("stand near a champion pack or rare and run this again\n");
    return 0;
}

// Research probe (--player-attrs [--seconds N]): the player's attribute group, where buffs and cooldowns live
// (modifier = power SNO, see analysis/ENGINE_MINING.md). Writes the full group to dumps/player_attrs.tsv, then
// prints every entry that appears, disappears or changes while you play (click a pylon, use a skill, take a
// hit with cheat death). A value that equals "now" in game ticks is a start tick; one that is a few seconds
// of ticks (60 per second) ahead is an end tick / cooldown finish.
static int WatchPlayerAttribs(const Process& proc, const std::filesystem::path& snoPath, double seconds) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, false);
    uint32_t group = 0;
    for (const RawActor& a : raw) {
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        AcdItemRecord r;
        if (!ClassifyWithQuality(proc, &acds, info, a, &kind, &quality, &unresolved) || kind != ActorKind::Player ||
            !a.hasAcd() || !acds.ReadItem(proc, a.acd, &r))
            continue;
        std::print("player {} acd {:08X} attribute group {}\n", info->name, a.acd, r.attribGroup);
        group = r.attribGroup;
        break;
    }
    if (group == 0) {
        std::print(stderr, "the player's ACD / attribute group was not found\n");
        return 1;
    }
    AttribTable attribs;
    if (attribs.Discover(proc, {group}, true) == 0) {
        std::print(stderr, "no attribute block holds group {}\n", group);
        return 1;
    }

    using Key = std::pair<uint32_t, uint32_t>;  // index, modifier
    std::map<Key, uint32_t> prev;
    std::map<Key, int> changes;
    std::vector<AttribEntry> es;
    const ULONGLONG t0 = GetTickCount64();
    bool first = true;
    while (GetTickCount64() - t0 < static_cast<ULONGLONG>(seconds * 1000.0)) {
        if (attribs.Enumerate(proc, group, &es) != AttribTable::Result::Found) {
            std::print(stderr, "group {} not readable\n", group);
            return 1;
        }
        const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
        std::map<Key, uint32_t> cur;
        for (const AttribEntry& e : es) cur[{e.index, e.modifier}] = e.value;
        auto line = [&](const char* what, const Key& k, uint32_t was, uint32_t now) {
            float f;
            memcpy(&f, &now, 4);
            const int n = ++changes[k];
            if (n > 12) return;  // continuously changing values would flood the output
            std::print("t={:.2f} {:<7} idx {:4} mod {:7} {:>11} -> {:>11} (0x{:08X}, f {:.3f}){}\n", t, what, k.first,
                       k.second == kAttribNoModifier ? std::string("-") : std::to_string(k.second), was, now, now, f,
                       n == 12 ? "  [muted]" : "");
        };
        if (first) {
            PlayerSnapshot ps;
            ExtractPlayerStats(es, &ps);
            std::print("player: level {} paragon {} (+{} points) | life {:.0f} / {:.0f} | xp missing {} / paragon {}\n", ps.level,
                       ps.paragonLevel, ps.paragonPointsFree, ps.life, ps.lifeMax, ps.xpToNext, ps.paragonXpToNext);
            std::print("  resources {}: {:.0f}/{:.0f}, {}: {:.0f}/{:.0f} | move x{:.2f} attack x{:.2f} cdr {:.0f}% | armor {:.0f}\n",
                       ps.resourceType[0], ps.resource[0], ps.resourceMax[0], ps.resourceType[1], ps.resource[1],
                       ps.resourceMax[1], ps.moveSpeed, ps.attackSpeed, ps.cooldownReduction * 100.f, ps.armor);
            PowerNames names;
            (void)names.Load(snoPath.parent_path() / "sno_powers.tsv");
            std::vector<SkillSnapshot> sk;
            ExtractSkills(es, [&names](uint32_t power) {
                const std::string* c = names.Code(power);
                return c != nullptr && c->starts_with("Generic_");
            }, &sk);
            for (const SkillSnapshot& k : sk)
                std::print("  skill {:7} {:<36} {} rune {} cooldown {}..{}\n", k.sno, names.Readable(k.sno), k.passive ? "passive" : "active ",
                           k.rune, k.cooldownStartTick, k.cooldownEndTick);
            const std::filesystem::path out = ExeDir() / "dumps" / "player_attrs.tsv";
            std::filesystem::create_directories(out.parent_path());
            if (File f = OpenFile(out, L"wb")) {
                fprintf(f, "index\tmodifier\tvalue\thex\tfloat\n");
                for (const auto& [k, v] : cur) {
                    float fl;
                    memcpy(&fl, &v, 4);
                    fprintf(f, "%u\t%u\t%u\t%08X\t%g\n", k.first, k.second == kAttribNoModifier ? 0u : k.second, v, v, fl);
                }
            }
            std::print("{} attributes (dumped to {}); now watching for changes for {:.0f} s\n", cur.size(),
                       Utf8(out), seconds);
        } else {
            for (const auto& [k, v] : cur) {
                const auto it = prev.find(k);
                if (it == prev.end()) line("new", k, 0, v);
                else if (it->second != v) line("changed", k, it->second, v);
            }
            for (const auto& [k, v] : prev)
                if (!cur.count(k)) line("gone", k, v, 0);
        }
        first = false;
        prev = std::move(cur);
        Sleep(250);
    }
    return 0;
}

// Research probe (--nearby [--radius R] [--seconds N]): ground effects (the Oculus ring's circle, the Altar of Rites,
// pools monsters leave) are actors the minimap does not keep. This prints every actor within R world units of the
// player that ClassifyActor rejects, when it appears and when it goes, with its SNO kind, name and distance, and
// writes the same lines to dumps/nearby.txt. Stand in a circle, step out, drink a potion at the altar.
static int WatchNearby(const Process& proc, const std::filesystem::path& snoPath, double seconds, double radius) {
    RefreshGroundEffectNames(true);
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    const std::filesystem::path out = ExeDir() / "dumps" / "nearby.txt";
    std::filesystem::create_directories(out.parent_path());
    File file = OpenFile(out, L"wb");
    std::print("actors within {:.0f} units of the player, rejected by the minimap rules; watching for {:.0f} s ({})\n",
               radius, seconds, Utf8(out));

    std::set<std::pair<uint32_t, uint32_t>> seen;  // slot, sno
    std::vector<RawActor> raw;
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < static_cast<ULONGLONG>(seconds * 1000.0)) {
        raw.clear();
        if (list.Read(proc, &raw)) {
            const RawActor* player = nullptr;
            for (const RawActor& a : raw) {
                const SnoInfo* info = sno.Find(a.sno);
                if (info != nullptr && info->kind == "Player" && a.hasAcd()) {
                    player = &a;
                    break;
                }
            }
            if (player != nullptr) {
                const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
                std::set<std::pair<uint32_t, uint32_t>> now;
                for (const RawActor& a : raw) {
                    const SnoInfo* info = sno.Find(a.sno);
                    ActorKind kind;
                    if (info != nullptr && ClassifyActor(info->kind, info->name, a.hasAcd(), a.dead, &kind)) continue;
                    const double d = std::hypot(a.x - player->x, a.z - player->z);
                    if (d > radius) continue;
                    const auto key = std::make_pair(a.slot, a.sno);
                    now.insert(key);
                    if (seen.count(key)) continue;
                    const std::string line = std::format("t={:6.2f} new  [{:4}] {:<12} {:<50} sno={:<7} d={:6.1f} pos=({:.1f}, {:.1f}, {:.1f})" "\n",
                                                         t, a.slot, info != nullptr ? info->kind : "?",
                                                         info != nullptr ? info->name : "?", a.sno, d, a.x, a.z, a.y);
                    std::print("{}", line);
                    if (file) fputs(line.c_str(), file);
                }
                for (const auto& key : seen)
                    if (!now.count(key)) {
                        const SnoInfo* info = sno.Find(key.second);
                        const std::string line = std::format("t={:6.2f} gone [{:4}] {}" "\n", t, key.first,
                                                             info != nullptr ? info->name : "?");
                        std::print("{}", line);
                        if (file) fputs(line.c_str(), file);
                    }
                seen = std::move(now);
            }
        }
        Sleep(250);
    }
    return 0;
}

// Research probe (--nearby-attrs <text> [--radius R] [--seconds N]): the attributes of every actor within R world units whose
// name contains <text>, printed when it appears, again whenever one of them changes, and a line when it goes. Shows what
// tells one actor from another of the same name, e.g. a corpse that can still be used from one that is spent.
static int WatchNearbyAttribs(const Process& proc, const std::filesystem::path& snoPath, double seconds, double radius,
                              const std::string& text) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, false);
    AttribTable attribs;

    std::map<std::pair<uint32_t, uint32_t>, std::string> last;  // slot, acd -> what was printed for it
    ULONGLONG lastDiscover = 0;
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < static_cast<ULONGLONG>(seconds * 1000.0)) {
        raw.clear();
        const RawActor* player = nullptr;
        if (list.Read(proc, &raw)) {
            for (const RawActor& a : raw) {
                const SnoInfo* info = sno.Find(a.sno);
                if (info != nullptr && info->kind == "Player" && a.hasAcd()) {
                    player = &a;
                    break;
                }
            }
        }
        if (player != nullptr) {
            const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
            std::set<std::pair<uint32_t, uint32_t>> now;
            std::vector<uint32_t> missing;
            for (const RawActor& a : raw) {
                const SnoInfo* info = sno.Find(a.sno);
                if (info == nullptr || info->name.find(text) == std::string::npos) continue;
                const double d = std::hypot(a.x - player->x, a.z - player->z);
                if (d > radius) continue;
                const auto key = std::make_pair(a.slot, a.acd);
                now.insert(key);
                std::string line = std::format("{} acd={:08X} state={} dead={}", info->name, a.acd, a.state, a.dead ? 1 : 0);
                AcdItemRecord r;
                std::vector<AttribEntry> entries;
                if (!a.hasAcd() || !acds.ReadItem(proc, a.acd, &r) || r.attribGroup == 0) {
                    line += " (no attributes)";
                } else if (attribs.Enumerate(proc, r.attribGroup, &entries) == AttribTable::Result::Unresolved) {
                    missing.push_back(r.attribGroup);
                    line += " (attributes not found yet)";
                }
                std::sort(entries.begin(), entries.end(), [](const AttribEntry& x, const AttribEntry& y) {
                    return x.index != y.index ? x.index < y.index : x.modifier < y.modifier;
                });
                for (const AttribEntry& e : entries) {
                    if (e.modifier == kAttribNoModifier) line += std::format(" {}={:X}", e.index, e.value);
                    else line += std::format(" {}:{}={:X}", e.index, e.modifier, e.value);
                }
                std::string& before = last[key];
                if (before == line) continue;
                std::print("t={:6.2f} {} [{:4}] d={:5.1f} {}\n", t, before.empty() ? "new " : "now ", a.slot, d, line);
                before = std::move(line);
            }
            for (auto it = last.begin(); it != last.end();) {
                if (now.count(it->first)) {
                    ++it;
                    continue;
                }
                std::print("t={:6.2f} gone [{:4}] acd={:08X}\n", t, it->first.first, it->first.second);
                it = last.erase(it);
            }
            if (!missing.empty() && GetTickCount64() - lastDiscover > 3000) {
                attribs.Discover(proc, missing, false);
                lastDiscover = GetTickCount64();
            }
        }
        fflush(stdout);
        Sleep(100);
    }
    return 0;
}

// Research recorder (--elites-log [--radius R] [--seconds N] [--interval S] [--elites-all]): every S seconds (default 1)
// one row per monster within R world units of the player whose ACD quality is not "normal" (champions, rares, their
// minions, bosses; --elites-all: every monster), with ALL it has: the actor's position, its whole attribute group,
// and the raw ACD and actor records as hex ("=" when unchanged since that monster's previous row, to keep the file
// small). Written to dumps/elites_<time>.tsv. Meant for finding what tells illusions and other copies from the real
// monster: record a fight against an Illusionist, then compare the rows of the copies with the original offline
// (attribute names: analysis/attributes.tsv).
static int RecordElites(const Process& proc, const std::filesystem::path& snoPath, double seconds, double radius,
                        double interval, bool allMonsters) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, true)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, false);
    AttribTable attribs;

    SYSTEMTIME st;
    GetLocalTime(&st);
    const std::filesystem::path out = ExeDir() / "dumps" /
        std::format("elites_{:04}{:02}{:02}_{:02}{:02}{:02}.tsv", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::error_code ec;
    std::filesystem::create_directories(out.parent_path(), ec);
    File file = OpenFile(out, L"wb");
    if (!file) {
        std::print(stderr, "cannot write {}\n", Utf8(out));
        return 1;
    }
    fputs("# t\tslot\tacd\tsno\tname\tquality\tdead\tdist\tx\tz\ty\tgroup\thp\thp_max\tattrs (index[:modifier]=hex, floats are bits)\tacd_record_hex\tactor_record_hex\n", file);
    std::print("recording monsters with quality > normal within {:.0f} units, every {:.1f} s for {:.0f} s -> {}\n", radius,
               interval, seconds, Utf8(out));

    static const char kHex[] = "0123456789abcdef";
    auto hex = [](const std::vector<uint8_t>& v) {
        std::string s(v.size() * 2, '0');
        for (size_t i = 0; i < v.size(); ++i) {
            s[i * 2] = kHex[v[i] >> 4];
            s[i * 2 + 1] = kHex[v[i] & 15];
        }
        return s;
    };
    struct Last { std::string acd, actor; };
    std::unordered_map<uint32_t, Last> last;  // acd id -> the hex of its previous row
    ULONGLONG lastDiscover = 0;
    const ULONGLONG t0 = GetTickCount64();
    size_t rows = 0;
    while (GetTickCount64() - t0 < static_cast<ULONGLONG>(seconds * 1000.0)) {
        const ULONGLONG tickStart = GetTickCount64();
        raw.clear();
        if (list.Read(proc, &raw)) {
            const RawActor* player = nullptr;
            for (const RawActor& a : raw) {
                const SnoInfo* info = sno.Find(a.sno);
                if (info != nullptr && info->kind == "Player" && a.hasAcd()) {
                    player = &a;
                    break;
                }
            }
            if (player != nullptr) {
                struct Cand { const RawActor* a; const SnoInfo* info; uint32_t quality; double dist; AcdItemRecord rec; std::vector<AttribEntry> es; AttribTable::Result res; };
                std::vector<Cand> cands;
                for (const RawActor& a : raw) {
                    const SnoInfo* info = sno.Find(a.sno);
                    if (info == nullptr || info->kind != "Monster" || !a.hasAcd()) continue;
                    const double d = std::hypot(a.x - player->x, a.z - player->z);
                    if (d > radius) continue;
                    uint32_t q = 0xFFFFFFFF;
                    const bool haveQ = acds.Quality(proc, a.acd, &q);
                    if (haveQ && q == static_cast<uint32_t>(MonsterQuality::Normal) && !allMonsters) continue;
                    Cand c{&a, info, q, d, {}, {}, AttribTable::Result::Unresolved};
                    if (acds.ReadItem(proc, a.acd, &c.rec) && c.rec.attribGroup != 0)
                        c.res = attribs.Enumerate(proc, c.rec.attribGroup, &c.es);
                    cands.push_back(std::move(c));
                }
                // groups no known attribute block holds yet: one scan for all of them (a few seconds, rarely)
                std::vector<uint32_t> missing;
                for (const Cand& c : cands)
                    if (c.res == AttribTable::Result::Unresolved && c.rec.attribGroup != 0) missing.push_back(c.rec.attribGroup);
                if (!missing.empty() && GetTickCount64() - lastDiscover > 3000) {
                    attribs.Discover(proc, missing, false);
                    lastDiscover = GetTickCount64();
                    for (Cand& c : cands)
                        if (c.res == AttribTable::Result::Unresolved && c.rec.attribGroup != 0)
                            c.res = attribs.Enumerate(proc, c.rec.attribGroup, &c.es);
                }
                const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
                std::unordered_set<uint32_t> present;
                for (Cand& c : cands) {
                    present.insert(c.a->acd);
                    std::sort(c.es.begin(), c.es.end(), [](const AttribEntry& l, const AttribEntry& r) {
                        return l.index != r.index ? l.index < r.index : l.modifier < r.modifier;
                    });
                    std::string attrs;
                    float hp = 0.f, hpMax = 0.f;
                    for (const AttribEntry& e : c.es) {
                        if (!attrs.empty()) attrs += ' ';
                        if (e.modifier == kAttribNoModifier) attrs += std::format("{}={:X}", e.index, e.value);
                        else attrs += std::format("{}:{}={:X}", e.index, e.modifier, e.value);
                        if (e.modifier == kAttribNoModifier) {
                            if (e.index == kAttrHitpointsCur) memcpy(&hp, &e.value, 4);
                            else if (e.index == kAttrHitpointsMaxTotal) memcpy(&hpMax, &e.value, 4);
                        }
                    }
                    std::vector<uint8_t> acdRec(kAcdStride), actorRec(kActorStride);
                    std::string acdHex = acds.ReadRaw(proc, c.a->acd, acdRec.data()) ? hex(acdRec) : "?";
                    std::string actorHex =
                        proc.Read(base + static_cast<uint64_t>(c.a->slot) * kActorStride, actorRec.data(), actorRec.size()) ? hex(actorRec) : "?";
                    Last& l = last[c.a->acd];
                    const bool sameAcd = acdHex == l.acd, sameActor = actorHex == l.actor;
                    std::string line = std::format("{:.2f}\t{}\t{:08X}\t{}\t{}\t{}\t{}\t{:.1f}\t{:.2f}\t{:.2f}\t{:.2f}\t{}\t{:.0f}\t{:.0f}\t{}\t{}\t{}\n",
                                                   t, c.a->slot, c.a->acd, c.a->sno, c.info->name,
                                                   c.quality == 0xFFFFFFFF ? -1 : static_cast<int>(c.quality), c.a->dead ? 1 : 0,
                                                   c.dist, c.a->x, c.a->z, c.a->y, c.rec.attribGroup, hp, hpMax, attrs,
                                                   sameAcd ? "=" : acdHex, sameActor ? "=" : actorHex);
                    fputs(line.c_str(), file);
                    l.acd = std::move(acdHex);
                    l.actor = std::move(actorHex);
                    ++rows;
                }
                for (auto it = last.begin(); it != last.end();) it = present.count(it->first) ? std::next(it) : last.erase(it);
                fflush(file);
                std::print("t={:7.1f} s  {} monsters in range, {} rows so far\n", t, cands.size(), rows);
            }
        }
        const ULONGLONG took = GetTickCount64() - tickStart;
        const auto wait = static_cast<ULONGLONG>(interval * 1000.0);
        if (took < wait) Sleep(static_cast<DWORD>(wait - took));
    }
    std::print("done: {} rows in {}\n", rows, Utf8(out));
    return 0;
}

// Why an actor is not on the minimap (mirrors ClassifyActor's rules).
static const char* HiddenReason(const SnoInfo* info, const RawActor& a) {
    if (info == nullptr) return "unknown-sno";
    ActorKind kind;
    // "dead" only if the actor would be drawn when alive (allies/effects are "ignored")
    if (info->kind == "Monster" && a.dead &&
        ClassifyActor(info->kind, info->name, a.hasAcd(), false, &kind))
        return "dead";
    if (info->kind == "Item" && !a.hasAcd()) return "no-acd";
    return "ignored";
}

// Debug dump (F10 while publishing): every live actor, drawn or not, with the
// raw fields the classification looks at plus the whole record as hex (for
// diffing two dumps field by field). One .tsv per press in <exe dir>\dumps.
static void WriteActorDump(const Process& proc, const AcdTable* acds, const AttribTable* attribs,
                           const std::vector<RawActor>& raw, const SnoTable& sno, Vec2 player,
                           uint64_t base) {
    const std::filesystem::path dir = ExeDir() / "dumps";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[64];
    snprintf(name, sizeof(name), "\\actors_%04u%02u%02u_%02u%02u%02u.tsv", t.wYear, t.wMonth,
             t.wDay, t.wHour, t.wMinute, t.wSecond);
    const std::filesystem::path path = dir / (name + 1);  // name starts with a backslash
    File f = OpenFile(path, L"w");
    if (f == nullptr) {
        std::print(stderr, "cannot write dump {}\n", Utf8(path));
        return;
    }
    int shown = 0;
    std::print(f, "# player {:.2f} {:.2f} | actor array 0x{:X} | {} live actors\n", player.x, player.y,
            static_cast<unsigned long long>(base), raw.size());
    std::print(f, "slot\tdrawn\tstatus\tsno\tsno_kind\tname\tacd\ttag90\tstate\tquality\tx\tz\ty\tdist\traw\n");
    std::vector<uint8_t> rec(kActorStride);
    std::string hex(kActorStride * 2, '0');
    std::vector<std::pair<float, const RawActor*>> order;
    for (const RawActor& a : raw)
        order.push_back({std::hypot(a.x - player.x, a.z - player.y), &a});
    std::sort(order.begin(), order.end(),
              [](const auto& l, const auto& r) { return l.first < r.first; });
    for (const auto& [dist, ap] : order) {
        const RawActor& a = *ap;
        const SnoInfo* info = sno.Find(a.sno);
        ActorKind kind;
        uint32_t quality;
        bool unresolved;
        const bool drawn = ClassifyWithQuality(proc, acds, info, a, &kind, &quality, &unresolved);
        char qtext[16];
        if (quality == 0xFFFFFFFF) snprintf(qtext, sizeof(qtext), "%s", unresolved ? "?" : "-");
        else snprintf(qtext, sizeof(qtext), "%u", quality);
        char gtext[32] = "-";  // pylons/shrines: Gizmo_State/Has_Been_Operated
        if (drawn && (kind == ActorKind::Pylon || kind == ActorKind::Shrine)) {
            uint32_t st, op;
            const bool used = GizmoUsed(proc, acds, attribs, a, &st, &op);
            snprintf(gtext, sizeof(gtext), "%d/%d%s", static_cast<int>(st), static_cast<int>(op), used ? " used" : "");
        }
        shown += drawn;
        if (drawn && (kind == ActorKind::Champion || kind == ActorKind::Rare || kind == ActorKind::Boss)) {
            // elites and bosses: Hitpoints_Cur / Hitpoints_Max_Total go into the gizmo column
            float cur = 0.f, max = 0.f;
            if (MonsterHp(proc, acds, attribs, a, &cur, &max)) snprintf(gtext, sizeof(gtext), "hp %.0f/%.0f", cur, max);
            else snprintf(gtext, sizeof(gtext), "hp ?");
        }
        static const char kHex[] = "0123456789abcdef";
        if (proc.Read(base + static_cast<uint64_t>(a.slot) * kActorStride, rec.data(), rec.size())) {
            for (size_t i = 0; i < rec.size(); ++i) {
                hex[2 * i] = kHex[rec[i] >> 4];
                hex[2 * i + 1] = kHex[rec[i] & 15];
            }
        } else {
            hex.assign(kActorStride * 2, '?');
        }
        std::print(f, "{}\t{}\t{}\t{}\t{}\t{}\t{:08X}\t{:08X}\t{}\t{}\t{}\t{:.2f}\t{:.2f}\t{:.2f}\t{:.1f}\t{}\n", a.slot,
                drawn ? ActorKindName(kind) : "-", drawn ? "shown" : HiddenReason(info, a), a.sno,
                info ? info->kind.c_str() : "?", info ? info->name.c_str() : "?", a.acd, a.tag90,
                a.state, qtext, gtext, a.x, a.z, a.y, dist, hex.c_str());
    }
    std::print("dump: {} ({} actors, {} drawn)\n", Utf8(path), raw.size(), shown);
}

// Game UI controls the overlay needs; indices below. Equipment slots are listed
// in item-location order 1..13 (TurboHUD's mapping: 3 = armRight = off hand).
enum GameUi : size_t {
    kUiTooltip = 0,
    kUiBackpack,
    kUiStashPanel,
    kUiStashGrid,
    kUiSlot1,                      // location 1 .. 13
    kUiTab1 = kUiSlot1 + 13,       // stash tabs of the selected page (5)
    kUiPage1 = kUiTab1 + 5,        // stash pages (4)
    kUiBigMap = kUiPage1 + 4,      // TAB map dialog (visible = open)
    kUiBigMapLocal,                // its local map: pan offsets at +3216/+3220
    kUiSalvageDialog,              // blacksmith salvage tab (visible = open)
    kUiSalvageAnvil,               // its anvil button (two candidates: the visible one wins)
    kUiSalvageAnvilAlt,
    kUiConfirm,                    // generic "are you sure?" prompt
    kUiConfirmOk,
    kUiRiftGrBar,                  // greater rift progress bar and its sliding marker
    kUiRiftGrMarker,
    kUiRiftBar,                    // same for the other rift types (challenge container)
    kUiRiftMarker,
    kUiSalvageMagic,               // salvage tab: "salvage all blue" / "salvage all yellow"
    kUiSalvageRare,
    kUiRiftTimerBar,               // greater rift timer bar and its sliding marker
    kUiRiftTimerMarker,
    kUiRiftNormalBar,              // the normal rift's progress bar (rift_container)
    kUiMinimap,                    // the game's minimap: the square its icons are placed in
    kUiInventoryBkgrnd,            // the inventory's background: visible whenever the inventory is shown
    kUiCubeDialog,                 // Kanai's Cube (visible = open) and its transmute button
    kUiCubeTransmute,
    kUiCubeRecipes,                // the recipe pages dialog: fill button, page arrows, page number
    kUiCubeFill,
    kUiCubeNext,
    kUiCubePrev,
    kUiCubePageNumber,
    kUiCount,
};

static std::vector<std::string> GameUiPaths() {
    std::vector<std::string> p = {
        "Root.TopLayer.tooltip_dialog_background.tooltip_2",
        "Root.NormalLayer.inventory_dialog_mainPage.inventory_button_backpack",
        "Root.NormalLayer.stash_dialog_mainPage.panel",
        "Root.NormalLayer.stash_dialog_mainPage.button_stash",
    };
    for (const char* s : {"head", "torso", "armRight", "armLeft", "hands", "waist", "feet", "shoulders",
                          "legs", "bracers", "fingerRight", "fingerLeft", "neck"})
        p.push_back(std::string("Root.NormalLayer.inventory_dialog_mainPage.inventory_button_") + s);
    for (int t = 1; t <= 5; ++t) p.push_back(std::format("Root.NormalLayer.stash_dialog_mainPage.tab_{}", t));
    for (int pg = 1; pg <= 4; ++pg)
        p.push_back(std::format("Root.NormalLayer.stash_dialog_mainPage.TabPageButtons.stash_pages.page_{}", pg));
    p.push_back("Root.NormalLayer.map_dialog_mainPage");
    p.push_back("Root.NormalLayer.map_dialog_mainPage.localmap");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.salvage_dialog");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.salvage_dialog.salvage_all_wrapper.salvage_button");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.salvage_dialog.salvage_button");
    p.push_back("Root.TopLayer.confirmation");
    p.push_back("Root.TopLayer.confirmation.subdlg.stack.wrap.button_ok");
    const std::string rift = "Root.NormalLayer.eventtext_bkgrnd.eventtext_region.stackpanel.rift_wrapper.";
    p.push_back(rift + "greater_rift_container.rift_progress_bar");
    p.push_back(rift + "greater_rift_container.rift_progress_marker");
    p.push_back(rift + "challenge_rift_container.rift_progress_bar");
    p.push_back(rift + "challenge_rift_container.rift_progress_marker");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.salvage_dialog.salvage_all_wrapper.salvage_magic_button");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.salvage_dialog.salvage_all_wrapper.salvage_rare_button");
    p.push_back(rift + "greater_rift_container.rift_timer_progress_bar");
    p.push_back(rift + "greater_rift_container.rift_timer_marker");
    p.push_back(rift + "rift_container.rift_progress_bar");
    p.push_back("Root.NormalLayer.minimap_dialog_backgroundScreen.minimap_dialog_pve.minimap_pve_arrow_region");
    p.push_back("Root.NormalLayer.inventory_dialog_mainPage.inventory_bkgrnd");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.transmute_dialog");
    p.push_back("Root.NormalLayer.vendor_dialog_mainPage.transmute_dialog.LayoutRoot.transmute_button");
    p.push_back("Root.NormalLayer.Kanais_Recipes_main.LayoutRoot");
    p.push_back("Root.NormalLayer.Kanais_Recipes_main.LayoutRoot.button_fill_currencies");
    p.push_back("Root.NormalLayer.Kanais_Recipes_main.LayoutRoot.PageControls.page_next");
    p.push_back("Root.NormalLayer.Kanais_Recipes_main.LayoutRoot.PageControls.page_previous");
    p.push_back("Root.NormalLayer.Kanais_Recipes_main.LayoutRoot.PageControls.page_number");
    return p;
}

// Inventory/stash geometry and state for the overlay's item badges. Selected
// stash page: visible with anim state 14; selected tab: visible with anim % 3 == 1.
static void ReadGameUi(const Process& proc, const UiControls& ui, UiLayout* out) {
    *out = UiLayout();
    out->bigMapOpen = ui.Read(proc, kUiBigMap).visible;
    if (out->bigMapOpen) {
        float pan[2] = {};
        if (ui.ReadFloats(proc, kUiBigMapLocal, 3216, pan, 2)) out->bigMapPan = {pan[0], pan[1]};
    }
    // Rift progress. The progress bar control keeps the progress as a 0..1 float at +0xA60 (measured
    // in a normal and a greater rift; in the greater one it equals the sliding marker's position along
    // the bar). Greater rifts also cross-check with the marker. Whichever bar is visible wins.
    struct RiftBar { size_t bar, marker; int kind; };  // marker == npos: none; kind 2 = greater rift
    static const RiftBar kRiftBars[] = {{kUiRiftGrBar, kUiRiftGrMarker, 2},
                                        {kUiRiftNormalBar, std::string::npos, 1},
                                        {kUiRiftBar, kUiRiftMarker, 1}};
    for (const RiftBar& rb : kRiftBars) {
        const UiControlState bar = ui.Read(proc, rb.bar);
        if (!bar.visible) continue;
        float p = -1.0f, v = 0.0f;
        if (ui.ReadFloats(proc, rb.bar, 0xA60, &v, 1) && v >= 0.0f && v <= 1.0001f) p = std::min(v, 1.0f);
        if (rb.marker != std::string::npos) {
            const UiControlState marker = ui.Read(proc, rb.marker);
            if (marker.found) p = std::max(p, RiftProgressFromRects(bar.rect.x0, bar.rect.x1, marker.rect.x0));
        }
        if (p < 0.0f) continue;
        out->riftOpen = static_cast<uint8_t>(rb.kind);
        out->riftProgress = p;
        if (rb.kind == 2) {
            const UiControlState timerBar = ui.Read(proc, kUiRiftTimerBar), timerMarker = ui.Read(proc, kUiRiftTimerMarker);
            if (timerBar.found && timerMarker.found)
                out->riftTimerFraction = RiftTimerFractionFromRects(timerBar.rect.x0, timerBar.rect.x1, timerMarker.rect.x0);
        }
        break;
    }
    {
        const UiControlState mm = ui.Read(proc, kUiMinimap);  // laid out and shown
        out->minimapOpen = mm.visible && mm.rect.x1 - mm.rect.x0 > 20.0f && mm.rect.y1 - mm.rect.y0 > 20.0f;
        if (out->minimapOpen) out->minimapRect = mm.rect;
    }
    out->salvageOpen = ui.Read(proc, kUiSalvageDialog).visible;
    if (out->salvageOpen) {
        const UiControlState anvil = ui.Read(proc, kUiSalvageAnvil), alt = ui.Read(proc, kUiSalvageAnvilAlt);
        out->salvageButton = (anvil.visible || !alt.visible) ? anvil.rect : alt.rect;
        const UiControlState magic = ui.Read(proc, kUiSalvageMagic), rare = ui.Read(proc, kUiSalvageRare);
        if (magic.visible) out->salvageMagicButton = magic.rect;
        if (rare.visible) out->salvageRareButton = rare.rect;
        const UiControlState confirm = ui.Read(proc, kUiConfirm);
        out->confirmOpen = confirm.visible;
        if (out->confirmOpen) out->confirmOk = ui.Read(proc, kUiConfirmOk).rect;
    }
    // Kanai's Cube: the dialog and its recipe pages. The page shown is told by 8 bytes of the page number control
    // (measured; the text itself is not readable), see analysis/ENGINE_MINING.md.
    out->cubeOpen = ui.Read(proc, kUiCubeDialog).visible;
    if (out->cubeOpen) {
        out->cubeTransmuteButton = ui.Read(proc, kUiCubeTransmute).rect;
        out->cubeRecipesOpen = ui.Read(proc, kUiCubeRecipes).visible;
        if (out->cubeRecipesOpen) {
            out->cubeFillButton = ui.Read(proc, kUiCubeFill).rect;
            out->cubePageNext = ui.Read(proc, kUiCubeNext).rect;
            out->cubePagePrev = ui.Read(proc, kUiCubePrev).rect;
            uint32_t sig[2] = {};
            static_assert(sizeof(float) == sizeof(uint32_t));
            float raw[2] = {};
            if (ui.ReadFloats(proc, kUiCubePageNumber, 0xAA0, raw, 2)) std::memcpy(sig, raw, sizeof(sig));
            out->cubePageSig[0] = sig[0];
            out->cubePageSig[1] = sig[1];
        }
    }
    const UiControlState backpack = ui.Read(proc, kUiBackpack);
    // The backpack control's own visible flag was seen staying clear while the inventory was open (mid-session), so
    // the dialog's background counts too.
    out->inventoryOpen = backpack.visible || ui.Read(proc, kUiInventoryBkgrnd).visible;
    out->backpack = backpack.rect;
    if (out->inventoryOpen)
        for (int s = 1; s < kEquipSlots; ++s) out->slots[s] = ui.Read(proc, kUiSlot1 + s - 1).rect;
    const UiControlState grid = ui.Read(proc, kUiStashGrid);
    out->stashOpen = ui.Read(proc, kUiStashPanel).visible && grid.found;
    out->stash = grid.rect;
    if (!out->stashOpen) return;
    int page = 0, tab = -1;
    for (int pg = 0; pg < 4; ++pg) {
        const UiControlState s = ui.Read(proc, kUiPage1 + pg);
        if (s.found) out->stashPageRect[pg] = s.rect;
        if (s.visible) out->stashPageMask |= static_cast<uint8_t>(1u << pg);
        if (s.visible && s.animState == 14) page = pg;
    }
    for (int t = 0; t < 5; ++t) {
        const UiControlState s = ui.Read(proc, kUiTab1 + t);
        if (s.found) out->stashTabRect[t] = s.rect;
        if (s.visible) out->stashTabMask |= static_cast<uint8_t>(1u << t);
        if (s.visible && s.animState % 3 == 1) tab = t;
    }
    out->stashPage = static_cast<int8_t>(page);
    out->stashTab = static_cast<int8_t>(tab < 0 ? -1 : page * 5 + tab);
}

// Scene shapes the game has loaded but scene_cells.bin lacks (a game patch brings new tiles) are read from the game itself
// (NavAssetScan). What is learned goes to scene_cells_learned.bin next to the exes: the overlay merges it, and the next
// session starts with it.
static std::filesystem::path LearnedCellsPath() { return ExeSiblingPath("scene_cells_learned.bin"); }

static int LearnSceneShapes(const Process& proc, NavAssetScan* nav, SceneCells* cells) {
    const int added = nav->Finish(proc, cells, true);
    if (added > 0 && !cells->SaveLearned(LearnedCellsPath())) std::print(stderr, "warning: cannot write scene_cells_learned.bin\n");
    return added;
}

// Background block re-discovery (one full memory pass each, ~2-3 s): ACD blocks
// when `snapshot` is set, attribute-group blocks when `groupIds` is set.
struct AcdScanJob {
    const Process* proc;
    AcdTable* acds;
    AttribTable* attribs;
    const std::unordered_set<uint32_t>* snoIds;
    SceneTable* scenes;
    SceneCells* sceneCells;  // also learns scenes the shipped table lacks (LearnSceneShapes)
    std::vector<RawActor> snapshot;
    std::vector<uint32_t> groupIds;
    bool scanScenes = false;
    bool scanUi = false;       // fill UI controls that are still missing
    Vec2 player;  // scene scans: keeps the block of the scene the player stands in
    const ActorList* actors = nullptr;  // cache refresh after a complete UI scan
    UiControls* ui = nullptr;
    std::filesystem::path cachePath;
    std::atomic<bool> busy;
};

static void SaveBasesCache(const Process& proc, const ActorList& actors, const AcdTable& acds,
                           const AttribTable& attribs, const SceneTable& scenes, const UiControls& ui,
                           const std::filesystem::path& path) {
    BasesCache cache;
    cache.pid = proc.pid();
    cache.created = proc.creationTime();
    cache.actorBase = actors.base();
    cache.acd = acds.GetBases();
    cache.attrib = attribs.GetBases();
    cache.scene = scenes.GetBases();
    cache.ui = ui.GetControls();
    if (!cache.Save(path)) std::print(stderr, "warning: cannot write the bases cache {}\n", Utf8(path));
}

static DWORD WINAPI AcdScanThread(LPVOID param) {
    auto* job = static_cast<AcdScanJob*>(param);
    // One shared sweep instead of three (same end state as the former loop of
    // full-memory Discover calls).
    AcdBlockScan acd(job->snapshot, job->snoIds);
    AttribBlockScan attrib(job->groupIds);
    SceneBlockScan scene(*job->sceneCells, nullptr, &job->player);
    NavAssetScan nav(*job->sceneCells);
    UiPathScan ui(job->ui->paths());
    std::vector<ChunkMatcher*> matchers;
    if (!job->snapshot.empty()) matchers.push_back(&acd);
    if (!job->groupIds.empty()) matchers.push_back(&attrib);
    if (job->scanScenes) {
        matchers.push_back(&scene);
        matchers.push_back(&nav);
    }
    if (job->scanUi) matchers.push_back(&ui);
    SharedSweep(*job->proc, matchers);
    if (!job->snapshot.empty()) acd.Finish(job->acds, false);
    if (!job->groupIds.empty()) attrib.Finish(job->attribs, true);
    if (job->scanScenes) {
        if (LearnSceneShapes(*job->proc, &nav, job->sceneCells) > 0) {
            // records of the new scenes were skipped by this pass (their SNO was unknown): look again
            SceneBlockScan again(*job->sceneCells, nullptr, &job->player);
            SharedSweep(*job->proc, {&again});
            again.Finish(job->scenes, true);
        } else {
            scene.Finish(job->scenes, true);
        }
    }
    if (job->scanUi) {
        ui.Finish(*job->proc, job->ui, false);
        std::print("ui controls: {} still missing\n", job->ui->MissingCount());
        // once every control is resolved, refresh the cache so restarts start complete
        if (job->ui->MissingCount() == 0 && !job->cachePath.empty())
            SaveBasesCache(*job->proc, *job->actors, *job->acds, *job->attribs, *job->scenes, *job->ui,
                           job->cachePath);
    }
    job->busy = false;
    return 0;
}

// Looks for the actor array again (a full memory pass, ~2 s) off the publish loop.
struct ActorScanJob {
    const Process* proc;
    uint64_t base;
    bool found;
    bool pending;  // a scan was started and its result not looked at yet (publish loop only)
    std::atomic<bool> busy;
};

static DWORD WINAPI ActorScanThread(LPVOID param) {
    auto* job = static_cast<ActorScanJob*>(param);
    int votes = 0;
    job->found = ActorList::FindBase(*job->proc, &job->base, &votes, true);
    job->busy = false;
    return 0;
}

// Looks for the wallet table (a full memory pass, ~3 s) off the publish loop.
struct WalletScanJob {
    const Process* proc;
    WalletTable* table;
    std::atomic<bool> busy;
};

static DWORD WINAPI WalletScanThread(LPVOID param) {
    auto* job = static_cast<WalletScanJob*>(param);
    const int found = job->table->Discover(*job->proc);
    std::print("wallet table: {} found\n", found);
    job->busy = false;
    return 0;
}

// Looks for Kanai's Cube data (a full memory pass, ~6 s) off the publish loop.
struct CubeScanJob {
    const Process* proc;
    CubeTable* table;
    const std::unordered_set<uint32_t>* legendary;
    std::atomic<bool> busy;
};

static DWORD WINAPI CubeScanThread(LPVOID param) {
    auto* job = static_cast<CubeScanJob*>(param);
    const int found = job->table->Discover(*job->proc, *job->legendary);
    std::print("kanai cube: {} list(s) found\n", found);
    job->busy = false;
    return 0;
}

// Looks for the Armory loadout tables (a full memory pass, ~6 s) off the publish loop.
struct ArmoryScanJob {
    const Process* proc;
    ArmoryTable* table;
    std::unordered_set<uint32_t> known;  // AnnIds of our items; set by the loop only while !busy
    std::atomic<bool> busy;
};

static DWORD WINAPI ArmoryScanThread(LPVOID param) {
    auto* job = static_cast<ArmoryScanJob*>(param);
    const int found = job->table->Discover(*job->proc, job->known);
    if (found < 0) std::print("armory loadouts: {} runs matched the shape, too many to be loadouts - ignored\n", -found);
    else std::print("armory loadouts: {} table(s) found\n", found);
    job->busy = false;
    return 0;
}

// First-startup discovery, off the publish loop: dots appear after the actor
// sweep while ACD blocks, attribute blocks and scenes are still being found.
// Finishes by saving the base cache for instant restarts against this process.
struct StartupScanJob {
    const Process* proc;
    const ActorList* actors;
    AcdTable* acds;
    AttribTable* attribs;
    SceneTable* scenes;
    SceneCells* sceneCells;  // also learns scenes the shipped table lacks (LearnSceneShapes)
    const std::unordered_set<uint32_t>* snoIds;
    const SnoTable* sno;
    const ItemNameTable* itemNames;
    const UiControls* ui;
    std::filesystem::path cachePath;
    uint32_t pid = 0;
    uint64_t created = 0;
    std::atomic<bool> busy;
};

static DWORD WINAPI StartupScanThread(LPVOID param) {
    auto* job = static_cast<StartupScanJob*>(param);
    std::vector<RawActor> raw;
    if (job->actors->valid() && job->actors->Read(*job->proc, &raw)) {
        AcdBlockScan acd(raw, job->snoIds);
        SharedSweep(*job->proc, {&acd});
        acd.Finish(job->acds, true);
    }
    // attribute group ids come from the inventory, which needs the ACD bases
    std::vector<ItemSnapshot> inventory, stash;
    std::vector<uint32_t> groups;
    if (job->acds->baseCount() > 0)
        BuildInventory(*job->proc, *job->acds, *job->attribs, *job->sno, *job->itemNames, &inventory,
                       &groups, &stash);
    {
        AttribBlockScan attrib(groups);
        SceneBlockScan scene(*job->sceneCells, nullptr, nullptr);
        NavAssetScan nav(*job->sceneCells);
        std::vector<ChunkMatcher*> matchers;
        if (attrib.enabled()) matchers.push_back(&attrib);
        matchers.push_back(&scene);
        matchers.push_back(&nav);
        SharedSweep(*job->proc, matchers);
        if (attrib.enabled()) attrib.Finish(job->attribs, true);
        if (LearnSceneShapes(*job->proc, &nav, job->sceneCells) > 0) {
            SceneBlockScan again(*job->sceneCells, nullptr, nullptr);
            SharedSweep(*job->proc, {&again});
            again.Finish(job->scenes, true);
        } else {
            scene.Finish(job->scenes, true);
        }
    }
    BasesCache cache;
    cache.pid = job->pid;
    cache.created = job->created;
    cache.actorBase = job->actors->base();
    cache.acd = job->acds->GetBases();
    cache.attrib = job->attribs->GetBases();
    cache.scene = job->scenes->GetBases();
    cache.ui = job->ui->GetControls();
    if (!cache.Save(job->cachePath)) std::print(stderr, "warning: cannot write the bases cache {}\n", Utf8(job->cachePath));
    std::print("startup discovery done - bases cached\n");
    job->busy = false;
    return 0;
}

// A stable id for the kind of place the player is in. The game's world ids are per instance (every
// rift and bounty zone gets a new one) and the world SNO has not been found in memory, so use what
// is constant per place: the lowest SNO among the scenes of the current world (a town always loads the
// same scene tiles). 0 = unknown. Stored in WorldSnapshot::worldSnoId.
static uint32_t AreaKey(const std::vector<SceneSnapshot>& scenes) {
    uint32_t key = 0;
    for (const SceneSnapshot& s : scenes)
        if (s.sno != 0 && (key == 0 || s.sno < key)) key = s.sno;
    return key;
}

// Live loop: actor list when available (all dots + player), else the
// standing-cluster player tracker (player only). F10 writes a debug dump.
static double g_publishHz = 60.0;  // --hz

static int RunPublish(const Process& proc, double seconds, const std::filesystem::path& snoPath) {
    RefreshGroundEffectNames(true);
    SnoTable sno;
    const bool haveSno = LoadSno(snoPath, &sno);
    ActorList actors;
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    ItemNameTable itemNames;
    LoadItemNames(snoPath, &itemNames);
    UiControls gameUi(GameUiPaths());
    AcdTable acds;
    AttribTable attribs;
    SceneTable sceneTable;

    // Startup fast paths: a cached result for this exact game process, else ONE
    // shared sweep for the actor array + UI controls so the dots appear after a
    // single pass; ACD/attribute/scene discovery then runs in the background.
    const std::filesystem::path cachePath = ExeSiblingPath("d3hud_bases.ini");
    const uint64_t created = proc.creationTime();
    bool fromCache = false;
    BasesCache cache;
    cache.pid = proc.pid();
    cache.created = created;
    if (cache.Load(cachePath) && ValidateActorBase(proc, cache.actorBase)) {
        auto keepReadable = [&](const std::vector<uint64_t>& in) {
            std::vector<uint64_t> out;
            uint32_t probe = 0;
            for (uint64_t b : in)
                if (proc.Read(b, &probe, 4)) out.push_back(b);
            return out;
        };
        gameUi.SetControls(cache.ui);
        bool uiOk = cache.ui.size() == gameUi.size();
        for (size_t i = 0; uiOk && i < gameUi.size(); ++i)
            if (cache.ui[i] != 0 && !gameUi.ValidateControl(proc, i)) uiOk = false;
        if (uiOk) {
            actors.setBase(cache.actorBase);
            acds.SetBases(keepReadable(cache.acd));
            attribs.SetBases(keepReadable(cache.attrib));
            sceneTable.SetBases(keepReadable(cache.scene));
            fromCache = true;
            std::print("bases restored from cache (same game process)\n");
        } else {
            gameUi.SetControls(std::vector<uint64_t>(gameUi.size(), 0));
        }
    }
    if (!fromCache) {
        const ULONGLONG tSweep = GetTickCount64();
        ActorBaseScan actorScan;
        UiPathScan uiScan(gameUi.paths());
        SharedSweep(proc, {&actorScan, &uiScan});
        uint64_t base = 0;
        int votes = 0;
        if (haveSno && actorScan.Finish(&base, &votes, true)) actors.setBase(base);
        uiScan.Finish(proc, &gameUi, true);
        std::print("startup sweep: {} ms\n", static_cast<unsigned long>(GetTickCount64() - tSweep));
    }

    PlayerTracker tracker;
    if (!actors.valid()) {
        std::print("actor list unavailable - falling back to player-only tracking\n");
        PlayerFindResult found;
        if (!PlayerTracker::Find(proc, &found, true)) {
            std::print(stderr, "player not found (in menus? try again in-world)\n");
            return 1;
        }
        tracker.setRecord(found.recordAddr);
    }

    SharedRing ring;
    if (!ring.Create()) {
        std::print(stderr, "cannot create shared ring '{}'\n", SharedRing::kName);
        return 1;
    }
    std::print("publishing live snapshots to overlay ring ({})\n", seconds > 0 ? "timed" : "Ctrl+C to stop");
    // global hotkey, delivered to this thread's message queue (no window needed)
    constexpr int kDumpHotkey = 1;
    if (actors.valid()) {
        if (RegisterHotKey(nullptr, kDumpHotkey, MOD_NOREPEAT, VK_F10))
            std::print("F10: dump actor list to file\n");
        else
            std::print(stderr, "warning: F10 hotkey register failed\n");
    }
    const ULONGLONG t0 = GetTickCount64();
    uint64_t frame = 0;
    int failures = 0;
    Vec2 lastPlayer = {};
    std::vector<RawActor> raw;

    // ~60 Hz publishing by default, --hz to change (the overlay blends between snapshots): 1 ms timer
    // resolution so Sleep() can hit the 16.7 ms tick, restored on every exit.
    const double kTickSeconds = 1.0 / g_publishHz;
    struct TimerResolution {
        TimerResolution() { timeBeginPeriod(1); }
        ~TimerResolution() { timeEndPeriod(1); }
    } timerResolution;
    LARGE_INTEGER qpcFreq, tickStart, tickNow;
    QueryPerformanceFrequency(&qpcFreq);

    // ACD blocks (monster quality), attribute blocks (item properties) and the
    // scene table are discovered by the background startup scan (or restored
    // from the cache above) - publishing starts as soon as the actor array is
    // known. When monsters stay unresolved (the game allocated a new block) the
    // rescan below refreshes the block list without stalling the dots.
    std::vector<ItemSnapshot> inventory, stash;
    std::unordered_map<uint32_t, ItemSnapshot> groundCache;  // acd id -> described ground item
    std::unordered_map<uint32_t, uint32_t> groundAnn;        // acd id -> AnnId (what the Armory loadouts refer to)
    std::vector<uint32_t> itemGroups;  // attribute group ids of the current inventory + stash
    std::vector<uint32_t> hpGroups;    // elites whose life attribute is in no known block yet
    uint32_t effectGroupMissing = 0;   // the player's attribute group is in no known block yet
    ULONGLONG hpScanAt = 0;
    // map prediction: scene shapes (file) + the scenes in memory (found in the background)
    SceneCells sceneCells;
    if (sceneCells.Load(snoPath.parent_path() / "scene_cells.bin"))
        std::print("scene shapes: {} scenes\n", sceneCells.sceneCount());
    if (sceneCells.Merge(LearnedCellsPath())) std::print("scene shapes with the ones learned earlier: {} scenes\n", sceneCells.sceneCount());
    else
        std::print(stderr, "no scene_cells.bin - learning the scene shapes from the game\n");
    std::vector<SceneRecord> sceneRecords;
    std::vector<SceneSnapshot> worldScenes;
    uint32_t areaKey = 0;  // see AreaKey: kept while the player is in no known scene
    AcdScanJob acdJob{&proc, &acds,     &attribs, &snoIds, &sceneTable, &sceneCells,
                 {},  {},         false,    false,   {},          &actors,
                 &gameUi,     cachePath, false};
    struct JoinOnExit {  // every return path (incl. rescan failures) must wait for the scan
        HANDLE h = nullptr;
        ~JoinOnExit() {
            if (h != nullptr) {
                WaitForSingleObject(h, INFINITE);
                CloseHandle(h);
            }
        }
    } acdThread;
    // first-startup discovery (skipped when the cache hit): ACD blocks, then
    // attribute groups (ids from the first inventory read) and scenes, then the
    // base cache is written for instant restarts against this game process.
    StartupScanJob startupJob{&proc,          &actors,        &acds,          &attribs,
                              &sceneTable,    &sceneCells,    &snoIds,        &sno,
                              &itemNames,     &gameUi,        cachePath,      proc.pid(),
                              created,        false};
    JoinOnExit startupThread;
    if (!fromCache) {
        startupJob.busy = true;
        startupThread.h = CreateThread(nullptr, 0, StartupScanThread, &startupJob, 0, nullptr);
        if (startupThread.h == nullptr) startupJob.busy = false;
    }
    // gold, blood shards, materials: read ~2 Hz from a table found by shape (found again when a read fails)
    WalletTable wallets;
    WalletScanJob walletJob{&proc, &wallets, false};
    JoinOnExit walletThread;
    WalletSnapshot wallet;
    ULONGLONG walletAt = 0, walletScanAt = 0;
    // Armory loadouts: tables found by shape in the background, re-read with every inventory refresh
    ArmoryTable armory;
    ArmoryScanJob armoryJob{&proc, &armory, {}, false};
    JoinOnExit armoryThread;
    std::unordered_set<uint32_t> ownAnnIds, armoryIds;
    ULONGLONG armoryScanAt = 0;
    bool armoryFound = false;
    // Kanai's Cube: the active powers, read with the inventory; the list they sit behind is found by shape in the background
    const std::unordered_set<uint32_t> legendaryGbids = itemNames.LegendaryGbids();
    CubeTable cubeTable;
    CubeScanJob cubeJob{&proc, &cubeTable, &legendaryGbids, false};
    JoinOnExit cubeThread;
    CubeSnapshot cube;
    ULONGLONG cubeScanAt = 0;
    // the actor array, looked for again when the player stays away (see the end of the loop)
    ActorScanJob actorJob{&proc, 0, false, false, false};
    JoinOnExit actorThread;
    ULONGLONG lostSince = 0, actorScanAt = 0;
    WorldSnapshot lastSnap{};  // what was published last
    ULONGLONG unresolvedSince = 0;
    ULONGLONG itemScanAt = 0;
    // starts a background scan: ACD blocks (if actorsToo), attribute blocks, and
    // scene blocks (if scenesToo)
    auto startScan = [&](bool actorsToo, bool scenesToo) {
        if (acdJob.busy) return;
        if (acdThread.h != nullptr) {
            WaitForSingleObject(acdThread.h, INFINITE);  // already finished (!busy)
            CloseHandle(acdThread.h);
            acdThread.h = nullptr;
        }
        acdJob.snapshot = actorsToo ? raw : std::vector<RawActor>{};
        acdJob.groupIds = itemGroups;
        acdJob.groupIds.insert(acdJob.groupIds.end(), hpGroups.begin(), hpGroups.end());
        if (effectGroupMissing != 0) acdJob.groupIds.push_back(effectGroupMissing);
        acdJob.scanScenes = scenesToo;  // also with no shipped table: the shapes are then learned from the game
        acdJob.scanUi = false;
        acdJob.player = lastPlayer;
        acdJob.busy = true;
        acdThread.h = CreateThread(nullptr, 0, AcdScanThread, &acdJob, 0, nullptr);
        if (acdThread.h == nullptr) acdJob.busy = false;
    };
    // UI controls appear lazily (a dialog that was never opened does not exist
    // at scan time); rescan in the background while any are missing.
    auto startUiScan = [&]() {
        if (acdJob.busy) return;
        if (acdThread.h != nullptr) {
            WaitForSingleObject(acdThread.h, INFINITE);
            CloseHandle(acdThread.h);
            acdThread.h = nullptr;
        }
        acdJob.snapshot.clear();
        acdJob.groupIds.clear();
        acdJob.scanScenes = false;
        acdJob.scanUi = true;
        acdJob.busy = true;
        acdThread.h = CreateThread(nullptr, 0, AcdScanThread, &acdJob, 0, nullptr);
        if (acdThread.h == nullptr) acdJob.busy = false;
    };
    ULONGLONG uiScanAt = 0;
    const ULONGLONG uiScanStart = GetTickCount64();
    // scenes: first scan once the player position is known (see the publish loop)
    ULONGLONG sceneScanAt = 0, sceneMissingSince = 0, sceneReadAt = 0;
    uint32_t playerWorld = 0;  // id of the world the player is in, 0 unknown
    bool inKnownScene = false;
    std::unordered_set<uint32_t> scenesTried;  // scene SNOs without known cells that a learn scan was started for
    // throughput stats, printed every 5 s
    auto msSince = [&qpcFreq](const LARGE_INTEGER& from) {
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return 1000.0 * static_cast<double>(n.QuadPart - from.QuadPart) / qpcFreq.QuadPart;
    };
    double statRead = 0, statFill = 0;
    int statTicks = 0, statPublished = 0, statUnresolved = 0;
    ULONGLONG statSince = GetTickCount64();
    // inventory changes slowly: refresh ~1 Hz (faster at the anvil and the cube), copy into every snapshot
    InventoryPace inventoryPace;
    ULONGLONG inventoryAt = 0;
    // buffs and cooldowns of the player: its whole attribute map is ~1000 entries, so read it ~10 Hz and
    // copy the result into every snapshot; the game clock is extrapolated between reads (Effects.h)
    uint32_t playerAcd = 0xFFFFFFFF;
    uint32_t ownerAcd = kNoAcd;  // who holds the backpack: this tells our character from other players
    ULONGLONG effectsAt = 0;
    std::vector<AttribEntry> playerAttrs;
    std::vector<EffectSnapshot> effects;
    GameClock gameClock;
    // the player's numbers and equipped skills come from the same attribute map
    PlayerSnapshot playerStats;
    std::vector<SkillSnapshot> skills;
    std::vector<PassiveSnapshot> passives;
    ULONGLONG playerReadAt = 0;  // when the attribute map was last read
    HeroClass heroClass = HeroClass::Unknown;
    PowerNames powerNames;
    (void)powerNames.Load(snoPath.parent_path() / "sno_powers.tsv");  // without it every power counts as a skill
    const auto notASkill = [&powerNames](uint32_t power) {
        const std::string* code = powerNames.Code(power);
        return code != nullptr && code->starts_with("Generic_");
    };
    // what the reader reports about itself (ReaderHealth)
    int healthItemsUnresolved = 0;
    float ticksPerSecond = 0.f;
    const size_t uiControlTotal = GameUiPaths().size();
    auto qpcMs = [&qpcFreq]() {
        LARGE_INTEGER n;
        QueryPerformanceCounter(&n);
        return 1000.0 * static_cast<double>(n.QuadPart) / qpcFreq.QuadPart;
    };

    while (true) {
        QueryPerformanceCounter(&tickStart);
        WorldSnapshot snap;
        memset(&snap, 0, sizeof(snap));
        snap.magic = 0x44573348;
        snap.version = kSnapshotVersion;
        snap.gameTick = -1;
        bool ok = false;
        statTicks++;
        if (actors.valid()) {
            RawActor player;
            bool havePlayer = false;
            const bool readOk = actors.Read(proc, &raw);
            statRead += msSince(tickStart);
            if (readOk) {
                LARGE_INTEGER fillStart;
                QueryPerformanceCounter(&fillStart);
                hpGroups.clear();
                const int unresolved =
                    FillActors(proc, &acds, &attribs, raw, sno, ownerAcd, playerAcd, lastPlayer, &snap, &player,
                               &havePlayer, &hpGroups);
                statFill += msSince(fillStart);
                statUnresolved = unresolved;
                const ULONGLONG now = GetTickCount64();
                if (!hpGroups.empty() && !acdJob.busy && now - hpScanAt > 5000) {  // find the blocks of new elites' groups
                    hpScanAt = now;
                    startScan(false, false);
                }
                if (unresolved == 0) {
                    unresolvedSince = 0;
                } else if (unresolvedSince == 0) {
                    unresolvedSince = now;
                } else if (now - unresolvedSince > 3000 && !acdJob.busy) {
                    unresolvedSince = 0;
                    startScan(true, false);
                }
                // on a loading screen the player's actor can be there already, at 0, 0
                if (havePlayer && (player.x != 0.f || player.z != 0.f)) {
                    lastPlayer = {player.x, player.z};
                    playerAcd = player.acd;
                    if (const SnoInfo* pi = sno.Find(player.sno)) heroClass = HeroClassFromActorName(pi->name.c_str());
                    snap.playerPos = lastPlayer;
                    snap.playerHeight = player.y;
                    snap.playerHeading = player.heading;
                    AcdItemRecord pr;
                    const uint32_t world = acds.ReadItem(proc, player.acd, &pr) && pr.worldId != 0xFFFFFFFF ? pr.worldId : 0;
                    if (world != playerWorld) {  // another zone: the old map goes at once, the new one is read below
                        playerWorld = world;
                        worldScenes.clear();
                        sceneReadAt = 0;
                        inKnownScene = false;
                    }
                    ok = true;
                }
            }
        } else {
            PlayerPosition p;
            if (tracker.ReadPosition(proc, &p)) {
                snap.playerPos = {p.x, p.z};
                snap.playerHeight = p.y;
                ok = true;
            }
        }
        MSG msg;
        while (PeekMessageA(&msg, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
            if (msg.wParam == kDumpHotkey && actors.valid())
                WriteActorDump(proc, &acds, &attribs, raw, sno, lastPlayer, actors.base());
        }
        RefreshGroundEffectNames(false);
        // fill in UI controls that did not exist at startup (dialogs open lazily)
        // The game also rebuilds dialogs while it runs (an inventory that stops reacting mid-session): the controls we
        // hold then point at dead objects that still look fine. So look them up again now and then (a background sweep).
        if ((gameUi.MissingCount() > 0 || GetTickCount64() - (uiScanAt != 0 ? uiScanAt : uiScanStart) > 60000) && !acdJob.busy &&
            !startupJob.busy && (uiScanAt == 0 || GetTickCount64() - uiScanAt > 8000)) {
            uiScanAt = GetTickCount64();
            startUiScan();
        }
        if (GetTickCount64() - statSince >= 5000 && statTicks > 0) {
            const double secs = (GetTickCount64() - statSince) / 1000.0;
            std::print("[stats] {:.1f} ticks/s, {:.1f} published/s | read {:.2f} ms, classify {:.2f} ms avg | "
                   "{} actors, {} monsters without acd record | {} effects, game tick {}\n",
                   statTicks / secs, statPublished / secs, statRead / statTicks,
                   statFill / statTicks, raw.size(), statUnresolved, effects.size(), gameClock.Tick(qpcMs()));
            ticksPerSecond = static_cast<float>(statTicks / secs);
            statRead = statFill = 0;
            statTicks = statPublished = 0;
            statSince = GetTickCount64();
        }
        if (ok) {
            if (acds.baseCount() > 0 && inventoryPace.Due(GetTickCount64())) {
                const int itemsUnresolved = BuildInventory(proc, acds, attribs, sno, itemNames,
                                                           &inventory, &itemGroups, &stash, &ownAnnIds, &armoryIds, &ownerAcd);
                healthItemsUnresolved = itemsUnresolved;
                inventoryAt = GetTickCount64();
                inventoryPace.Read(inventoryAt);
                // the loadouts the items above were just marked with (one refresh behind); not found or moved:
                // search again, rarely when there are none (an account without loadouts costs a pass each time)
                std::unordered_set<uint32_t> fresh;
                armoryFound = armory.Read(proc, ownAnnIds, &fresh);
                armoryIds.swap(fresh);
                if (!armoryFound && !armoryJob.busy && ownAnnIds.size() >= kArmoryNeedKnown &&
                    (armoryScanAt == 0 || inventoryAt - armoryScanAt > (armory.bogus() ? 600000u : 60000u))) {
                    armoryScanAt = inventoryAt;
                    if (armoryThread.h != nullptr) {
                        WaitForSingleObject(armoryThread.h, INFINITE);  // finished (!busy)
                        CloseHandle(armoryThread.h);
                        armoryThread.h = nullptr;
                    }
                    armoryJob.known = ownAnnIds;
                    armoryJob.busy = true;
                    armoryThread.h = CreateThread(nullptr, 0, ArmoryScanThread, &armoryJob, 0, nullptr);
                    if (armoryThread.h == nullptr) armoryJob.busy = false;
                }
                // Kanai's Cube: an empty cube has no list to recognise, so look again now and then (not too often)
                if (!cubeTable.Read(proc, legendaryGbids, itemNames, &cube)) {
                    cube = CubeSnapshot{};
                    if (!cubeJob.busy && !legendaryGbids.empty() && (cubeScanAt == 0 || inventoryAt - cubeScanAt > 60000)) {
                        cubeScanAt = inventoryAt;
                        if (cubeThread.h != nullptr) {
                            WaitForSingleObject(cubeThread.h, INFINITE);  // finished (!busy)
                            CloseHandle(cubeThread.h);
                            cubeThread.h = nullptr;
                        }
                        cubeJob.busy = true;
                        cubeThread.h = CreateThread(nullptr, 0, CubeScanThread, &cubeJob, 0, nullptr);
                        if (cubeThread.h == nullptr) cubeJob.busy = false;
                    }
                }
                // first read finds no attribute blocks yet; afterwards rescan at most every 10 s
                if (itemsUnresolved > 0 && !acdJob.busy &&
                    (itemScanAt == 0 || inventoryAt - itemScanAt > 10000)) {
                    itemScanAt = inventoryAt;
                    startScan(false, false);
                }
            }
            // map prediction: the current world's scenes, once a second (sooner while the player stands in none: the
            // game is still loading them); if it stays in no known scene (new area, new blocks) rescan, at most every 10 s
            // a failed read keeps the previous records and is retried on the next tick
            if (const ULONGLONG now = GetTickCount64();
                acds.baseCount() > 0 && (sceneReadAt == 0 || now - sceneReadAt >= (inKnownScene ? 1000u : 200u))) {
                sceneReadAt = now;
                std::vector<uint32_t> unknownScenes;
                if (sceneTable.baseCount() > 0) (void)sceneTable.Read(proc, sceneCells, &sceneRecords, &unknownScenes);
                inKnownScene = ScenesOfWorld(sceneRecords, playerWorld, lastPlayer, &worldScenes);
                if (inKnownScene) {
                    sceneMissingSince = 0;
                } else if (sceneMissingSince == 0 && sceneScanAt != 0) {
                    sceneMissingSince = now;
                } else if (!acdJob.busy && (sceneScanAt == 0 || (now - sceneMissingSince > 3000 && now - sceneScanAt > 10000))) {
                    sceneScanAt = now;
                    startScan(false, true);
                }
                // a tile that loaded after the last scan: look for its cells in the game, once per scene SNO (a scene
                // the game does not keep cells for must not make this run for ever), at most every 5 s
                bool newScene = false;
                for (uint32_t s : unknownScenes) newScene |= scenesTried.insert(s).second;
                if (newScene && !acdJob.busy && now - sceneScanAt > 5000) {
                    sceneScanAt = now;
                    startScan(false, true);
                }
            }
            if (const uint32_t key = AreaKey(worldScenes); key != 0) areaKey = key;
            snap.worldSnoId = areaKey;
            snap.sceneCount = static_cast<uint32_t>(worldScenes.size());
            std::copy(worldScenes.begin(), worldScenes.end(), snap.scenes);
            snap.itemCount = static_cast<uint16_t>(inventory.size());
            std::copy(inventory.begin(), inventory.end(), snap.items);
            ReadGameUi(proc, gameUi, &snap.ui);
            inventoryPace.Seen(snap.ui);
            if (playerAcd != 0xFFFFFFFF && acds.baseCount() > 0) {
                const ULONGLONG nowMs = GetTickCount64();
                if (nowMs - effectsAt >= 100) {
                    effectsAt = nowMs;
                    AcdItemRecord pr;
                    if (acds.ReadItem(proc, playerAcd, &pr) && pr.attribGroup != 0) {
                        const double readMs = qpcMs();
                        const AttribTable::Result res = attribs.Enumerate(proc, pr.attribGroup, &playerAttrs);
                        if (res == AttribTable::Result::Found) {
                            effectGroupMissing = 0;
                            ExtractEffects(playerAttrs, &effects);
                            playerStats.heroClass = static_cast<uint8_t>(heroClass);
                            ExtractPlayerStats(playerAttrs, &playerStats);
                            ExtractSkills(playerAttrs, notASkill, &skills);
                            ExtractPassives(playerAttrs, &passives);
                            playerReadAt = nowMs;
                            gameClock.Update(readMs, effects.data(), effects.size());
                        } else if (res == AttribTable::Result::Unresolved) {
                            effectGroupMissing = pr.attribGroup;
                            if (!acdJob.busy && (itemScanAt == 0 || nowMs - itemScanAt > 10000)) {
                                itemScanAt = nowMs;
                                startScan(false, false);
                            }
                        }
                    }
                }
                snap.effectCount = static_cast<uint32_t>(effects.size());
                std::copy(effects.begin(), effects.end(), snap.effects);
                snap.gameTick = gameClock.Tick(qpcMs());
            }
            snap.player = playerStats;
            if (playerReadAt == 0 || GetTickCount64() - playerReadAt > 3000) snap.player.valid = 0;  // the map went stale
            if (snap.player.valid) {
                snap.skillCount = static_cast<uint32_t>(skills.size());
                std::copy(skills.begin(), skills.end(), snap.skills);
                snap.passiveCount = static_cast<uint32_t>(passives.size());
                std::copy(passives.begin(), passives.end(), snap.passives);
            }
            {
                const ULONGLONG t = GetTickCount64();
                if (t - walletAt >= 500) {
                    walletAt = t;
                    if (!wallets.Read(proc, &wallet)) {
                        wallet = WalletSnapshot{};
                        // never found, or the table moved: look again (not more often than every 8 s)
                        if (!walletJob.busy && (walletScanAt == 0 || t - walletScanAt > 8000)) {
                            walletScanAt = t;
                            if (walletThread.h != nullptr) {
                                WaitForSingleObject(walletThread.h, INFINITE);  // finished (!busy)
                                CloseHandle(walletThread.h);
                                walletThread.h = nullptr;
                            }
                            walletJob.busy = true;
                            walletThread.h = CreateThread(nullptr, 0, WalletScanThread, &walletJob, 0, nullptr);
                            if (walletThread.h == nullptr) walletJob.busy = false;
                        }
                    }
                }
                snap.wallet = wallet;
                snap.cube = cube;
            }
            // items lying on the ground (actors linked to an item ACD): legendary/set
            // and bonus drops - the overlay's drop log and world labels. Described
            // once per item, then cached.
            if (groundCache.size() > 4096) {
                groundCache.clear();
                groundAnn.clear();
            }
            std::unordered_map<uint64_t, const ItemSnapshot*> groundByActor;  // actor id -> item
            for (const RawActor& a : raw) {
                const SnoInfo* info = sno.Find(a.sno);
                if (info == nullptr || info->kind != "Item" || !a.hasAcd()) continue;
                auto cached = groundCache.find(a.acd);
                if (cached == groundCache.end()) {
                    AcdItemRecord r;
                    ItemSnapshot it;
                    if (!acds.ReadItem(proc, a.acd, &r) || !DescribeItem(proc, attribs, itemNames, *info, r, &it))
                        continue;  // not resolvable yet - retry next tick
                    it.location = kItemLocationGround;
                    cached = groundCache.emplace(a.acd, it).first;
                    groundAnn[a.acd] = r.annId;
                }
                const auto ann = groundAnn.find(a.acd);
                cached->second.armory = ann != groundAnn.end() && armoryIds.count(ann->second) ? 1 : 0;  // loadouts change
                const ItemSnapshot& it = cached->second;
                // an item of a loadout is worth a label whatever it is: you dropped it, or it was dropped by accident
                if (it.rarity != ItemRarity::Legendary && it.rarity != ItemRarity::Set && !it.bonus && !it.armory) continue;
                groundByActor[a.id] = &it;
                if (snap.itemCount < kMaxItems) snap.items[snap.itemCount++] = it;
                else if (snap.health.itemsDropped < 0xFFFF) ++snap.health.itemsDropped;
            }
            // ground-item dots carry the item's name and properties (world labels)
            for (uint16_t i = 0; i < snap.actorCount; ++i) {
                ActorSnapshot& s = snap.actors[i];
                if (s.kind != ActorKind::GroundItem) continue;
                auto g = groundByActor.find(s.id);
                if (g == groundByActor.end()) continue;
                const ItemSnapshot& it = *g->second;
                strncpy_s(s.name, it.name, _TRUNCATE);
                s.itemRarity = it.rarity;
                s.itemFlags = static_cast<uint8_t>((it.ancient ? kItemFlagAncient : 0) |
                                                   (it.primal ? kItemFlagPrimal : 0) |
                                                   (it.bonus ? kItemFlagBonus : 0) |
                                                   (it.armory ? kItemFlagArmory : 0) |
                                                   (it.identified ? 0 : kItemFlagUnidentified));
            }
            // the open stash tab's items (for their badges)
            if (snap.ui.stashOpen && snap.ui.stashTab >= 0)
                for (const ItemSnapshot& s : stash)
                    if (s.gridY / kStashRowsPerTab == snap.ui.stashTab) {
                        if (snap.itemCount < kMaxItems) snap.items[snap.itemCount++] = s;
                        else if (snap.health.itemsDropped < 0xFFFF) ++snap.health.itemsDropped;
                    }
            // hovered item (every tick): point at it, appending other stash items on demand
            uint32_t hoveredAcd = 0;
            if (gameUi.TooltipItem(proc, kUiTooltip, &hoveredAcd)) {
                auto byAcd = [hoveredAcd](const ItemSnapshot& it) { return it.id == hoveredAcd; };
                const auto first = snap.items, last = snap.items + snap.itemCount;
                if (auto it = std::find_if(first, last, byAcd); it != last) {
                    snap.hoveredItemPlus1 = static_cast<uint16_t>(it - first + 1);
                } else if (auto s = std::find_if(stash.begin(), stash.end(), byAcd);
                           s != stash.end() && snap.itemCount < kMaxItems) {
                    snap.items[snap.itemCount++] = *s;
                    snap.hoveredItemPlus1 = snap.itemCount;
                }
            }
            {
                ReaderHealth& h = snap.health;
                auto set = [&h](HealthSource src, HealthState st) { h.state[static_cast<int>(src)] = static_cast<uint8_t>(st); };
                const size_t uiMissing = gameUi.MissingCount();
                h.actorsSeen = static_cast<uint16_t>(std::min<size_t>(snap.actorCount + h.actorsDropped, 0xFFFF));
                h.monstersUnresolved = static_cast<uint16_t>(std::min(statUnresolved, 0xFFFF));
                h.itemsUnresolved = static_cast<uint16_t>(std::min(healthItemsUnresolved, 0xFFFF));
                h.uiMissing = static_cast<uint16_t>(std::min<size_t>(uiMissing, 0xFFFF));
                h.ticksPerSecond = ticksPerSecond;
                set(HealthSource::Actors, actors.valid() ? HealthState::Ok : HealthState::Degraded);  // no array: only the player is tracked
                set(HealthSource::Records, acds.baseCount() == 0 ? HealthState::Missing
                                           : statUnresolved > 0  ? HealthState::Degraded : HealthState::Ok);
                set(HealthSource::Attributes, attribs.baseCount() == 0 ? HealthState::Missing
                                              : (effectGroupMissing != 0 || healthItemsUnresolved > 0 || !hpGroups.empty())
                                                    ? HealthState::Degraded : HealthState::Ok);
                set(HealthSource::Inventory, healthItemsUnresolved > 0 ? HealthState::Degraded
                                             : inventory.empty() ? HealthState::Unknown : HealthState::Ok);
                set(HealthSource::Player, snap.player.valid ? HealthState::Ok
                                          : playerAcd == 0xFFFFFFFF ? HealthState::Missing : HealthState::Degraded);
                // dialogs that were never opened do not exist yet, so some missing controls are normal: only none found is bad
                set(HealthSource::Ui, uiMissing >= uiControlTotal ? HealthState::Missing : HealthState::Ok);
                set(HealthSource::Scenes, sceneTable.baseCount() == 0 ? HealthState::Missing
                                          : worldScenes.empty() ? HealthState::Degraded : HealthState::Ok);
                set(HealthSource::Wallet, wallet.valid ? HealthState::Ok : HealthState::Missing);
            }
            failures = 0;
            lostSince = 0;
            if (!actorJob.busy) actorJob.pending = false;  // the player is back: the result is not needed
            statPublished++;
            snap.frameIndex = frame++;
            // QPC milliseconds (system-wide clock, sub-ms resolution): the overlay
            // compares it with its own QPC "now" to extrapolate the player position
            LARGE_INTEGER stamp;
            QueryPerformanceCounter(&stamp);
            snap.timestampMs = 1000.0 * static_cast<double>(stamp.QuadPart) / qpcFreq.QuadPart;
            ring.Publish(snap);
            lastSnap = snap;
        } else if (++failures >= 5) {
            if (actors.valid()) {
                // A loading screen or the menus. Show nothing instead of the place that was left; what does not belong to
                // a place (items, wallet, dialogs, rift progress) stays as it was.
                if (frame > 0) {
                    lastSnap.actorCount = 0;
                    lastSnap.sceneCount = 0;
                    lastSnap.effectCount = 0;
                    lastSnap.hoveredItemPlus1 = 0;
                    lastSnap.gameTick = -1;
                    lastSnap.frameIndex = frame++;
                    lastSnap.timestampMs = qpcMs();
                    ring.Publish(lastSnap);
                }
                // The array nearly always stays where it is, and then the player is seen again as soon as the zone is
                // loaded. A game restart moves it: look for it when this takes longer, in the background.
                const ULONGLONG now = GetTickCount64();
                if (lostSince == 0) {
                    lostSince = now;
                    std::print("player gone (loading or in the menus)\n");
                }
                if (actorJob.pending && !actorJob.busy) {
                    actorJob.pending = false;
                    if (!actorJob.found) {
                        std::print(stderr, "rescan failed\n");
                        return 1;
                    }
                    ActorList candidate;
                    candidate.setBase(actorJob.base);
                    std::vector<RawActor> there;
                    // in the menus the best match can be anything: only an array with a player in it is the right one
                    if (actorJob.base != actors.base() && candidate.Read(proc, &there) &&
                        std::any_of(there.begin(), there.end(), [&sno](const RawActor& a) {
                            const SnoInfo* info = sno.Find(a.sno);
                            return info != nullptr && info->kind == "Player";
                        })) {
                        std::print("actor array moved\n");
                        actors.setBase(actorJob.base);
                    }
                }
                if (!actorJob.pending && now - lostSince > 2000 && now - actorScanAt > 5000) {
                    actorScanAt = now;
                    if (actorThread.h != nullptr) {
                        WaitForSingleObject(actorThread.h, INFINITE);  // finished (!pending)
                        CloseHandle(actorThread.h);
                        actorThread.h = nullptr;
                    }
                    actorJob.pending = actorJob.busy = true;
                    actorThread.h = CreateThread(nullptr, 0, ActorScanThread, &actorJob, 0, nullptr);
                    if (actorThread.h == nullptr) actorJob.pending = actorJob.busy = false;
                }
            } else {
                std::print("source lost - rescanning...\n");
                PlayerFindResult found;
                if (!PlayerTracker::Find(proc, &found, false)) {
                    std::print(stderr, "rescan failed\n");
                    return 1;
                }
                tracker.setRecord(found.recordAddr);
                failures = 0;
            }
        }
        if (seconds > 0 && GetTickCount64() - t0 > static_cast<ULONGLONG>(seconds * 1000.0)) {
            std::print("publish done: {} frames\n", static_cast<unsigned long long>(frame));
            break;
        }
        QueryPerformanceCounter(&tickNow);
        const double spent = static_cast<double>(tickNow.QuadPart - tickStart.QuadPart) / qpcFreq.QuadPart;
        const int remainingMs = static_cast<int>((kTickSeconds - spent) * 1000.0);
        Sleep(remainingMs > 0 ? remainingMs : 0);
    }
    UnregisterHotKey(nullptr, kDumpHotkey);
    ring.Close();
    return 0;
}

// One-shot: equipped + backpack items (what the overlay's Items panel shows).
static void ArmoryProbe(const Process& proc, const std::vector<AcdItemRecord>& placed, const SnoTable& sno);
static void CubeProbe(const Process& proc, const AcdTable& acds, const AttribTable& attribs,
                      const std::vector<AcdItemRecord>& placed, const SnoTable& sno, const std::filesystem::path& gbidPath);

static int DumpItems(const Process& proc, const std::filesystem::path& snoPath, bool armoryScan = false,
                     bool cubeScan = false) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, false)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, true);
    ItemNameTable itemNames;
    LoadItemNames(snoPath, &itemNames);
    std::vector<ItemSnapshot> items;
    std::vector<uint32_t> groups;
    AttribTable attribs;
    BuildInventory(proc, acds, attribs, sno, itemNames, &items, &groups);  // collects group ids
    attribs.Discover(proc, groups, true);
    std::unordered_set<uint32_t> ownAnn, armoryIds;
    (void)BuildInventory(proc, acds, attribs, sno, itemNames, &items, &groups, nullptr, &ownAnn);
    ArmoryTable armoryTable;
    const int armoryTables = armoryTable.Discover(proc, ownAnn);
    (void)armoryTable.Read(proc, ownAnn, &armoryIds);  // none: nothing is marked
    const int unresolved = BuildInventory(proc, acds, attribs, sno, itemNames, &items, &groups, nullptr, &ownAnn, &armoryIds);
    std::print("armory: {} loadout table(s), {} item ids\n", armoryTables, armoryIds.size());
    std::print("{} items (equipped + backpack){}:\n", items.size(),
               unresolved ? std::format(", {} without attributes", unresolved) : std::string());
    for (const ItemSnapshot& it : items) {
        const std::string where = it.location == kItemLocationBackpack
                                      ? std::format("{} r{} c{}", ItemLocationName(it.location), it.gridY, it.gridX)
                                      : std::string(ItemLocationName(it.location));
        std::print("  {:<17} {:<32} {:<9}{}{}{}", where, it.name, RarityName(it.rarity),
                   it.primal ? " PRIMAL" : it.ancient ? " ancient" : "",
                   it.augmentRank ? std::format(" augment {} (+{} main stat)", it.augmentRank, it.augmentRank * 5) : "",
                   it.identified ? (it.stack ? std::format("  x{}", it.stack) : std::string()) : "  [unidentified]");
        std::print("{}{}{}\n", it.armory ? "  [armory]" : "", it.gemRank ? std::format("  gem rank {}", it.gemRank) : std::string(),
                   it.tag[0] ? std::format("  [{}]", it.tag) : std::string());
    }

    if (armoryScan || cubeScan) {
        std::vector<AcdItemRecord> placed;
        acds.ReadPlaced(proc, &placed);
        if (armoryScan) ArmoryProbe(proc, placed, sno);
        if (cubeScan) {
            CubeProbe(proc, acds, attribs, placed, sno, snoPath.parent_path() / "items_gbid.tsv");
            const std::unordered_set<uint32_t> legendary = itemNames.LegendaryGbids();
            CubeTable cubeTable;
            const int lists = cubeTable.Discover(proc, legendary);
            CubeSnapshot c;
            const bool ok = cubeTable.Read(proc, legendary, itemNames, &c);
            std::print("\nkanai cube (reader): {} list(s); active powers: ", lists);
            for (int i = 0; i < kCubeSlots; ++i)
                std::print("{}{}", i ? ", " : "", ok ? (c.name[i][0] ? c.name[i] : "(empty)") : "-");
            std::print("\n");
        }
    }
    return 0;
}

// Research (--armory-scan): the Armory keeps its loadouts in the player data block (TurboHUD: ten sets, each a table of
// entries whose first dword is the item's AnnId = ACD record +0x88). Find where the AnnIds of our items sit at a regular
// spacing, and print each such table with the items its entries resolve to.
static void ArmoryProbe(const Process& proc, const std::vector<AcdItemRecord>& placed, const SnoTable& sno) {
    std::unordered_map<uint32_t, const AcdItemRecord*> byAnn;
    for (const AcdItemRecord& r : placed)
        if (r.annId != 0 && r.annId != 0xFFFFFFFFu) byAnn.emplace(r.annId, &r);
    auto describe = [&](uint32_t v) {
        const auto f = byAnn.find(v);
        if (f == byAnn.end()) return std::string("-");
        const SnoInfo* info = sno.Find(f->second->sno);
        return std::format("{} {}", ItemLocationName(static_cast<uint8_t>(f->second->location)), info ? info->name : std::string("?"));
    };
    {  // the tables the reader itself accepts (ArmoryTable), entry by entry
        std::unordered_set<uint32_t> known;
        for (const auto& [ann, rec] : byAnn) known.insert(ann);
        ArmoryTable table;
        const int n = table.Discover(proc, known);
        std::print("\nArmoryTable: {} table(s)\n", n);
        for (uint64_t s : table.Starts()) {
            std::print("  0x{:X}:", s);
            for (size_t k = 0; k < kArmoryEntries; ++k) {
                uint32_t v = 0;
                (void)proc.Read(s + k * kArmoryEntryStride, &v);  // unreadable: shown as 0
                const std::string d = describe(v);
                std::print(" {}", d == "-" ? std::string(v == 0xFFFFFFFFu ? "_" : "?") : d);
            }
            std::print("\n");
        }
    }
    std::vector<uint64_t> hits;
    constexpr size_t kChunk = 1u << 20;
    std::vector<uint8_t> buf(kChunk + 4);
    for (const RegionInfo& reg : proc.Regions(MEM_PRIVATE)) {
        for (uint64_t off = 0; off < reg.size; off += kChunk) {
            const size_t n = static_cast<size_t>(std::min<uint64_t>(kChunk + 4, reg.size - off));
            if (!proc.Read(reg.base + off, buf.data(), n)) continue;  // unreadable chunk: skip
            for (size_t i = 0; i + 4 <= n && i < kChunk; i += 4) {
                uint32_t v;
                std::memcpy(&v, &buf[i], 4);
                if (v != 0 && byAnn.contains(v)) hits.push_back(reg.base + off + i);
            }
        }
    }
    std::sort(hits.begin(), hits.end());
    std::print("\narmory scan: {} AnnId occurrences of {} items; tables with >= 5 hits within 0x2A0 bytes:\n", hits.size(),
               byAnn.size());
    constexpr uint64_t kEntry = 0x30;
    size_t i = 0;
    int shown = 0;
    while (i < hits.size() && shown < 60) {
        size_t j = i;
        while (j < hits.size() && hits[j] - hits[i] < 0x2A0) ++j;
        if (j - i >= 5) {
            const uint64_t start = hits[i] - 2 * kEntry;
            std::print("  table at 0x{:X}:", start);
            for (int e = 0; e < 14; ++e) {
                uint32_t v = 0;
                if (!proc.Read(start + (e + 2) * kEntry, &v)) break;
                const std::string d = describe(v);
                std::print(" {}", d == "-" ? std::string(v == 0xFFFFFFFFu ? "_" : "?") : d.substr(0, d.find(' ')));
            }
            std::print("\n");
            ++shown;
            i = j;
        } else {
            ++i;
        }
    }
    if (shown == 0) std::print("  none\n");
}

// Research (--cube-scan): (1) gems socketed into gear - the gem's ACD record names its parent item (+0x150) and a
// legendary gem carries its rank in Jewel_Rank; (2) the list of items whose power Kanai's Cube has extracted: TurboHUD
// reads 512 item SNO ids (0xFFFFFFFF = empty) from the player data block, so find runs of item SNOs in memory.
static void CubeProbe(const Process& proc, const AcdTable& acds, const AttribTable& attribs,
                      const std::vector<AcdItemRecord>& placed, const SnoTable& sno, const std::filesystem::path& gbidPath) {
    auto nameOf = [&](uint32_t snoId) {
        const SnoInfo* info = sno.Find(snoId);
        return info ? info->name : std::string("?");
    };
    // every item ACD record, whatever its location (a socketed gem is not "placed")
    std::vector<AcdItemRecord> all;
    std::vector<std::vector<uint32_t>> socketWords;
    std::unordered_map<uint32_t, const AcdItemRecord*> byAcd;
    {
        std::vector<uint8_t> buf(64 * kAcdStride);
        for (uint64_t base : acds.GetBases())
            for (uint32_t first = 0; first < 4096; first += 64) {
                if (!proc.Read(base + static_cast<uint64_t>(first) * kAcdStride, buf.data(), buf.size())) continue;
                for (uint32_t k = 0; k < 64; ++k) {
                    AcdItemRecord r;
                    if (!DecodeAcdItem(buf.data() + static_cast<size_t>(k) * kAcdStride, first + k, &r)) continue;
                    const SnoInfo* info = sno.Find(r.sno);
                    if (info == nullptr || info->kind != "Item") continue;
                    all.push_back(r);
                    if (r.location == 20) {  // in a socket: keep the raw record to find the field naming the parent
                        std::vector<uint32_t> w(kAcdStride / 4);
                        std::memcpy(w.data(), buf.data() + static_cast<size_t>(k) * kAcdStride, kAcdStride);
                        socketWords.push_back(std::move(w));
                    }
                }
            }
        for (const AcdItemRecord& r : all) byAcd.emplace(r.acd, &r);
    }
    std::map<int, int> locs;
    for (const AcdItemRecord& r : all) ++locs[r.location];
    std::print("\nitem ACD records: {} (placed {}); by location code:", all.size(), placed.size());
    for (const auto& [loc, n] : locs) std::print(" {}:{}", loc, n);
    {  // which dword of a socketed gem's record equals the ACD id of some other item?
        std::unordered_set<uint32_t> acdIds;
        for (const AcdItemRecord& r : all)
            if (r.location != 20) acdIds.insert(r.acd);
        std::map<size_t, int> votes;
        for (const auto& w : socketWords)
            for (size_t i = 1; i < w.size(); ++i)
                if (acdIds.count(w[i])) ++votes[i];
        std::print("\n{} socketed gem records; record offsets that hold the ACD id of another item (offset: gems):", socketWords.size());
        for (const auto& [i, n] : votes) std::print(" +0x{:X}:{}", i * 4, n);
        std::print("\n");
    }
    std::print("\nsocketed items (ACD +0x120 = parent item):\n");
    int shown = 0;
    for (const AcdItemRecord& r : all) {
        if (r.parentAcd == 0 || r.parentAcd == 0xFFFFFFFFu) continue;
        const auto p = byAcd.find(r.parentAcd);
        if (p == byAcd.end()) continue;  // not a link to an item we know
        std::print("  loc {:>3} {:<36} -> {} (loc {})", r.location, nameOf(r.sno), nameOf(p->second->sno), p->second->location);
        for (uint32_t idx = 1398; idx <= 1410; ++idx) {  // Jewel_Rank is 1398 in the 2.6.10 list, live +5
            uint32_t v = 0;
            if (attribs.Get(proc, r.attribGroup, idx, &v) == AttribTable::Result::Found) std::print(" [{}={}]", idx, v);
        }
        std::print("\n");
        if (++shown >= 40) break;
    }
    if (shown == 0) std::print("  none\n");

    // TurboHUD's list (+38200 of its player data block): 512 dwords, 0xFFFFFFFF = empty, in the order of extraction.
    // The ids may be item SNOs or item GBIDs (TurboHUD resolves them through its item table), so try both.
    std::unordered_map<uint32_t, std::string> bySno, byGbid;  // legendary and set items only
    for (uint32_t id : sno.Ids()) {
        const SnoInfo* info = sno.Find(id);
        if (info != nullptr && info->kind == "Item" &&
            (info->name.find("unique") != std::string::npos || info->name.find("_set_") != std::string::npos))
            bySno.emplace(id, info->name);
    }
    {
        File f = OpenFile(gbidPath, L"rb");
        char line[1024];
        while (f != nullptr && fgets(line, sizeof(line), f) != nullptr) {
            // gbid, sno, type, code, name, set_gbid, width, height (tab separated)
            std::vector<std::string> col;
            std::string cur;
            for (const char* c = line; *c != '\0' && *c != '\n' && *c != '\r'; ++c) {
                if (*c == '\t') {
                    col.push_back(cur);
                    cur.clear();
                } else {
                    cur += *c;
                }
            }
            col.push_back(cur);
            if (col.size() < 5 || col[3].rfind("Unique", 0) != 0) continue;  // legendary and set items have a Unique_ code
            const unsigned long gbid = strtoul(col[0].c_str(), nullptr, 10);
            if (gbid != 0) byGbid.emplace(static_cast<uint32_t>(gbid), col[4]);
        }
    }
    constexpr size_t kChunk = 1u << 20;
    std::vector<uint8_t> buf(kChunk + 4);
    std::vector<uint64_t> hitsSno, hitsGbid;
    for (const RegionInfo& reg : proc.Regions(MEM_PRIVATE)) {
        for (uint64_t off = 0; off < reg.size; off += kChunk) {
            const size_t n = static_cast<size_t>(std::min<uint64_t>(kChunk + 4, reg.size - off));
            if (!proc.Read(reg.base + off, buf.data(), n)) continue;  // unreadable chunk: skip
            for (size_t i = 0; i + 4 <= n && i < kChunk; i += 4) {
                uint32_t v;
                std::memcpy(&v, &buf[i], 4);
                if (v == 0 || v == 0xFFFFFFFFu) continue;
                if (bySno.contains(v)) hitsSno.push_back(reg.base + off + i);
                if (byGbid.contains(v)) hitsGbid.push_back(reg.base + off + i);
            }
        }
    }
    auto report = [&](const char* label, std::vector<uint64_t>& hits, const std::unordered_map<uint32_t, std::string>& names) {
        std::sort(hits.begin(), hits.end());
        std::print("\ncube list as {}: {} dwords; windows of 512 dwords with >= 6 different ids and >= 100 empty slots:\n", label,
                   hits.size());
        size_t i = 0;
        int runs = 0;
        while (i < hits.size() && runs < 20) {
            // the window of 512 dwords that starts at the first hit (the list may begin a few entries before it)
            const uint64_t start = hits[i] >= 64 ? hits[i] - 64 : hits[i];
            std::vector<uint32_t> w(512);
            size_t j = i;
            std::set<uint32_t> distinct;
            if (proc.Read(start, w.data(), w.size() * 4)) {
                for (; j < hits.size() && hits[j] < start + 2048; ++j) distinct.insert(w[(hits[j] - start) / 4]);
            } else {
                j = i + 1;
            }
            size_t empty = 0, descents = 0;
            uint32_t prev = 0;
            for (uint32_t v : w) {
                empty += v == 0xFFFFFFFFu ? 1 : 0;
                if (names.contains(v)) {
                    if (v < prev) ++descents;
                    prev = v;
                }
            }
            if (distinct.size() >= 6 && empty >= 100) {
                std::print("  at 0x{:X}: {} different ids, {} empty, {} out of order\n   ", start, distinct.size(), empty, descents);
                int shown = 0;
                for (uint32_t v : w)
                    if (names.contains(v) && shown++ < 64) std::print(" {}", names.at(v));
                std::print("\n");
                ++runs;
                i = j;
            } else {
                ++i;
            }
        }
        if (runs == 0) std::print("  none\n");
    };
    report("item SNOs", hitsSno, bySno);
    report("item GBIDs", hitsGbid, byGbid);
}

// --wallet: find the table of gold, blood shards and materials and print it (compare with the game's panel)
static int DumpWallet(const Process& proc) {
    WalletTable table;
    std::print("{} table(s) found\n", table.Discover(proc));
    WalletSnapshot w;
    if (!table.Read(proc, &w)) {
        std::print(stderr, "no table: is a character in the world?\n");
        return 1;
    }
    for (uint64_t b : table.Bases()) {
        uint8_t buf[kWalletBytes];
        WalletSnapshot c;
        if (proc.Read(b, buf, sizeof(buf)) && LooksLikeWallet(buf)) {
            DecodeWallet(buf, &c);
            std::print("  copy at 0x{:X}: gold {} shards {} parts {} ashes {}\n", b, c.gold, c.bloodShards, c.materials[0], c.materials[10]);
        }
    }
    std::print("gold {}\nblood shards {}\n", w.gold, w.bloodShards);
    for (int i = 0; i < kMaterialCount; ++i) std::print("{:<24} {}\n", MaterialKey(i), w.materials[i]);
    return 0;
}

// --stacks: every item the game keeps in a placed ACD record, wherever it is (backpack, stash, the hidden places
// crafting materials and blood shards may live in), with its stack quantity attribute. Found by comparing the
// output with the numbers in the game's crafting material panel.
static int DumpStacks(const Process& proc, const std::filesystem::path& snoPath) {
    SnoTable sno;
    if (!LoadSno(snoPath, &sno)) return 1;
    uint64_t base = 0;
    int votes = 0;
    if (!ActorList::FindBase(proc, &base, &votes, false)) {
        std::print(stderr, "actor array not found (in menus? try again in-world)\n");
        return 1;
    }
    ActorList list;
    list.setBase(base);
    std::vector<RawActor> raw;
    if (!list.Read(proc, &raw)) std::print(stderr, "warning: the actor list is not readable\n");
    const std::unordered_set<uint32_t> snoIds = sno.Ids();
    AcdTable acds;
    acds.Discover(proc, raw, &snoIds, true);
    ItemNameTable itemNames;
    LoadItemNames(snoPath, &itemNames);
    std::vector<AcdItemRecord> placed;
    acds.ReadPlaced(proc, &placed);
    std::vector<uint32_t> groups;
    for (const AcdItemRecord& r : placed) groups.push_back(r.attribGroup);
    AttribTable attribs;
    attribs.Discover(proc, groups, true);
    std::vector<std::string> lines;
    for (const AcdItemRecord& r : placed) {
        const SnoInfo* info = sno.Find(r.sno);
        if (info == nullptr || info->kind != "Item") continue;
        uint32_t lo = 0, hi = 0;
        const bool resolved =
            attribs.Get(proc, r.attribGroup, kAttrItemStackQuantityLo, &lo) != AttribTable::Result::Unresolved;
        (void)attribs.Get(proc, r.attribGroup, kAttrItemStackQuantityHi, &hi);  // absent = 0
        const ItemNameInfo* n = itemNames.Find(r.gbid);
        lines.push_back(std::format("loc {:3} x{:3} y{:3}  {:<10}  {:<34} {}", r.location, r.x, r.y,
                                    resolved ? std::to_string((static_cast<uint64_t>(hi) << 32) | lo) : "?",
                                    n != nullptr ? n->name : info->name, info->name));
    }
    std::sort(lines.begin(), lines.end());
    std::print("{} placed items:\n", lines.size());
    std::filesystem::create_directories(ExeDir() / "dumps");
    File out = OpenFile(ExeDir() / "dumps" / "stacks.txt", L"w");
    for (const std::string& l : lines) {
        std::print("  {}\n", l);
        if (out) fprintf(out, "%s\n", l.c_str());
    }
    return 0;
}

// --find-values a,b,c,...: where do all these 32-bit numbers sit close together (+-128 bytes of the first)? A research
// probe for counters the game shows but we do not know the place of (crafting materials, blood shards).
class ValueClusterScan : public ChunkMatcher {
public:
    explicit ValueClusterScan(std::vector<uint32_t> values) : values_(std::move(values)) {}
    size_t tail() const override { return 0x200; }
    void Match(const uint8_t* data, size_t n, uint64_t addr, size_t chunkSize) override {
        constexpr size_t kReach = 128;
        const size_t limit = std::min(n, chunkSize);
        for (size_t o = kReach; o + 4 <= limit && o + kReach + 4 <= n; o += 4) {
            uint32_t v;
            memcpy(&v, data + o, 4);
            if (v != values_[0]) continue;
            int found = 0;
            for (size_t k = 1; k < values_.size(); ++k)
                for (size_t d = o - kReach; d + 4 <= o + kReach; d += 4) {
                    uint32_t w;
                    memcpy(&w, data + d, 4);
                    if (w == values_[k]) {
                        ++found;
                        break;
                    }
                }
            if (found + 1 >= static_cast<int>(values_.size()) - 1) hits_.push_back({addr + o, found + 1});
        }
    }
    struct Hit {
        uint64_t addr;
        int matched;
    };
    const std::vector<Hit>& hits() const { return hits_; }

private:
    std::vector<uint32_t> values_;
    std::vector<Hit> hits_;
};

// --attr-anywhere i,j,...: every attribute entry [next][key][value] in memory whose key is one of these plain attribute
// indices (current client numbering), with the values found: for attributes that are not on the player (difficulty, ...)
// and so show up in no group we know. A research probe.
class AttrKeyScan : public ChunkMatcher {
public:
    explicit AttrKeyScan(std::vector<uint32_t> indices) : indices_(std::move(indices)) {}
    size_t tail() const override { return 16; }
    void Match(const uint8_t* data, size_t n, uint64_t addr, size_t chunkSize) override {
        const size_t limit = MatchLimit(n, chunkSize, tail());
        for (size_t o = 0; o + 16 <= limit && o < chunkSize; o += 8) {
            uint32_t key;
            memcpy(&key, data + o + 8, 4);
            const uint32_t index = key & 0xFFFu;  // any modifier: the number above 12 bits is printed with the hit
            if (std::find(indices_.begin(), indices_.end(), index) == indices_.end()) continue;
            uint64_t next;
            memcpy(&next, data + o, 8);
            if (next != 0 && (next < 0x10000 || next > 0x7FFFFFFFFFFF)) continue;  // not a chain link
            uint32_t value;
            memcpy(&value, data + o + 12, 4);
            hits_.push_back({addr + o, key, value});
        }
    }
    struct Hit {
        uint64_t addr;
        uint32_t index, value;
    };
    const std::vector<Hit>& hits() const { return hits_; }

private:
    std::vector<uint32_t> indices_;
    std::vector<Hit> hits_;
};

static int AttrAnywhere(const Process& proc, const std::string& list) {
    std::vector<uint32_t> indices;
    std::stringstream ss(list);
    for (std::string piece; std::getline(ss, piece, ',');) indices.push_back(static_cast<uint32_t>(strtoul(piece.c_str(), nullptr, 10)));
    AttrKeyScan scan(indices);
    SharedSweep(proc, {&scan});
    std::map<std::pair<uint32_t, uint32_t>, int> histogram;  // (index, value) -> entries
    for (const auto& h : scan.hits()) ++histogram[{h.index, h.value}];  // index = the whole key
    std::print("{} entries\n", scan.hits().size());
    for (const auto& [key, count] : histogram) {
        float f;
        memcpy(&f, &key.second, 4);
        std::print("  key 0x{:08X} value {:>11} (0x{:08X}, f {:.3f}): {} entries\n", key.first, key.second, key.second, f, count);
    }
    return 0;
}

static int FindValues(const Process& proc, const std::string& list) {
    std::vector<uint32_t> values;
    std::stringstream ss(list);
    for (std::string piece; std::getline(ss, piece, ',');) values.push_back(static_cast<uint32_t>(strtoul(piece.c_str(), nullptr, 10)));
    if (values.size() < 2) {
        std::print(stderr, "--find-values needs at least two numbers, comma separated\n");
        return 1;
    }
    ValueClusterScan scan(values);
    SharedSweep(proc, {&scan});
    std::print("{} place(s) with at least {} of the {} numbers within 128 bytes of the first:\n", scan.hits().size(),
               values.size() - 1, values.size());
    for (const auto& h : scan.hits()) {
        std::print("  0x{:X}  {} of {}:", h.addr, h.matched, values.size());
        std::vector<uint8_t> buf(0x100);
        if (proc.Read(h.addr - 0x80, buf.data(), buf.size())) {
            for (size_t o = 0; o + 4 <= buf.size(); o += 4) {
                uint32_t w;
                memcpy(&w, buf.data() + o, 4);
                if (std::find(values.begin(), values.end(), w) != values.end()) std::print(" [{:+}]={}", static_cast<int>(o) - 0x80, w);
            }
        }
        std::print("\n");
        // the memory around it as rows of 6 words (24 bytes), the first number's row marked
        std::vector<uint8_t> around(0x480);
        if (proc.Read(h.addr - 0xF0, around.data(), around.size())) {
            for (size_t row = 0; row + 24 <= around.size(); row += 24) {
                std::print("    {:+4}:", static_cast<int>(row) - 0xF0);
                for (size_t k = 0; k < 24; k += 4) {
                    uint32_t w;
                    memcpy(&w, around.data() + row + k, 4);
                    std::print(" {:08X}", w);
                }
                std::print("\n");
            }
        }
    }
    return 0;
}

// --scenes: every self-consistent scene record in memory, grouped by world,
// with the block base each implies (diagnostics for the map prediction).
static int DumpScenes(const Process& proc, const std::filesystem::path& snoPath) {
    SceneCells cells;
    if (!cells.Load(snoPath.parent_path() / "scene_cells.bin")) {
        std::print(stderr, "cannot load scene_cells.bin\n");
        return 1;
    }
    SceneTable table;
    std::vector<std::pair<uint64_t, SceneRecord>> hits;
    table.Discover(proc, cells, true, &hits);
    std::sort(hits.begin(), hits.end(), [](const auto& l, const auto& r) {
        return l.second.world != r.second.world ? l.second.world < r.second.world : l.first < r.first;
    });
    std::print("{} scene record(s):\n", hits.size());
    for (const auto& [addr, s] : hits)
        std::print("  0x{:X} base 0x{:X} id {:08X} world {:08X} sno {:7} ({:.0f},{:.0f})-({:.0f},{:.0f})\n", addr,
                   addr - static_cast<uint64_t>(s.id & 0xFFFF) * kSceneStride, s.id, s.world, s.sno, s.x0, s.y0,
                   s.x1, s.y1);
    // Check of the game's own nav data: learn every scene asset in memory with an EMPTY table and compare with the file.
    SceneCells none;
    NavAssetScan nav(none);
    SharedSweep(proc, {&nav});
    const int learned = nav.Finish(proc, &none, true);
    int same = 0, differ = 0, absent = 0;
    for (const uint32_t sno : nav.Learned()) {
        const std::vector<CellRect>* mine = none.Find(sno);
        const std::vector<CellRect>* file = cells.Find(sno);
        if (file == nullptr) {
            ++absent;
            std::print("  scene {} is in memory but not in scene_cells.bin ({} cells)\n", sno, mine != nullptr ? mine->size() : 0);
        } else if (mine != nullptr && mine->size() == file->size() &&
                   memcmp(mine->data(), file->data(), mine->size() * sizeof(CellRect)) == 0) {
            ++same;
        } else {
            ++differ;
            std::print("  scene {} differs from scene_cells.bin\n", sno);
        }
    }
    std::print("from memory: {} scenes; identical to the file {}, different {}, not in the file {}\n", learned, same, differ, absent);
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);  // live output when piped (startup timing, logs)
    const char* attach = nullptr;
    const char* capture = nullptr;
    const char* scanFile = nullptr;
    const char* scanPat = nullptr;
    bool list = false;
    bool findPlayer = false;
    bool trackPlayer = false;
    bool publish = false;
    bool dumpActors = false;
    bool dumpItems = false, armoryScan = false, cubeScan = false;
    bool dumpStacks = false;
    bool dumpWallet = false;
    std::string findValues, attrAnywhere;
    bool dumpScenes = false;
    bool probeAffixes = false;
    bool playerAttribs = false;
    bool nearby = false;
    std::string nearbyAttrs;  // --nearby-attrs <part of the name>
    double nearbyRadius = 60.0;
    bool elitesLog = false, elitesAll = false;
    double logInterval = 1.0;
    const char* uiFilter = nullptr;
    const char* uiWatch = nullptr;  // --ui-watch <substring>
    double publishSeconds = 0;  // 0 = forever
    const char* listFilter = nullptr;
    const char* snoPath = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--list")) list = true;
        else if (!strcmp(argv[i], "--find-player")) findPlayer = true;
        else if (!strcmp(argv[i], "--track-player")) trackPlayer = true;
        else if (!strcmp(argv[i], "--publish")) publish = true;
        else if (!strcmp(argv[i], "--actors")) dumpActors = true;
        else if (!strcmp(argv[i], "--items")) dumpItems = true;
        else if (!strcmp(argv[i], "--armory-scan")) dumpItems = armoryScan = true;
        else if (!strcmp(argv[i], "--cube-scan")) dumpItems = cubeScan = true;
        else if (!strcmp(argv[i], "--stacks")) dumpStacks = true;
        else if (!strcmp(argv[i], "--wallet")) dumpWallet = true;
        else if (!strcmp(argv[i], "--find-values") && i + 1 < argc) findValues = argv[++i];
        else if (!strcmp(argv[i], "--attr-anywhere") && i + 1 < argc) attrAnywhere = argv[++i];
        else if (!strcmp(argv[i], "--scenes")) dumpScenes = true;
        else if (!strcmp(argv[i], "--affixes")) probeAffixes = true;
        else if (!strcmp(argv[i], "--player-attrs")) playerAttribs = true;
        else if (!strcmp(argv[i], "--nearby")) nearby = true;
        else if (!strcmp(argv[i], "--nearby-attrs") && i + 1 < argc) nearbyAttrs = argv[++i];
        else if (!strcmp(argv[i], "--elites-log")) elitesLog = true;
        else if (!strcmp(argv[i], "--elites-all")) elitesAll = true;
        else if (!strcmp(argv[i], "--interval") && i + 1 < argc) logInterval = std::clamp(atof(argv[++i]), 0.2, 30.0);
        else if (!strcmp(argv[i], "--radius") && i + 1 < argc) nearbyRadius = std::clamp(atof(argv[++i]), 5.0, 500.0);
        else if (!strcmp(argv[i], "--ui") && i + 1 < argc) uiFilter = argv[++i];
        else if (!strcmp(argv[i], "--ui-watch") && i + 1 < argc) uiWatch = argv[++i];
        else if (!strcmp(argv[i], "--sno") && i + 1 < argc) snoPath = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) publishSeconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--hz") && i + 1 < argc) g_publishHz = std::clamp(atof(argv[++i]), 5.0, 240.0);
        else if (!strcmp(argv[i], "--list-filter") && i + 1 < argc) {
            listFilter = argv[++i];
            list = true;
        }
        else if (!strcmp(argv[i], "--attach") && i + 1 < argc) attach = argv[++i];
        else if (!strcmp(argv[i], "--capture") && i + 1 < argc) capture = argv[++i];
        else if (!strcmp(argv[i], "--scan-file") && i + 1 < argc) scanFile = argv[++i];
        else if (!strcmp(argv[i], "--scan-pattern") && i + 1 < argc) scanPat = argv[++i];
        else if (!strcmp(argv[i], "--selftest")) return Selftest();
        else if (!strcmp(argv[i], "--marker-child")) return RunMarkerChild();
        else if (!strcmp(argv[i], "--help")) {
            std::print("see source header comment / README\n");
            return 0;
        }
    }

    if (scanFile != nullptr && scanPat != nullptr) {
        Pattern p;
        if (!Pattern::Parse(scanPat, &p)) {
            std::print(stderr, "bad pattern\n");
            return 1;
        }
        auto hits = ScanFile(p, scanFile, 0, 16);
        std::print("{} hit(s) in {}:\n", hits.size(), scanFile);
        for (uint64_t h : hits) std::print("  file offset 0x{:X}\n", static_cast<unsigned long long>(h));
        return 0;
    }

    if (list) {
        for (const auto& pr : Process::List(listFilter))
            std::print("{:6}  {}\n", static_cast<unsigned long>(pr.pid), pr.name.c_str());
        return 0;
    }

    if (attach != nullptr) {
        char* end = nullptr;
        unsigned long pid = strtoul(attach, &end, 10);
        auto proc = (end != attach && *end == '\0') ? Process::OpenByPid(static_cast<DWORD>(pid))
                                                    : Process::OpenByName(attach);
        if (!proc) {
            std::print(stderr, "cannot attach to '{}' (run as the same user; --list to check)\n",
                    attach);
            return 1;
        }
        std::print("attached pid {} ({})\n", static_cast<unsigned long>(proc->pid()),
               proc->name().c_str());
        auto mods = proc->Modules();
        std::print("{} modules:\n", mods.size());
        for (const auto& m : mods)
            std::print("  0x{:016X} {:8} KB  {}\n", static_cast<unsigned long long>(m.base),
                   static_cast<unsigned long long>(m.size >> 10), m.name.c_str());

        const std::filesystem::path sno = snoPath != nullptr ? std::filesystem::path(snoPath) : DefaultSnoPath();
        if (dumpActors) return DumpActors(*proc, sno);
        if (dumpItems) return DumpItems(*proc, sno, armoryScan, cubeScan);
        if (dumpStacks) return DumpStacks(*proc, sno);
        if (dumpWallet) return DumpWallet(*proc);
        if (!findValues.empty()) return FindValues(*proc, findValues);
        if (!attrAnywhere.empty()) return AttrAnywhere(*proc, attrAnywhere);
        if (dumpScenes) return DumpScenes(*proc, sno);
        if (probeAffixes) return ProbeAffixes(*proc, sno);
        if (elitesLog)
            return RecordElites(*proc, sno, publishSeconds > 0 ? publishSeconds : 600.0, nearbyRadius, logInterval, elitesAll);
        if (nearby) return WatchNearby(*proc, sno, publishSeconds > 0 ? publishSeconds : 120.0, nearbyRadius);
        if (!nearbyAttrs.empty())
            return WatchNearbyAttribs(*proc, sno, publishSeconds > 0 ? publishSeconds : 120.0, nearbyRadius, nearbyAttrs);
        if (playerAttribs) return WatchPlayerAttribs(*proc, sno, publishSeconds > 0 ? publishSeconds : 120.0);
        if (uiWatch != nullptr) {
            // --ui-watch <substring> [--seconds N]: poll the memory of the matching UI controls
            // and report which 4-byte fields change (and how often). A value that only ever
            // moves while a rift progresses is the progress field. Output: a diff stream, then
            // a per-field summary (first/last value as integer and float).
            const double secs = publishSeconds > 0 ? publishSeconds : 120.0;
            const auto infos = UiControls::List(*proc, uiWatch);
            std::print("watching {} control(s) matching '{}' for {:.0f} s (play the rift now)" "\n", infos.size(), uiWatch, secs);
            struct Stat { int changes = 0; uint32_t first = 0, last = 0; };
            std::map<std::pair<size_t, size_t>, Stat> stats;
            std::vector<std::vector<uint8_t>> prev(infos.size());
            const ULONGLONG t0 = GetTickCount64();
            while (GetTickCount64() - t0 < static_cast<ULONGLONG>(secs * 1000.0)) {
                const double t = static_cast<double>(GetTickCount64() - t0) / 1000.0;
                int printed = 0;
                for (size_t i = 0; i < infos.size(); ++i) {
                    std::vector<uint8_t> cur(0x1000);
                    if (!proc->Read(infos[i].address, cur.data(), cur.size())) continue;
                    if (!prev[i].empty()) {
                        for (size_t off = 0; off + 4 <= cur.size(); off += 4) {
                            uint32_t a, b;
                            memcpy(&a, &prev[i][off], 4);
                            memcpy(&b, &cur[off], 4);
                            if (a == b) continue;
                            Stat& st = stats[{i, off}];
                            if (st.changes++ == 0) st.first = a;
                            st.last = b;
                            float fb;
                            memcpy(&fb, &b, 4);
                            if (printed++ < 12) {
                                const std::string& p = infos[i].path;
                                std::print("t={:.2f} {} +0x{:X}: {:08X} -> {:08X} (f={:.4f})" "\n", t,
                                           p.size() > 60 ? p.substr(p.size() - 60) : p, off, a, b, fb);
                            }
                        }
                    }
                    prev[i] = std::move(cur);
                }
                Sleep(250);
            }
            std::print("--- summary: fields that changed 2..600 times ---" "\n");
            int lines = 0;
            for (const auto& [key, st] : stats) {
                if (st.changes < 2 || st.changes > 600 || lines++ >= 400) continue;
                float f0, f1;
                memcpy(&f0, &st.first, 4);
                memcpy(&f1, &st.last, 4);
                const std::string& p = infos[key.first].path;
                std::print("{}x {} +0x{:X}: {:08X} -> {:08X} (f {:.4f} -> {:.4f})" "\n", st.changes,
                           p.size() > 60 ? p.substr(p.size() - 60) : p, key.second, st.first, st.last, f0, f1);
            }
            return 0;
        }
        if (uiFilter != nullptr) {
            // --ui <substring>: live UI controls by path (find dialog/button paths)
            for (const UiControlInfo& c : UiControls::List(*proc, uiFilter))
                std::print("{} {} ({:.0f},{:.0f})-({:.0f},{:.0f}) {}\n", c.state.visible ? "VIS" : "   ",
                           c.state.animState, c.state.rect.x0, c.state.rect.y0, c.state.rect.x1, c.state.rect.y1,
                           c.path);
            return 0;
        }
        if (publish) return RunPublish(*proc, publishSeconds, sno);

        if (findPlayer || trackPlayer) {
            PlayerFindResult found;
            if (!PlayerTracker::Find(*proc, &found, true)) {
                std::print(stderr, "player not found (in menus? try again in-world)\n");
                return 1;
            }
            PlayerTracker tracker;
            tracker.setRecord(found.recordAddr);
            std::print("player @ (x={:.2f}, z={:.2f}, y={:.2f})  record=0x{:X}  votes={}/{}\n",
                   found.pos.x, found.pos.z, found.pos.y,
                   static_cast<unsigned long long>(found.recordAddr), found.clusterVotes,
                   found.totalValidHits);

            if (!trackPlayer) return 0;
            std::print("tracking - walk around; Ctrl+C to stop\n");
            PlayerPosition last = found.pos;
            int failures = 0;
            while (true) {
                Sleep(250);
                PlayerPosition p;
                if (tracker.ReadPosition(*proc, &p)) {
                    failures = 0;
                    const float moved = std::sqrt((p.x - last.x) * (p.x - last.x) +
                                                  (p.z - last.z) * (p.z - last.z));
                    if (moved > 0.5f) {
                        std::print("[{:7.1f}s] (x={:8.2f}, z={:8.2f}, y={:6.2f})  moved {:.1f}\n",
                               static_cast<double>(GetTickCount()) / 1000.0, p.x, p.z, p.y, moved);
                        last = p;
                    }
                } else if (++failures >= 5) {
                    std::print("record lost - rescanning...\n");
                    if (!PlayerTracker::Find(*proc, &found, false)) {
                        std::print(stderr, "rescan failed\n");
                        return 1;
                    }
                    tracker.setRecord(found.recordAddr);
                    last = found.pos;
                    failures = 0;
                }
            }
        }

        if (auto main = proc->FindModule(proc->name())) {
            std::print("\nresolving offsets against {} (0x{:X} + 0x{:X}):\n", main->name.c_str(),
                   static_cast<unsigned long long>(main->base),
                   static_cast<unsigned long long>(main->size));
            PrintOffsets(ResolveAll(*proc, *main));
        }
        if (capture != nullptr) return Capture(*proc, capture);
        return 0;
    }

    std::print("nothing to do - try --list, --attach <pid|name>, --scan-file, or --selftest\n");
    return 0;
}
