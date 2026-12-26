// Core unit tests — run via CTest. No game, no graphics: pure logic.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <print>
#include <vector>

#include "Check.h"
#include "AcdTable.h"
#include "Armory.h"
#include "Cube.h"
#include "CubeCraft.h"
#include "AttribTable.h"
#include "Boxes.h"
#include "PluginAssets.h"
#include "DisplayNames.h"
#include "Effects.h"
#include "ActorList.h"
#include "AobScanner.h"
#include "PlayerTracker.h"
#include "ReplayIO.h"
#include "SceneGen.h"
#include "SharedRing.h"
#include "Snapshot.h"
#include "BasesCache.h"
#include "InventoryPace.h"
#include "ItemReader.h"
#include "ItemSearch.h"
#include "ItemTags.h"
#include "Paths.h"
#include "Profiles.h"
#include "RiftTracker.h"
#include "Salvage.h"
#include "SceneCells.h"
#include "SceneTable.h"
#include "HostApi.h"
#include "MonsterAffixes.h"
#include "LuaPlugin.h"
#include "PluginSettings.h"
#include "Settings.h"
#include "SnapshotInterp.h"
#include "GroundEffects.h"
#include "PlayerStats.h"
#include "SnoTable.h"
#include "WalletTable.h"

using namespace d3hud;

static void TestSceneDeterminism() {
    SceneGen a(7), b(7);
    WorldSnapshot sa, sb;
    for (int i = 0; i < 50; ++i) {
        a.Generate(&sa);
        b.Generate(&sb);
        CHECK(memcmp(&sa, &sb, sizeof(WorldSnapshot)) == 0);
    }
    SceneGen c(8);
    c.Generate(&sa);
    CHECK(sa.frameIndex == 0);
}

static void TestSceneContents() {
    SceneGen s(1);
    WorldSnapshot snap;
    s.Generate(&snap);  // frame 0
    CHECK(snap.actorCount > 20);   // 12 trash + 8 champions + rare + 3 minions + boss + 3 static
    CHECK(snap.itemCount == 8);
    int unided = 0, ancient = 0;
    for (int i = 0; i < snap.itemCount; ++i) {
        if (!snap.items[i].identified) unided++;
        if (snap.items[i].ancient) ancient++;
    }
    CHECK(unided == 4);
    CHECK(ancient == 2);
    CHECK(snap.items[4].primal);
    CHECK(strcmp(snap.items[1].typeName, "Ring") == 0);
}

static void TestReplayRoundtrip() {
    const char* path = "test_replay.bin";
    SceneGen gen(42);
    {
        ReplayWriter w;
        CHECK(w.Open(path, 66.0f));
        WorldSnapshot snap;
        for (int i = 0; i < 60; ++i) {
            gen.Generate(&snap);
            w.Append(snap);
        }
        CHECK(w.count() == 60);
    }
    {
        ReplayReader r;
        CHECK(r.Open(path));
        CHECK(r.frameCount() == 60);
        CHECK(r.frameIntervalMs() == 66.0f);
        SceneGen gen2(42);
        WorldSnapshot snap, ref;
        for (uint32_t i = 0; i < r.frameCount(); ++i) {
            CHECK(r.Read(i, &snap));
            gen2.Generate(&ref);
            CHECK(memcmp(&snap, &ref, sizeof(WorldSnapshot)) == 0);
        }
        CHECK(!r.Read(60, &snap));  // out of range
    }
    remove(path);
}

static void TestWorldToMinimap() {
    Vec2 out, edge;
    const Vec2 player{0, 0};
    const Vec2 center{100, 100};

    CHECK(WorldToMinimap({10, 0}, player, 1.0f, center, 80.0f, &out));
    CHECK(out.x == 110.f && out.y == 100.f);

    CHECK(WorldToMinimap({0, 10}, player, 1.0f, center, 80.0f, &out));
    CHECK(out.x == 100.f && out.y == 90.f);   // north = up

    CHECK(WorldToMinimap({20, 0}, player, 2.0f, center, 80.0f, &out));  // scale
    CHECK(out.x == 110.f);

    CHECK(!WorldToMinimap({100, 0}, player, 1.0f, center, 80.0f, &out, &edge));
    CHECK(edge.x > 170.f && edge.x <= 176.f);  // clamped on the rim, east side
    CHECK(edge.y == 100.f);
}

static void TestAobScanner() {
    d3hud::Pattern p;
    CHECK(d3hud::Pattern::Parse("48 8B ?? ?? 05 C0", &p));
    CHECK(p.size() == 6);
    CHECK(p.mask[0] == 1 && p.mask[2] == 0 && p.mask[3] == 0 && p.mask[5] == 1);
    CHECK(!d3hud::Pattern::Parse("xyz", &p));
    CHECK(!d3hud::Pattern::Parse("", &p));

    const uint8_t buf[] = {0x00, 0x48, 0x8B, 0x11, 0x22, 0x05, 0xC0, 0x00,
                           0xFF, 0x48, 0x8B, 0xAB, 0xCD, 0x05, 0xC0};
    auto hits = d3hud::ScanBuffer(p, buf, sizeof(buf), 0x1000, 8);
    CHECK(hits.size() == 2);
    CHECK(hits[0] == 0x1001 && hits[1] == 0x1009);

    const uint8_t nearMiss[] = {0x48, 0x8B, 0x11, 0x22, 0x05, 0xC1};
    CHECK(d3hud::ScanBuffer(p, nearMiss, sizeof(nearMiss), 0, 4).empty());

    const char* path = "test_aob.bin";
    FILE* f = nullptr;
    fopen_s(&f, path, "wb");
    uint8_t pad[32] = {};
    fwrite(pad, 1, sizeof(pad), f);
    fwrite(buf, 1, sizeof(buf), f);
    fclose(f);
    auto fh = d3hud::ScanFile(p, path, 0x2000, 8);
    CHECK(fh.size() == 2);
    CHECK(fh[0] == 0x2000 + 33 && fh[1] == 0x2000 + 41);
    remove(path);
}

static void TestPickPlayerCluster() {
    using namespace d3hud;
    std::vector<ClusterInfo> clusters = {
        {362, 354, 362.89f, 353.08f, 11260, 238, 428, 0.04f},   // NPC crowd
        {374, 502, 374.86f, 502.84f, 15711, 2865, 1104, 0.07f}, // standing player
        {216, 840, 216.271f, 841.239f, 5051, 1, 5051, 1.0f},    // static anchor (excluded upstream)
        {786, 786, 786.1f, 786.1f, 1066, 142, 631, 0.59f},      // mesh diagonal (excluded upstream)
    };
    PlayerFindResult r = PickPlayerCluster(clusters);
    CHECK(r.clusterVotes == 1104);
    CHECK(r.pos.x == 374.86f && r.pos.z == 502.84f);

    PlayerFindResult empty = PickPlayerCluster({});
    CHECK(empty.clusterVotes == 0);
    CHECK(empty.recordAddr == 0);
}

static void TestSharedRing() {
    using namespace d3hud;
    SharedRing ring;
    CHECK(ring.Create(("Local\\D3HudRingTest" + std::to_string(GetCurrentProcessId())).c_str()));
    WorldSnapshot probe;
    CHECK(!ring.Poll(&probe));  // empty ring

    for (uint64_t i = 0; i < 40; ++i) {
        WorldSnapshot w;
        memset(&w, 0, sizeof(w));
        w.magic = 0x44573348;
        w.frameIndex = i;
        w.playerPos = {static_cast<float>(i), static_cast<float>(100 + i)};
        ring.Publish(w);
    }
    CHECK(ring.latestIndex() == 40);
    // catch-up contract: a late reader gets only the most recent kCapacity frames
    int seen = 0;
    uint64_t expect = 40 - SharedRing::kCapacity;
    WorldSnapshot out;
    while (ring.Poll(&out)) {
        CHECK(out.frameIndex == expect);  // in-order delivery after catch-up
        expect++;
        seen++;
    }
    CHECK(seen == static_cast<int>(SharedRing::kCapacity));
    CHECK(!ring.Poll(&out));  // drained
    ring.Close();
}

// Write an actor record as the current client lays it out (see ActorList.h).
static void PutActor(uint8_t* rec, uint32_t slot, uint32_t sno, float x, float z) {
    memset(rec, 0, kActorStride);
    const uint32_t id = 0xA8BB0000u | slot, acd = 0x8C000000u | slot, minus1 = 0xFFFFFFFF;
    const float rot[4] = {0.f, 0.f, 0.f, 1.f}, pos[3] = {x, z, 24.f};
    memcpy(rec + 0x00, &id, 4);
    memcpy(rec + 0x88, &acd, 4);
    memcpy(rec + 0x8C, &sno, 4);
    memcpy(rec + 0x90, &minus1, 4);
    memcpy(rec + 0xA0, rot, sizeof(rot));
    memcpy(rec + 0xB0, pos, sizeof(pos));
}

static void TestActorRecords() {
    std::vector<uint8_t> buf(4 * kActorStride + kActorHeaderBytes);
    PutActor(&buf[0], 8, 74706, 401.73f, 555.01f);
    PutActor(&buf[kActorStride], 9, 221524, 401.9f, 555.2f);
    const uint32_t freeId = 0xFFFFFFFF;
    memset(&buf[2 * kActorStride], 0, kActorStride);
    memcpy(&buf[2 * kActorStride], &freeId, 4);  // free slot 10

    RawActor a;
    CHECK(DecodeActor(&buf[0], 8, &a));
    CHECK(a.sno == 74706 && a.x == 401.73f && a.z == 555.01f && a.hasAcd());
    CHECK(std::fabs(a.heading) < 1e-6f);  // identity rotation
    CHECK(!DecodeActor(&buf[0], 7, &a));  // id index must match the slot
    CHECK(!DecodeActor(&buf[2 * kActorStride], 10, &a));  // free slot

    uint32_t slot = 0;
    CHECK(MatchesArraySignature(&buf[0], &slot) && slot == 8);  // slot 8 followed by 9
    CHECK(!MatchesArraySignature(&buf[kActorStride], &slot));    // 9 followed by free

    // monsters: real value at +0x90 - still a live actor (in-game regression)
    const uint32_t monsterField = 0x668E;
    memcpy(&buf[0x90], &monsterField, 4);
    CHECK(DecodeActor(&buf[0], 8, &a));
    CHECK(!MatchesArraySignature(&buf[0], &slot));  // but not a scan anchor
    // +0x250 is an activity/LOD state (5 = near the player), not a death flag:
    // a live monster next to the player must stay visible (in-game regression)
    const uint32_t nearState = 5;
    memcpy(&buf[0x250], &nearState, 4);
    CHECK(DecodeActor(&buf[0], 8, &a) && a.state == 5 && !a.dead);
    // death clears the acd link (alive -> dead F10 dumps, 10/10 monsters)
    const uint32_t noAcd = 0xFFFFFFFF;
    memcpy(&buf[0x88], &noAcd, 4);
    CHECK(DecodeActor(&buf[0], 8, &a) && a.dead);

    buf[0x0C] = 'X';  // non-empty name field -> not an actor record
    CHECK(!DecodeActor(&buf[0], 8, &a));
}

static void TestClassifyActor() {
    ActorKind k;
    const bool kAlive = false, kDead = true;
    CHECK(ClassifyActor("Player", "Demonhunter_Female", true, kAlive, &k) && k == ActorKind::Player);
    CHECK(ClassifyActor("Monster", "X1_LR_Boss_sniperAngel", true, kAlive, &k) && k == ActorKind::Boss);
    CHECK(ClassifyActor("Monster", "Goatman_Ranged_A", true, kAlive, &k) && k == ActorKind::Trash);
    CHECK(!ClassifyActor("Monster", "Skeleton_A", false, kDead, &k));  // corpse
    // town vendors contain "Unique" in their name but are not unique monsters
    CHECK(ClassifyActor("Monster", "A2_UniqueVendor_Miner_InTown_01", true, kAlive, &k) && k == ActorKind::Trash);
    CHECK(ClassifyActor("Monster", "Skeleton_Unique_Foo", true, kAlive, &k) && k == ActorKind::Boss);
    // rift progress orbs: their own kinds, with or without an ACD; the flippy effects are not actors we show
    CHECK(ClassifyActor("Item", "p1_normal_rifts_Orb", false, kAlive, &k) && k == ActorKind::RiftOrb);
    CHECK(ClassifyActor("Item", "Challenge_Rifts_Orb", true, kAlive, &k) && k == ActorKind::RiftOrb);
    CHECK(ClassifyActor("Item", "p1_tiered_rifts_Orb", false, kAlive, &k) && k == ActorKind::RiftOrbTiered);
    CHECK(!ClassifyActor("ClientEffect", "p1_tiered_rifts_Orb_flippy", true, kAlive, &k));
    CHECK(!ClassifyActor("Monster", "Generic_Proxy", true, kAlive, &k));
    CHECK(!ClassifyActor("Monster", "Hireling_Enchantress", true, kAlive, &k));
    CHECK(!ClassifyActor("Monster", "p75_cos_pet_AngelicDragon", true, kAlive, &k));
    // the area effects of elite affixes (TurboHUD's list) are ground effects, whatever their SNO kind and spelling
    CHECK(ClassifyActor("Monster", "x1_MonsterAffix_frozenPulse_monster", false, kAlive, &k) && k == ActorKind::GroundEffect);
    CHECK(!ClassifyActor("Monster", "x1_MonsterAffix_frozenPulse_monster", false, kDead, &k));
    CHECK(ClassifyActor("ServerProp", "monsterAffix_Desecrator_damage_AOE", false, kAlive, &k) && k == ActorKind::GroundEffect);
    CHECK(ClassifyActor("CustomBrain", "creepMobArm", false, kAlive, &k) && k == ActorKind::GroundEffect);
    CHECK(!ClassifyActor("ServerProp", "monsterAffix_Desecrator_telegraph", false, kAlive, &k));  // not one of them
    CHECK(!ClassifyActor("Monster", "Voiceover_FreedPrisoner", false, kAlive, &k));
    CHECK(!ClassifyActor("Monster", "P76_PortalSpawner_Graveyard_Act1", false, kAlive, &k));
    CHECK(ClassifyActor("Monster", "Unique_CaptainDaltyn_AdventureMode", false, kAlive, &k) && k == ActorKind::Boss);
    CHECK(ClassifyActor("Monster", "SkeletonArcher_A", false, kAlive, &k) && k == ActorKind::Trash);
    CHECK(ClassifyActor("Gizmo", "x1_LR_Shrine_Infinite_Casting", false, kAlive, &k) && k == ActorKind::Pylon);
    CHECK(ClassifyActor("Gizmo", "Shrine_Global_Blessed", false, kAlive, &k) && k == ActorKind::Shrine);
    CHECK(ClassifyActor("Gizmo", "a3dunRmpt_Chest_Rare", false, kAlive, &k) && k == ActorKind::Chest);
    CHECK(ClassifyActor("Gizmo", "p76_Portal_GraveyardAct1_SeasonTheme", false, kAlive, &k) && k == ActorKind::Portal);
    CHECK(!ClassifyActor("Gizmo", "x1_westm_Barrel_B", false, kAlive, &k));
    CHECK(!ClassifyActor("Gizmo", "a3dun_crater_st_Demon_ChainPylon", false, kAlive, &k));
    CHECK(ClassifyActor("ServerProp", "MarkerLocation_TieredRiftPylon", false, kAlive, &k) &&
          k == ActorKind::PylonSpawn);
    CHECK(ClassifyActor("Item", "Helm_DHF_norm_set_01", true, kAlive, &k) && k == ActorKind::GroundItem);
    CHECK(!ClassifyActor("ClientEffect", "anything", true, kAlive, &k));
    // the Oculus Ring / Altar of Rites circles, every colour variant (found with Reader --nearby)
    for (const char* dome : {"p2_itemPassive_unique_ring_017_dome", "p2_itemPassive_unique_ring_017_dome_blue",
                             "p2_itemPassive_unique_ring_017_dome_teal", "p2_itemPassive_unique_ring_017_dome_purple",
                             "p75_itemPassive_unique_ring_017_dome_purple_red"})
        CHECK(ClassifyActor("ClientEffect", dome, false, kAlive, &k) && k == ActorKind::GroundEffect);
    CHECK(!ClassifyActor("ClientEffect", "p2_itemPassive_unique_blizzconRing_fire_orbit", false, kAlive, &k));
    // the corpses a Necromancer can use, but not the effects of using them
    CHECK(ClassifyActor("Gizmo", "P6_Necro_Corpse_Flesh", true, kAlive, &k) && k == ActorKind::GroundEffect);
    CHECK(IsNecromancerCorpse("P6_Necro_Corpse_Flesh") && !IsNecromancerCorpse("P6_Necro_FakeCorpse"));
    CHECK(!ClassifyActor("ClientEffect", "p6_necro_corpseExplosion_explosion_blastWave", false, kAlive, &k));
}

static void TestAcdItemDecode() {
    std::vector<uint8_t> rec(kAcdStride, 0);
    auto put = [&rec](uint32_t off, uint32_t v) { memcpy(&rec[off], &v, 4); };
    put(0x00, 0x78920192);   // acd id, index 0x192 in its block
    put(0x90, 210851);       // actor SNO
    put(0xB4, 1638662964u);  // GBID
    put(0x124, 0);           // backpack
    put(0x128, 3);           // column
    put(0x12C, 2);           // row
    put(0x118, 0x77340006);  // world
    put(0x190, 1);           // unidentified (in-game: the unided dagger)
    AcdItemRecord r;
    CHECK(DecodeAcdItem(rec.data(), 0x192, &r));
    CHECK(r.worldId == 0x77340006);
    CHECK(r.sno == 210851 && r.gbid == 1638662964u && r.location == 0 && r.x == 3 && r.y == 2);
    CHECK(r.unidentified);
    put(0x190, 0);
    CHECK(DecodeAcdItem(rec.data(), 0x192, &r) && !r.unidentified);
    CHECK(!DecodeAcdItem(rec.data(), 0x193, &r));  // id index must match the slot
    put(0x00, 0xFFFFFFFF);
    CHECK(!DecodeAcdItem(rec.data(), 0x192, &r));  // free slot
}

// The map shown is that of the world the player is in, also while the one it left is still in memory.
static void TestScenesOfWorld() {
    constexpr uint32_t kTown = 0x77330005, kZone = 0x77340006;
    const std::vector<SceneRecord> all = {{1, kTown, 100, 0.f, 0.f, 240.f, 240.f}, {2, kTown, 101, 240.f, 0.f, 480.f, 240.f},
                                          {3, kZone, 200, 0.f, 0.f, 240.f, 240.f}};
    std::vector<SceneSnapshot> out;
    CHECK(ScenesOfWorld(all, kZone, {50.f, 50.f}, &out) && out.size() == 1 && out[0].sno == 200);
    CHECK(ScenesOfWorld(all, kTown, {50.f, 50.f}, &out) && out.size() == 2);
    CHECK(!ScenesOfWorld(all, 0x77360008, {50.f, 50.f}, &out) && out.empty());        // its scenes are not loaded yet
    CHECK(!ScenesOfWorld(all, kZone, {300.f, 50.f}, &out) && out.size() == 1);        // the tile below the player is missing
    CHECK(ScenesOfWorld(all, 0, {300.f, 50.f}, &out) && out.size() == 2);             // world not known: by position
    CHECK(!ScenesOfWorld(all, 0, {900.f, 900.f}, &out) && out.empty());
}

// Which of several players is ours: the one that holds the backpack, wherever the others stand.
static void TestLocalPlayer() {
    constexpr uint32_t kMe = 0x77910091, kOther = 0x77920092;
    auto item = [](uint32_t parent, int32_t location) {
        AcdItemRecord r;
        r.parentAcd = parent;
        r.location = location;
        return r;
    };
    // the equipped items of others and the gems in sockets do not count; nothing carried: not known
    CHECK(InventoryOwner({item(kOther, 1), item(kOther, 2), item(0x77A000A0, 20), item(0, 0), item(kNoAcd, 0), item(kMe, 0)}) == kMe);
    CHECK(InventoryOwner({item(kMe, 15)}) == kMe);
    CHECK(InventoryOwner({item(kOther, 1)}) == kNoAcd && InventoryOwner({}) == kNoAcd);

    RawActor me, other;
    me.acd = kMe;
    me.x = 110.f;
    me.z = 100.f;
    other.acd = kOther;  // stands where we were a moment ago
    other.x = other.z = 100.f;
    const Vec2 hint{100.f, 100.f};
    CHECK(PickLocalPlayer({&other, &me}, kMe, kOther, hint) == &me);        // also corrects an earlier wrong choice
    CHECK(PickLocalPlayer({&other, &me}, kNoAcd, kMe, hint) == &me);        // owner not read yet: stay with the same one
    CHECK(PickLocalPlayer({&me, &other}, 0x12340001, kMe, hint) == &me);    // owner of an earlier game
    CHECK(PickLocalPlayer({&me, &other}, kNoAcd, kNoAcd, hint) == &other);  // nothing known: the nearest
    CHECK(PickLocalPlayer({}, kMe, kMe, hint) == nullptr);
}

static void TestSnapshotInterp() {
    static WorldSnapshot a, b, out;  // large: keep off the stack
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.playerPos = {0.f, 0.f};
    b.playerPos = {10.f, -20.f};
    b.playerHeight = 4.f;
    a.actorCount = 1;
    a.actors[0].id = 42;
    a.actors[0].world = {100.f, 100.f};
    b.actorCount = 2;
    b.actors[0].id = 7;  // new actor: no previous position
    b.actors[0].world = {5.f, 5.f};
    b.actors[1].id = 42;  // moved actor, different index than in a
    b.actors[1].world = {110.f, 90.f};
    b.actors[1].height = -6.f;

    InterpolateSnapshot(a, b, 0.5f, &out);
    CHECK(out.playerPos.x == 5.f && out.playerPos.y == -10.f);
    CHECK(out.playerHeight == 2.f && out.actors[1].height == -3.f && HeightAbovePlayer(out.actors[1], out) == -5.f);
    CHECK(out.actorCount == 2);
    CHECK(out.actors[0].world.x == 5.f && out.actors[0].world.y == 5.f);       // taken as-is
    CHECK(out.actors[1].world.x == 105.f && out.actors[1].world.y == 95.f);    // matched by id
    InterpolateSnapshot(a, b, 3.f, &out);  // past the newest: no extrapolation
    CHECK(out.playerPos.x == 10.f && out.actors[1].world.x == 110.f);
    // heading takes the short way round (+170 deg -> -170 deg passes 180, not 0)
    a.playerHeading = 2.967f;
    b.playerHeading = -2.967f;
    InterpolateSnapshot(a, b, 0.5f, &out);
    CHECK(std::fabs(std::fabs(out.playerHeading) - 3.14159f) < 1e-3f);
}

static void TestMonsterQuality() {
    // values seen in-game: 3 blue Dark Berserkers = 1, hireling = 5, everything else 0
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 0) == ActorKind::Trash);
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 1) == ActorKind::Champion);
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 2) == ActorKind::Rare);
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 3) == ActorKind::Minion);
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 4) == ActorKind::Boss);
    CHECK(ApplyMonsterQuality(ActorKind::Trash, 7) == ActorKind::Boss);
    CHECK(ApplyMonsterQuality(ActorKind::Boss, 0) == ActorKind::Boss);  // name-based boss stays
    CHECK(ApplyMonsterQuality(ActorKind::Pylon, 1) == ActorKind::Pylon);  // only monsters change
}

static void TestSalvageRules() {
    CHECK(IsGearType("Ring") && IsGearType("Helm_Necromancer") && IsGearType("FistWeapon"));
    CHECK(!IsGearType("Gem") && !IsGearType("CraftingReagent") && !IsGearType("TieredRiftKey") &&
          !IsGearType("Book") && !IsGearType("Shard") && !IsGearType("UpgradeableJewel") && !IsGearType(""));
    CHECK(!IsGearType("Ringo"));  // whole-word / class-suffix matches only

    SafeArea safe;
    safe.Toggle(0, 0);
    safe.Toggle(9, 5);
    CHECK(safe.Has(0, 0) && safe.Has(9, 5) && !safe.Has(1, 0) && safe.Count() == 2);
    safe.Toggle(9, 5);
    CHECK(!safe.Has(9, 5) && !safe.Has(10, 0) && !safe.Has(-1, 0));

    ItemSnapshot it;
    it.location = kItemLocationBackpack;
    it.rarity = ItemRarity::Legendary;
    strcpy_s(it.typeName, "Boots");
    it.gridX = 0;
    it.gridY = 1;
    it.height = 2;
    strcpy_s(it.name, "Pox Faux");
    // worn piece with the same name: ancient/primal backpack dupes of it stay
    ItemSnapshot worn[1];
    worn[0] = ItemSnapshot();
    worn[0].location = 4;  // main hand
    strcpy_s(worn[0].name, "Pox Faux");
    const uint16_t n = 1;
    SalvageRules rules;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));
    safe.Toggle(0, 2);  // lower cell of the 2-tall item
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));
    safe.Toggle(0, 2);
    it.primal = true;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // primal of an equipped item
    it.primal = false;
    it.ancient = true;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // ancient of an equipped item
    it.ancient = false;
    it.identified = false;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));  // unided non-ancient goes
    it.identified = false, it.ancient = true;
    strcpy_s(it.name, "Fellshard Coy");  // ancient of something NOT worn
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));
    it.primal = true, it.ancient = false;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // but a primal stays, worn or not, unless the user says so
    rules.keepPrimal = false;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));
    rules.keepPrimal = true;
    it.primal = false;
    it.identified = true;
    strcpy_s(it.name, "Pox Faux");  // non-ancient dupe of worn gear goes
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));
    it.location = 3;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // equipped
    it.location = kItemLocationBackpack;
    it.rarity = ItemRarity::Unknown;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // never the unknown
    it.rarity = ItemRarity::Rare;
    strcpy_s(it.typeName, "Gem");
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));
    it.typeName[0] = '\0';
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));  // unknown type
    // no equipped set at all: everything outside the safe area goes
    it.ancient = true;
    strcpy_s(it.typeName, "Ring");
    strcpy_s(it.name, "Oculus Ring");
    CHECK(IsSalvageCandidate(it, safe, rules, nullptr, 0));
    rules.protectEquippedAncients = false;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));  // rule disabled

    // Armory loadouts: an item in one is kept, and so blocks "salvage all" of its quality
    it.armory = 1;
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));
    rules.protectArmory = false;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));  // rule disabled
    rules.protectArmory = true;
    it.armory = 0;
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));

    // the never-by-name list: part of the display name, any case, ';' between entries
    rules.neverNames = "Puzzle Ring;  oculus ";
    CHECK(!IsSalvageCandidate(it, safe, rules, worn, n));
    CHECK(WhyKept(it, safe, rules, worn, n) == KeepReason::NeverName);
    rules.neverNames = "Puzzle Ring; ;Stone of Jordan";
    CHECK(IsSalvageCandidate(it, safe, rules, worn, n));  // other names and empty entries change nothing
    CHECK(NameInList("puzzle ring", "Puzzle Ring"));
    CHECK(!NameInList("", "Puzzle Ring") && !NameInList(";", "Puzzle Ring") && !NameInList("Puzzle", ""));
    rules.neverNames.clear();

    // rarity mask, ancient/primal keeps, never-salvage families
    ItemSnapshot g;
    g.location = kItemLocationBackpack;
    g.gridX = 5;  // outside the safe cells above
    g.rarity = ItemRarity::Rare;
    strcpy_s(g.typeName, "Boots");
    strcpy_s(g.name, "Plain Boots");
    SalvageRules r2;
    CHECK(IsSalvageCandidate(g, safe, r2, nullptr, 0));
    r2.rarityMask &= ~(1u << static_cast<int>(ItemRarity::Rare));
    CHECK(!IsSalvageCandidate(g, safe, r2, nullptr, 0));  // rares excluded
    g.rarity = ItemRarity::Legendary;
    CHECK(IsSalvageCandidate(g, safe, r2, nullptr, 0));
    r2 = SalvageRules();
    r2.keepAncient = true;
    g.ancient = true;
    CHECK(!IsSalvageCandidate(g, safe, r2, nullptr, 0));
    g.ancient = false;
    r2 = SalvageRules();
    r2.keepPrimal = true;
    g.primal = true;
    CHECK(!IsSalvageCandidate(g, safe, r2, nullptr, 0));
    g.primal = false;
    CHECK(IsSalvageCandidate(g, safe, r2, nullptr, 0));
    r2 = SalvageRules();
    r2.neverFamilies = 1u << GearFamily("Boots");
    CHECK(!IsSalvageCandidate(g, safe, r2, nullptr, 0));
    strcpy_s(g.typeName, "Ring");
    CHECK(IsSalvageCandidate(g, safe, r2, nullptr, 0));  // only boots are protected
    CHECK(GearFamily("Helm_Necromancer") == GearFamily("Helm") && GearFamily("Ring") != GearFamily("Amulet"));
    CHECK(GearFamily("Axe2H") == GearFamily("Sword") && GearFamily("Axe2H") == kGearFamilyCount - 1);
}

// Each rule says why it keeps an item, which is what the Items panel shows.
static void TestKeepReasons() {
    SafeArea safe;
    safe.Toggle(0, 0);
    SalvageRules rules;
    rules.keepAncient = true;
    rules.rarityMask &= ~(1u << static_cast<int>(ItemRarity::Magic));
    rules.neverFamilies = 1u << GearFamily("Amulet");
    rules.neverNames = "puzzle";
    ItemSnapshot worn;
    worn.location = 11;
    strcpy_s(worn.name, "Oculus Ring");
    ItemSnapshot ring;
    ring.location = kItemLocationBackpack;
    ring.gridX = 5;
    ring.rarity = ItemRarity::Legendary;
    strcpy_s(ring.typeName, "Ring");
    strcpy_s(ring.name, "Oculus Ring");
    const auto why = [&](auto&& change, bool keepAncient = true) {
        ItemSnapshot it = ring;
        change(it);
        SalvageRules r = rules;
        r.keepAncient = keepAncient;
        const KeepReason reason = WhyKept(it, safe, r, &worn, 1);
        CHECK((reason == KeepReason::None) == IsSalvageCandidate(it, safe, r, &worn, 1));
        return reason;
    };
    CHECK(why([](ItemSnapshot&) {}) == KeepReason::None);
    CHECK(why([](ItemSnapshot& it) { it.location = kItemLocationStash; }) == KeepReason::NotInBackpack);
    CHECK(why([](ItemSnapshot& it) { it.rarity = ItemRarity::Unknown; }) == KeepReason::NotRead);
    CHECK(why([](ItemSnapshot& it) { it.bonus = 1; }) == KeepReason::NotGear);
    CHECK(why([](ItemSnapshot& it) { strcpy_s(it.typeName, "Gem"); }) == KeepReason::NotGear);
    CHECK(why([](ItemSnapshot& it) { it.gridX = 0; }) == KeepReason::SafeArea);
    CHECK(why([](ItemSnapshot& it) { strcpy_s(it.typeName, "Amulet"); }) == KeepReason::NeverType);
    CHECK(why([](ItemSnapshot& it) { strcpy_s(it.name, "Puzzle Ring"); }) == KeepReason::NeverName);
    CHECK(why([](ItemSnapshot& it) { it.rarity = ItemRarity::Magic; }) == KeepReason::Quality);
    CHECK(why([](ItemSnapshot& it) { it.primal = it.ancient = 1; }) == KeepReason::Primal);
    CHECK(why([](ItemSnapshot& it) { it.ancient = 1; }) == KeepReason::Ancient);
    CHECK(why([](ItemSnapshot& it) { it.ancient = 1; }, false) == KeepReason::Equipped);
    CHECK(why([](ItemSnapshot& it) { it.armory = 1; }) == KeepReason::Armory);
    for (int r = 0; r <= static_cast<int>(KeepReason::Armory); ++r) CHECK(strcmp(KeepReasonText(static_cast<KeepReason>(r)), "?") != 0);
    CHECK(VerdictOf(KeepReason::None) == SalvageVerdict::Junk && VerdictOf(KeepReason::Primal) == SalvageVerdict::Keep);
    CHECK(VerdictOf(KeepReason::NotInBackpack) == SalvageVerdict::Unknown && VerdictOf(KeepReason::NotRead) == SalvageVerdict::Unknown);
}

extern "C" int HostApiCCheck(void);

// The C API mirrors a few engine enums by number; plugins depend on those values.
static void TestMonsterAffixes() {
    static_assert(kMonsterAffixCount == 30, "the game's MonsterAffixes table has 30 entries");
    for (size_t i = 0; i < kMonsterAffixCount; ++i) {
        const MonsterAffixInfo& a = kMonsterAffixes[i];
        CHECK(a.gbid != 0 && a.key[0] != '\0' && a.name[0] != '\0');
        CHECK(FindMonsterAffix(a.gbid) == &a);
        for (size_t j = 0; j < i; ++j) CHECK(kMonsterAffixes[j].gbid != a.gbid && strcmp(kMonsterAffixes[j].key, a.key) != 0);
    }
    CHECK(FindMonsterAffix(1799201764) != nullptr && strcmp(FindMonsterAffix(1799201764)->name, "Health Link") == 0);
    CHECK(FindMonsterAffix(0) == nullptr && FindMonsterAffix(12345) == nullptr);
}

static void TestAffixMask() {
    // an ACD record of a champion as measured live: the list starts at +0x1E4 (an elite marker that is not one of the
    // 30, then four affixes, then empty slots)
    uint32_t words[0x3C0 / 4] = {};
    words[0x1E4 / 4] = 0x371E75AA;
    words[0x1E8 / 4] = 1905614711;  // Orbiter
    words[0x1EC / 4] = 3855260060u;  // Fire Chains
    words[0x1F0 / 4] = 2206426855u;  // Knockback
    words[0x1F4 / 4] = 4131130388u;  // Frozen
    words[0x1F8 / 4] = words[0x1FC / 4] = words[0x200 / 4] = 0xFFFFFFFFu;
    const uint32_t mask = AffixMaskFromAcdWords(words, std::size(words));
    const uint32_t expected = (1u << FindMonsterAffixIndex(1905614711)) | (1u << FindMonsterAffixIndex(3855260060u)) |
                              (1u << FindMonsterAffixIndex(2206426855u)) | (1u << FindMonsterAffixIndex(4131130388u));
    CHECK(mask == expected);
    CHECK(AffixMaskFromAcdWords(words, 4) == 0);  // a record too short to hold the list
    words[0x1E8 / 4] = 0;
    CHECK(AffixMaskFromAcdWords(words, std::size(words)) != expected);
    // ids elsewhere in the record do not count
    uint32_t other[0x3C0 / 4] = {};
    other[0x100 / 4] = 1905614711;
    CHECK(AffixMaskFromAcdWords(other, std::size(other)) == 0);
    CHECK(FindMonsterAffixIndex(0xFFFFFFFFu) == -1 && FindMonsterAffixIndex(3775118) == 0);
}

static void TestHostApi() {
    static_assert(D3H_ACTOR_PLAYER == static_cast<int>(ActorKind::Player));
    static_assert(D3H_ACTOR_PORTAL == static_cast<int>(ActorKind::Portal));
    static_assert(D3H_ACTOR_RIFT_ORB_TIERED == static_cast<int>(ActorKind::RiftOrbTiered));
    static_assert(D3H_ACTOR_GROUND_EFFECT == static_cast<int>(ActorKind::GroundEffect));
    static_assert(D3H_RARITY_LEGENDARY == static_cast<int>(ItemRarity::Legendary));
    static_assert(D3H_RARITY_SET == static_cast<int>(ItemRarity::Set));
    static_assert(D3H_VERDICT_JUNK == static_cast<int>(SalvageVerdict::Junk));
    static_assert(D3H_VERDICT_CHECK == static_cast<int>(SalvageVerdict::Check));
    static_assert(D3H_NAME_LEN == kNameLen);
    static_assert(D3H_FLAG_ANCIENT == kItemFlagAncient && D3H_FLAG_PRIMAL == kItemFlagPrimal &&
                  D3H_FLAG_BONUS == kItemFlagBonus && D3H_FLAG_UNIDENTIFIED == kItemFlagUnidentified &&
                  D3H_FLAG_USED == kActorFlagUsed);
    CHECK(HostApiCCheck() == D3H_API_VERSION);  // the header compiles as C and D3H_HOST_HAS works

    // an older host without the last function is detected
    d3h_host old{};
    old.size = static_cast<uint32_t>(offsetof(d3h_host, set_salvage_policy));
    CHECK(D3H_HOST_HAS(&old, register_hotkey) && !D3H_HOST_HAS(&old, set_salvage_policy));
}

static void TestSettingsTable() {
    enum class Shape : uint8_t { A, B, C };
    bool on = true;
    int n = 5;
    float f = 1.5f;
    uint32_t rgb = 0x102030;
    uint64_t mask = 0;
    Shape shape = Shape::A;
    SettingsTable t;
    t.Comment("first section");
    t.Add("on", on);
    t.Add("n", n, 0, 10);
    t.Add("f", f, 0.f, 2.f, 3);
    t.Add("rgb", rgb, 0u, 0xFFFFFFu);
    t.AddHex64("mask", mask, 0xFFull);
    t.Add("shape", shape, Shape::A, Shape::C);
    t.Alias("oldOn", "on");
    CHECK(t.size() == 6);

    // text round trip
    const std::string saved = t.SaveText();
    CHECK(saved.starts_with("# first section\non=1\n"));
    on = false; n = 0; f = 0.f; rgb = 0; mask = 0; shape = Shape::C;
    CHECK(t.LoadText(saved) == 6);
    CHECK(on && n == 5 && f == 1.5f && rgb == 0x102030 && shape == Shape::A);

    // clamping, spaces, comments, CRLF, unknown keys, junk values, aliases, hex masks
    CHECK(t.LoadText("# n=3\r\n n = 99 \r\nf=-4\nmissing=1\nshape=text\nrgb=1e30\nmask=1ff\noldOn=0\nnoequals\n") == 5);
    CHECK(n == 10 && f == 0.f && rgb == 0xFFFFFFu && mask == 0xFF && !on && shape == Shape::A);
    CHECK(t.LoadText("shape=7") == 1 && shape == Shape::C);
    CHECK(!t.Has("oldOn") || t.Has("on"));

    CHECK((SettingsTable::KeysOf("# n=3\r\n n = 99 \r\n\nnoequals\nplugin.a.b=1=2\nlast=") == std::vector<std::string>{"n", "plugin.a.b", "last"}));
    CHECK(SettingsTable::KeysOf("").empty());

    // a text field: kept as typed (inner spaces, ';'), trimmed at the ends, one line, cut at its limit
    std::string words = "Puzzle Ring; Stone";
    SettingsTable ts;
    ts.AddString("words", words, 8);
    CHECK(ts.SaveText() == "words=Puzzle Ring; Stone\n");
    CHECK(ts.LoadText("words =  Puzzle Ring; Stone  \n") == 1 && words == "Puzzle R");
    words = "a\nb";
    CHECK(ts.SaveText() == "words=a b\n");
    CHECK(ts.LoadText("words=") == 1 && words.empty());

    // file round trip, unicode folder
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / L"d3hud_settings_é日";
    fs::create_directories(dir);
    n = 7;
    CHECK(t.Save(dir / L"s.ini"));
    n = 0;
    CHECK(t.Load(dir / L"s.ini") && n == 7);
    CHECK(!t.Load(dir / L"missing.ini"));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// ---- plugins: settings store, Lua sandbox, the time tracker plugin ----------------------------------

namespace fake {
struct Sub { d3h_event_fn fn; void* user; };
struct Page { std::string id, title, group; d3h_draw_fn draw; void* user; };
struct State {
    PluginSettings settings;
    std::vector<std::pair<int32_t, Sub>> subs;
    std::vector<Page> pages;
    std::vector<std::string> logs, drawn, lines, tips;
    std::string press;  // the fake ui answers a button whose label contains this with a click
    std::vector<d3h_actor> actors;
    std::vector<d3h_effect> effects;
    d3h_wallet wallet{};
    d3h_cube cube{};
    d3h_player player{};
    std::vector<d3h_skill> skills;
    d3h_health health{};
    std::vector<d3h_passive> passives;
    struct Box { std::string id, title; d3h_box_fn draw; void* user; d3h_box_desc desc; d3h_vec2 size{}; };
    std::vector<Box> boxes;
    std::vector<std::string> imageNames;  // load_image: id = index + 1 (a name loads once)
    struct ImageDraw { int32_t layer, image; d3h_rect rect; d3h_color tint; };
    std::vector<ImageDraw> imagesDrawn;
    std::vector<d3h_rect> rects;
    struct Segment { d3h_vec2 a, b; d3h_color color; float thickness; };
    std::vector<Segment> segments;  // draw_line
    std::vector<Page> panels;
    size_t checkboxes = 0, swatches = 0;  // widgets a page drew
    d3h_frame frame{};
    int comboPick = 0;  // 0 = leave the combo alone, else the 1-based index to choose
    void Reset() { *this = State(); frame.size = sizeof(frame); frame.rift_timer_fraction = -1.f; frame.hovered_item = -1; }
};
State g;

std::string Key(const char* k) { return *CurrentPluginName() + "." + k; }

void Log(int32_t, const char* m) { g.logs.emplace_back(m); }
void GetFrame(d3h_frame* out) {
    *out = g.frame;
    out->actor_count = static_cast<uint32_t>(g.actors.size());
    out->effect_count = static_cast<uint32_t>(g.effects.size());
    out->skill_count = static_cast<uint32_t>(g.skills.size());
    out->passive_count = static_cast<uint32_t>(g.passives.size());
}
d3h_bool GetPassive(uint32_t i, d3h_passive* out) {
    if (i >= g.passives.size()) return 0;
    *out = g.passives[i];
    return 1;
}
d3h_bool GetPlayer(d3h_player* out) {
    *out = g.player;
    out->size = sizeof(*out);
    return 1;
}
d3h_bool GetSkill(uint32_t i, d3h_skill* out) {
    if (i >= g.skills.size()) return 0;
    *out = g.skills[i];
    return 1;
}
d3h_bool GetHealth(d3h_health* out) {
    *out = g.health;
    out->size = sizeof(*out);
    return 1;
}
d3h_bool GetEffect(uint32_t i, d3h_effect* out) {
    if (i >= g.effects.size()) return 0;
    *out = g.effects[i];
    return 1;
}
d3h_bool GetCube(d3h_cube* out) {
    *out = g.cube;
    out->size = sizeof(*out);
    return 1;
}
d3h_bool GetWallet(d3h_wallet* out) {
    *out = g.wallet;
    out->size = sizeof(*out);
    return 1;
}
d3h_bool GetActor(uint32_t i, d3h_actor* out) {
    if (i >= g.actors.size()) return 0;
    *out = g.actors[i];
    return 1;
}
d3h_bool WorldToScreen(d3h_vec2 w, float dz, d3h_vec2* out) {
    if (w.x < 0) return 0;  // "off screen"
    *out = {w.x, w.y - dz};  // higher up in the world is higher up on the screen
    return 1;
}
void DrawRect(int32_t, d3h_rect r, d3h_color, d3h_bool, float) { g.rects.push_back(r); }
void DrawLine(int32_t, d3h_vec2 a, d3h_vec2 b, d3h_color c, float t) { g.segments.push_back({a, b, c, t}); }
d3h_vec2 TextSize(const char* t, float scale) { return {7.f * scale * static_cast<float>(strlen(t)), 13.f * scale}; }
d3h_bool RegisterPanel(const d3h_panel_desc* d) {
    g.panels.push_back({d->id, d->title, "", d->draw, d->user});
    return 1;
}
void Subscribe(int32_t type, d3h_event_fn fn, void* user) { g.subs.push_back({type, {fn, user}}); }
void DrawText(int32_t, d3h_vec2, d3h_color, const char* t, float) { g.drawn.emplace_back(t); }
// like the real host: a plain name.png only, one id per name; "missing.png" is a file that does not exist
d3h_bool LoadImage(const char* name, d3h_image* out) {
    if (!IsPlainImageName(name) || std::string(name) == "missing.png") return 0;
    auto it = std::find(g.imageNames.begin(), g.imageNames.end(), name);
    if (it == g.imageNames.end()) it = g.imageNames.insert(g.imageNames.end(), name);
    out->id = static_cast<int32_t>(it - g.imageNames.begin()) + 1;
    out->width = 48;
    out->height = 32;
    return 1;
}
void DrawImage(int32_t layer, int32_t image, d3h_rect r, d3h_color tint) { g.imagesDrawn.push_back({layer, image, r, tint}); }
d3h_bool RegisterBox(const d3h_box_desc* d) {
    g.boxes.push_back({d->id, d->title, d->draw, d->user, *d, {}});
    return 1;
}
// what the host does once per drawn frame: every box gets its corner (the default one here) and says how much room it took
void DrawBoxes() {
    for (State::Box& b : g.boxes) {
        b.size = {0.f, 0.f};
        b.draw({b.desc.default_x * g.frame.screen_w, b.desc.default_y * g.frame.screen_h}, &b.size, b.user);
    }
}
d3h_bool RegisterPage(const d3h_page_desc* d) {
    g.pages.push_back({d->id, d->title, d->group, d->draw, d->user});
    return 1;
}
d3h_bool Define(const d3h_setting_desc* d) { return g.settings.Define(*CurrentPluginName(), *d); }
d3h_bool GetBool(const char* k, d3h_bool* o) { double v; if (!g.settings.GetNumber(Key(k), v)) return 0; *o = v != 0; return 1; }
d3h_bool GetInt(const char* k, int32_t* o) { double v; if (!g.settings.GetNumber(Key(k), v)) return 0; *o = static_cast<int32_t>(v); return 1; }
d3h_bool GetFloat(const char* k, float* o) { double v; if (!g.settings.GetNumber(Key(k), v)) return 0; *o = static_cast<float>(v); return 1; }
d3h_bool GetColor(const char* k, d3h_color* o) { double v; if (!g.settings.GetNumber(Key(k), v)) return 0; *o = static_cast<d3h_color>(v); return 1; }
d3h_bool GetString(const char* k, char* o, size_t n) {
    std::string v;
    if (!g.settings.GetString(Key(k), v) || n == 0) return 0;
    strncpy_s(o, n, v.c_str(), _TRUNCATE);
    return 1;
}
d3h_bool SetValue(const char* k, double v) { (void)g.settings.SetNumber(Key(k), v); return 1; }
d3h_bool SetString(const char* k, const char* v) { (void)g.settings.SetString(Key(k), v); return 1; }

d3h_host MakeHost() {
    d3h_host h{};
    h.size = sizeof(h);
    h.api_version = D3H_API_VERSION;
    h.log = Log; h.get_frame = GetFrame; h.get_actor = GetActor; h.get_effect = GetEffect; h.get_wallet = GetWallet; h.get_cube = GetCube; h.get_player = GetPlayer; h.get_skill = GetSkill; h.get_health = GetHealth; h.get_passive = GetPassive; h.subscribe = Subscribe; h.draw_text = DrawText;
    h.world_to_screen = WorldToScreen; h.draw_rect = DrawRect; h.draw_line = DrawLine; h.register_panel = RegisterPanel;
    h.text_size = TextSize;
    h.register_box = RegisterBox; h.load_image = LoadImage; h.draw_image = DrawImage; h.register_page = RegisterPage; h.define_setting = Define; h.get_bool = GetBool; h.get_int = GetInt;
    h.get_float = GetFloat; h.get_color = GetColor; h.get_string = GetString; h.set_value = SetValue; h.set_string = SetString;
    return h;
}

// A ui that records the text and answers the combo with g.comboPick.
void UText(const char* t) { g.lines.emplace_back(t); }
void UTextColored(d3h_color, const char* t) { g.lines.emplace_back(t); }
d3h_bool UHovered() { return 1; }
void UTooltip(const char* t) { g.tips.emplace_back(t); }
void UNone() {}
d3h_bool UCombo(const char*, int32_t* idx, const char*) {
    if (g.comboPick == 0) return 0;
    *idx = g.comboPick - 1;
    return 1;
}
d3h_bool UInput(const char*, char*, size_t) { return 0; }
d3h_bool UButton(const char* label) { return !g.press.empty() && strstr(label, g.press.c_str()) != nullptr; }
d3h_bool UCheckbox(const char*, d3h_bool*) { ++g.checkboxes; return 0; }
d3h_bool UColor(const char*, d3h_color*) { ++g.swatches; return 0; }
d3h_ui MakeUi() {
    d3h_ui u{};
    u.size = sizeof(u);
    u.text = UText; u.text_colored = UTextColored; u.is_item_hovered = UHovered; u.tooltip = UTooltip; u.text_disabled = UText; u.separator = UNone; u.separator_text = UText;
    u.same_line = UNone; u.spacing = UNone; u.button = UButton; u.checkbox = UCheckbox; u.combo = UCombo;
    u.input_text = UInput; u.color_edit = UColor;
    return u;
}

void Fire(int32_t type, int32_t index = -1, int64_t value = 0, const char* text = nullptr) {
    d3h_event ev{sizeof(ev), type, index, value, text};
    for (const auto& s : std::vector<std::pair<int32_t, Sub>>(g.subs))
        if (s.first == type) s.second.fn(&ev, s.second.user);
}
void DrawPages() {
    const d3h_ui ui = MakeUi();
    for (const Page& p : g.pages) p.draw(&ui, p.user);
}
void DrawPanels() {
    const d3h_ui ui = MakeUi();
    for (const Page& p : g.panels) p.draw(&ui, p.user);
}
d3h_actor Actor(int32_t kind, float x, float hp, const char* name, uint32_t affixes = 0) {
    d3h_actor a{};
    a.affix_mask = affixes;
    a.size = sizeof(a);
    a.kind = kind;
    a.pos = {x, 5.f};
    a.hp_fraction = hp;
    a.hp_current = hp > 0 ? hp * 1000.f : 0.f;
    a.hp_max = hp >= 0 ? 1000.f : 0.f;
    strncpy_s(a.name, sizeof(a.name), name, _TRUNCATE);
    return a;
}
}  // namespace fake

static std::filesystem::path WritePlugin(const std::filesystem::path& root, const char* folder, const std::string& mainLua,
                                         const char* manifest = "return { name = 'testplugin', version = '1', api = 1 }") {
    namespace fs = std::filesystem;
    const fs::path dir = root / folder;
    fs::create_directories(dir);
    File m = OpenFile(dir / L"plugin.lua", L"wb");
    fwrite(manifest, 1, strlen(manifest), m);
    File s = OpenFile(dir / L"main.lua", L"wb");
    fwrite(mainLua.data(), 1, mainLua.size(), s);
    return dir;
}

// ---- effects: buffs and cooldowns from the player's attributes ---------------------------------------

static AttribEntry Attr(uint32_t index, uint32_t sno, uint32_t value) { return {index, sno, value}; }

static void TestEffects() {
    // channeling pylon in slot 0 (60 s), cheat death cooldown buff: slot 1 expired (zeroed) and slot 3 running,
    // a potion on cooldown, a skill whose cooldown is idle (sentinels), and noise
    std::vector<AttribEntry> a = {
        Attr(kAttrBuffStartTick, 266258, 74518), Attr(kAttrBuffEndTick, 266258, 78118), Attr(kAttrBuffCount, 266258, 1),
        Attr(kAttrBuffStartTick + 1, 485530, 0), Attr(kAttrBuffEndTick + 1, 485530, 0), Attr(kAttrBuffCount + 1, 485530, 0),
        Attr(kAttrBuffStartTick + 3, 485530, 58254), Attr(kAttrBuffEndTick + 3, 485530, 58344), Attr(kAttrBuffCount + 3, 485530, 2),
        // Vengeance-like: the same buff in three more icon slots (identical times = one effect), and a power with a
        // second, different buff in another slot (two effects)
        Attr(kAttrBuffStartTick + 1, 266258, 74518), Attr(kAttrBuffEndTick + 1, 266258, 78118), Attr(kAttrBuffCount + 1, 266258, 1),
        Attr(kAttrBuffStartTick + 2, 266258, 74518), Attr(kAttrBuffEndTick + 2, 266258, 78118), Attr(kAttrBuffCount + 2, 266258, 1),
        Attr(kAttrBuffStartTick + 5, 485530, 58300), Attr(kAttrBuffEndTick + 5, 485530, 65500), Attr(kAttrBuffCount + 5, 485530, 1),
        Attr(kAttrPowerCooldown, 30211, 77320), Attr(kAttrPowerCooldownStart, 30211, 75520),
        Attr(kAttrPowerCooldown, 130695, kCooldownIdleFinish), Attr(kAttrPowerCooldownStart, 130695, kCooldownIdleStart),
        {115, kAttribNoModifier, 1234},  // an attribute without a modifier
        Attr(100, 130695, 5),            // another attribute of a power
    };
    std::vector<EffectSnapshot> fx;
    ExtractEffects(a, &fx);
    CHECK(fx.size() == 4);
    CHECK(fx[0].sno == 266258 && fx[0].kind == EffectKind::Buff && fx[0].slot == 0 && fx[0].count == 1);  // slots 1, 2 merged
    CHECK(fx[0].startTick == 74518 && fx[0].endTick == 78118);
    CHECK(fx[1].sno == 485530 && fx[1].slot == 3 && fx[1].count == 2);  // the zeroed slot 1 is gone
    CHECK(fx[2].sno == 485530 && fx[2].slot == 5 && fx[2].endTick == 65500);  // different times: its own effect
    CHECK(fx[3].sno == 30211 && fx[3].kind == EffectKind::Cooldown && fx[3].startTick == 75520 && fx[3].endTick == 77320);

    // times as of a tick
    const EffectTimes t = TimesOf(fx[0], 74518 + 600);
    CHECK(t.duration == 60.f && std::fabs(t.elapsed - 10.f) < 1e-3f && std::fabs(t.remaining - 50.f) < 1e-3f);
    const EffectTimes late = TimesOf(fx[0], 90000);
    CHECK(late.remaining == 0.f && late.elapsed == 60.f);

    // the tick of a frame: extrapolated from a recent snapshot only
    CHECK(TickAtTime(-1, 0, 100) < 0);
    CHECK(TickAtTime(1000, 5000, 5100) == 1006.0);
    CHECK(TickAtTime(1000, 5000, 9000) == 1000.0);  // stale snapshot: no extrapolation
    CHECK(TickAtTime(1000, 5000, 100) == 1000.0);   // other clock (a replay)

    // the cap
    std::vector<AttribEntry> many;
    for (uint32_t i = 0; i < 300; ++i) {
        many.push_back(Attr(kAttrBuffStartTick, 1000 + i, 1));
        many.push_back(Attr(kAttrBuffEndTick, 1000 + i, 100));
        many.push_back(Attr(kAttrBuffCount, 1000 + i, 1));
    }
    ExtractEffects(many, &fx);
    CHECK(fx.size() == static_cast<size_t>(kMaxEffects));
}

static void TestGameClock() {
    auto buff = [](uint32_t sno, int32_t start, int32_t end) {
        EffectSnapshot e;
        e.sno = sno;
        e.startTick = start;
        e.endTick = end;
        return e;
    };
    GameClock c;
    CHECK(!c.valid() && c.Tick(0) < 0);
    // first poll: the newest start is the best lower bound there is
    std::vector<EffectSnapshot> fx = {buff(1, 1000, 5000), buff(2, 1200, 9000)};
    c.Update(0, fx.data(), fx.size());
    CHECK(c.valid() && c.Tick(0) == 1200);
    CHECK(c.Tick(1000) == 1260);  // 60 ticks per second
    // nothing changed: the estimate just runs on
    c.Update(1000, fx.data(), fx.size());
    CHECK(c.Tick(1000) == 1260);
    // a passive refreshed: its start is "now" (ahead of the estimate) and becomes the anchor
    fx[0].startTick = 1500;
    fx[0].endTick = 1590;
    c.Update(2000, fx.data(), fx.size());
    CHECK(c.Tick(2000) == 1500 && c.Tick(3000) == 1560);
    // a refresh that lands close to the extrapolation does not make the clock jitter backwards
    fx[0].startTick = 1560 - 3;
    c.Update(3000, fx.data(), fx.size());
    CHECK(c.Tick(3000) == 1560);
    // a stack decrement keeps an old start tick: not "now"
    fx[1].startTick = 900;
    c.Update(3100, fx.data(), fx.size());
    CHECK(c.Tick(3100) == 1566);
    // an effect still listed long after its end: the estimate was ahead, pull it back
    GameClock d;
    std::vector<EffectSnapshot> g2 = {buff(1, 2000, 2400)};
    d.Update(0, g2.data(), g2.size());
    d.Update(60000, g2.data(), g2.size());  // 60 s later the estimate is 5600, the buff claims to end at 2400
    CHECK(d.Tick(60000) <= 2430);
    // a finished buff the game has not cleared yet must not freeze the clock while other effects run
    GameClock s;
    std::vector<EffectSnapshot> g3 = {buff(1, 100, 400), buff(2, 3000, 12000)};
    s.Update(0, g3.data(), g3.size());  // anchors at the newest start, 3000
    s.Update(1000, g3.data(), g3.size());
    CHECK(s.Tick(1000) == 3060);
    s.Update(2000, g3.data(), g3.size());
    CHECK(s.Tick(2000) == 3120);  // the stale buff ended 2700 ticks ago: ignored

    // Another game counts from 0 again. Its first timed buff can be a long one, which neither starts after the old game's
    // time nor has ended by it.
    for (const int32_t oldTick : {500000, 30000}) {
        GameClock g;
        const EffectSnapshot before[] = {buff(1, oldTick, oldTick + 90), buff(2, oldTick - 50, oldTick + 1800)};
        g.Update(0, before, 2);
        CHECK(g.Tick(0) == oldTick);
        const EffectSnapshot pylon = buff(3, 2000, 38000);
        g.Update(40000, &pylon, 1);  // 40 s of menu and loading later: ten minutes of the buff are left
        CHECK(g.Tick(40000) == 2000);
        g.Update(41000, &pylon, 1);
        CHECK(g.Tick(41000) == 2060);
        // even a buff the old game had as well
        GameClock h;
        h.Update(0, before, 2);
        const EffectSnapshot again = buff(2, 2000, 38000);
        h.Update(40000, &again, 1);
        CHECK(h.Tick(40000) == 2000);
    }
    // A loading screen in the same game shows no effects for a while, or none are read. What was there before is known
    // again afterwards, and what is new began meanwhile: neither is another game.
    GameClock l;
    const EffectSnapshot running = buff(1, 100000, 136000), other = buff(2, 101500, 101560);
    l.Update(0, &running, 1);
    l.Update(20000, &running, 1);
    l.Update(20100, nullptr, 0);
    l.Update(30000, &running, 1);
    CHECK(l.Tick(30000) == 101800);
    l.Update(35000, &other, 1);  // began at 101500, while nothing was read
    CHECK(std::abs(l.Tick(35000) - 102100) <= 90 || l.Tick(35000) == 101500);
    // a stack that ends shows the older one below it: known as before, and never another game while effects are listed
    GameClock k;
    const EffectSnapshot upper = buff(1, 50000, 50600), lower = buff(1, 49700, 50900);
    k.Update(0, &upper, 1);
    k.Update(100, &lower, 1);
    CHECK(k.Tick(100) == 50006);
}

static void TestPlayerStats() {
    auto F = [](float f) { uint32_t u; memcpy(&u, &f, 4); return u; };
    constexpr uint32_t kNone = kAttribNoModifier;
    std::vector<AttribEntry> a = {
        {kAttrLevel, kNone, 70}, {kAttrAltLevel, kNone, 1280}, {kAttrDeathCount, kNone, 3}, {kAttrLifeCur, kNone, F(1000.f)}, {kAttrLifeMaxTotal, kNone, F(2000.f)},
        {kAttrResourceTypePrimary, kNone, 5}, {kAttrResourceTypeSecondary, kNone, 6},
        {kAttrResourceCur, 5, F(125.f)}, {kAttrResourceMaxTotal, 5, F(125.f)}, {kAttrResourceCur, 6, F(42.f)},
        {kAttrResourceMaxTotal, 6, F(42.f)}, {kAttrResourceRegenTotal, 6, F(1.f)},
        {kAttrMovementScalarTotal, kNone, F(1.65f)}, {kAttrResistanceTotal, 2, F(200.f)}, {kAttrResistanceTotal, 9, F(1.f)},
        {kAttrExperienceNextLo, kNone, 92800000}, {kAttrAltExperienceNextHi, kNone, 13}, {kAttrAltExperienceNextLo, kNone, 5},
        {kAttrLastRiftLevel, kNone, 119}, {kAttrDexterityTotal, kNone, F(29745.f)},
        {kAttrLifeCur, 77, F(1.f)},  // a modified entry with a plain attribute's index is not the player's life
    };
    PlayerSnapshot p;
    p.heroClass = static_cast<uint8_t>(HeroClass::DemonHunter);
    ExtractPlayerStats(a, &p);
    CHECK(p.valid == 1 && p.heroClass == static_cast<uint8_t>(HeroClass::DemonHunter));
    CHECK(p.deaths == 3);
    CHECK(p.level == 70 && p.paragonLevel == 1280 && p.life == 1000.f && p.lifeMax == 2000.f);
    CHECK(p.resourceType[0] == 5 && p.resourceType[1] == 6 && p.resource[0] == 125.f && p.resourceMax[0] == 125.f);
    CHECK(p.resource[1] == 42.f && p.resourceRegen[1] == 1.f);
    CHECK(p.moveSpeed == 1.65f && p.resist[1] == 200.f && p.resist[0] == 0.f && p.dexterity == 29745.f);
    CHECK(p.xpToNext == 92800000ull && p.paragonXpToNext == ((13ull << 32) | 5ull) && p.lastRiftLevel == 119);
    // a class with one resource, and values that are not numbers
    a.erase(std::remove_if(a.begin(), a.end(), [](const AttribEntry& e) { return e.index == kAttrResourceTypeSecondary; }), a.end());
    a.push_back({kAttrArmorTotal, kNone, 0x7FC00000u});  // NaN
    ExtractPlayerStats(a, &p);
    CHECK(p.resourceType[1] == 0xFF && p.resource[1] == 0.f && p.armor == 0.f);

    // skills: Skill_Total with the power as modifier; rune, passive (Trait) and cooldown by the same power
    std::vector<AttribEntry> k = {
        {kAttrSkillTotal, 300, 1},  // Generic_*: ignored
        {kAttrSkillTotal, 200, 1}, {kAttrTrait, 200, 1},
        {kAttrSkillTotal, 100, 1}, {kAttrRuneFirst + 3, 100, 1},
        {kAttrSkillTotal, 400, 1}, {kAttrPowerCooldown, 400, 5000}, {kAttrPowerCooldownStart, 400, 4000},
        {kAttrSkillTotal, 500, 0}, {kAttrRuneFirst, 500, 1},  // not equipped (value 0)
        {kAttrSkillTotal, 600, 1}, {kAttrPowerCooldown, 600, kCooldownIdleFinish}, {kAttrPowerCooldownStart, 600, kCooldownIdleStart},
        {kAttrRuneFirst, 700, 1},  // a rune without the skill
    };
    std::vector<SkillSnapshot> sk;
    ExtractSkills(k, [](uint32_t sno) { return sno == 300; }, &sk);
    CHECK(sk.size() == 4 && sk[0].sno == 100 && sk[1].sno == 200 && sk[2].sno == 400 && sk[3].sno == 600);
    CHECK(sk[0].rune == 4 && !sk[0].passive && sk[1].rune == 0 && sk[1].passive == 1);
    CHECK(sk[2].cooldownEndTick == 5000 && sk[2].cooldownStartTick == 4000);
    CHECK(sk[3].cooldownEndTick == -1 && sk[3].cooldownStartTick == -1);
    std::vector<AttribEntry> many;
    for (uint32_t i = 0; i < 40; ++i) many.push_back({kAttrSkillTotal, 1000 + i, 1});
    ExtractSkills(many, {}, &sk);
    CHECK(sk.size() == static_cast<size_t>(kMaxSkills) && sk[0].sno == 1000);

    // permanent powers: a stack count and no end tick; a timed buff or an expired one is not
    std::vector<AttribEntry> pa = {
        {kAttrBuffCount, 483552, 1}, {kAttrBuffCount + 5, 483552, 10}, {kAttrBuffEndTick, 483552, 0},
        {kAttrBuffCount, 100, 1}, {kAttrBuffEndTick, 100, 5000},   // running buff
        {kAttrBuffCount, 200, 0},                                  // expired (zeroed)
        {kAttrBuffCount, 300, 1}, {kAttrBuffEndTick + 1, 300, 0},  // the end tick of another slot does not matter
    };
    std::vector<PassiveSnapshot> ps;
    ExtractPassives(pa, &ps);
    CHECK(ps.size() == 3 && ps[0].sno == 300 && ps[0].slot == 0 && ps[1].sno == 483552 && ps[1].slot == 0 && ps[1].stacks == 1);
    CHECK(ps[2].sno == 483552 && ps[2].slot == 5 && ps[2].stacks == 10);

    CHECK(HeroClassFromActorName("DemonHunter_Female") == HeroClass::DemonHunter);
    CHECK(HeroClassFromActorName("WitchDoctor_Male") == HeroClass::WitchDoctor);
    CHECK(HeroClassFromActorName("Necromancer_Female") == HeroClass::Necromancer);
    CHECK(HeroClassFromActorName("p6_Necro_Male") == HeroClass::Necromancer);  // what the game really calls it
    CHECK(HeroClassFromActorName("x1_Crusader_Male") == HeroClass::Crusader);
    CHECK(HeroClassFromActorName("Zombie_A") == HeroClass::Unknown && HeroClassFromActorName(nullptr) == HeroClass::Unknown);
}

static void TestCubeCraft() {
    CubeRules rules;
    SafeArea safe;
    SalvageRules salvage;
    const CubeKeep keep{rules, safe, salvage};  // refers to the three above
    const std::unordered_set<uint64_t> none;
    ItemSnapshot rare;
    rare.id = 7;
    rare.rarity = ItemRarity::Rare;
    rare.location = kItemLocationBackpack;
    rare.gridX = 4;
    rare.gridY = 2;
    rare.height = 2;
    strcpy_s(rare.typeName, "Boots");
    strcpy_s(rare.name, "Ghost Tread");
    CHECK(IsUpgradeRareCandidate(rare, keep, none));
    ItemSnapshot it = rare;
    it.rarity = ItemRarity::Legendary;  // only rares are upgraded
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.location = kItemLocationStash;   // only what is in the backpack can be right-clicked into the cube
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.identified = false;
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.stack = 5;
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.bonus = 1;
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.verdict = SalvageVerdict::Keep;
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    // what the user keeps from the anvil is kept from the cube as well: the safe area, item types, names
    safe.Toggle(4, 3);  // the lower half of the boots
    CHECK(!IsUpgradeRareCandidate(rare, keep, none));
    safe.Toggle(4, 3);
    CHECK(IsUpgradeRareCandidate(rare, keep, none));
    salvage.neverFamilies = 1u << GearFamily("Boots");
    CHECK(!IsUpgradeRareCandidate(rare, keep, none));
    salvage.neverFamilies = 1u << GearFamily("Ring");
    CHECK(IsUpgradeRareCandidate(rare, keep, none));
    salvage.neverNames = "puzzle ring; ghost";
    CHECK(!IsUpgradeRareCandidate(rare, keep, none));
    salvage.neverNames.clear();
    // but not the salvage rarities: "do not salvage rares" is how one saves them for the cube
    salvage.rarityMask = 0;
    CHECK(IsUpgradeRareCandidate(rare, keep, none));
    salvage = SalvageRules{};
    // yellow things that are no gear (a crafting plan), or of a type we do not know
    it = rare;
    strcpy_s(it.typeName, "CraftingPlan_Smith");
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it.typeName[0] = '\0';
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    it = rare;
    it.armory = 1;
    CHECK(!IsUpgradeRareCandidate(it, keep, none));
    CubeRules loose = rules;
    loose.protectArmory = false;
    CHECK(IsUpgradeRareCandidate(it, {loose, safe, salvage}, none));
    const std::unordered_set<uint64_t> refused = {7};  // the game gave it back once: never again
    CHECK(!IsUpgradeRareCandidate(rare, keep, refused));
    ItemSnapshot items[3] = {rare, it, rare};
    items[2].id = 9;
    CHECK(CountUpgradeCandidates(items, 3, keep, none) == 2);
    CHECK(CountUpgradeCandidates(items, 3, keep, refused) == 1);

    WalletSnapshot w;
    CHECK(UpgradeRareAffordable(w) == 0);  // wallet not read: never guess
    w.valid = 1;
    w.materials[static_cast<int>(Material::DeathsBreath)] = 99;
    w.materials[static_cast<int>(Material::ReusableParts)] = 1000;
    w.materials[static_cast<int>(Material::ArcaneDust)] = 1000;
    w.materials[static_cast<int>(Material::VeiledCrystal)] = 1000;
    CHECK(UpgradeRareAffordable(w) == 3);  // 99 / 25
    w.materials[static_cast<int>(Material::VeiledCrystal)] = 149;
    CHECK(UpgradeRareAffordable(w) == 2);  // 149 / 50
    w.materials[static_cast<int>(Material::ArcaneDust)] = 49;
    CHECK(UpgradeRareAffordable(w) == 0);

    UiLayout ui;
    const uint32_t sig[2] = {0x23A68F7Au, 0x148705FDu};
    const uint32_t unknown[2] = {0, 0};
    CHECK(!CubeSigKnown(unknown));
    CHECK(!CubePageIs(ui, sig));  // recipes dialog closed
    ui.cubeRecipesOpen = 1;
    ui.cubePageSig[0] = sig[0];
    ui.cubePageSig[1] = sig[1];
    CHECK(CubePageIs(ui, sig));
    ui.cubePageSig[0] = 0xEADB3E5Fu;  // another page
    CHECK(!CubePageIs(ui, sig));
    ui.cubePageSig[0] = ui.cubePageSig[1] = 0;
    CHECK(!CubePageIs(ui, unknown));  // an unlearned page never matches, not even the unread signature
}

static void TestCube() {
    const std::unordered_set<uint32_t> legendary = {0x249E3A98, 0x74DE155D, 0xB9476DFB, 0x508DE899};
    std::vector<uint32_t> w(kCubeListDwords, kCubeEmpty);
    w[0] = 0x249E3A98;
    w[1] = 0x74DE155D;
    w[2] = 0xB9476DFB;
    w[kCubeListEntries] = 3;
    CHECK(LooksLikeCubeList(w.data(), legendary));
    w[kCubeListEntries] = 2;  // the count must be right
    CHECK(!LooksLikeCubeList(w.data(), legendary));
    w[kCubeListEntries] = 3;
    w[5] = 0x11111111;  // an entry that is no legendary item: a database, not the list
    w[kCubeListEntries] = 4;
    CHECK(!LooksLikeCubeList(w.data(), legendary));
    w[5] = kCubeEmpty;
    w[kCubeListEntries] = 3;
    w[0] = kCubeEmpty;  // the list is filled from slot 0
    CHECK(!LooksLikeCubeList(w.data(), legendary));
    // a long list with a legendary our table does not know yet is still the list; one in ten, not more
    std::unordered_set<uint32_t> many;
    std::vector<uint32_t> longList(kCubeListDwords, kCubeEmpty);
    for (uint32_t i = 0; i < 20; ++i) {
        many.insert(1000 + i);
        longList[i] = 1000 + i;
    }
    longList[kCubeListEntries] = 20;
    CHECK(LooksLikeCubeList(longList.data(), many));
    longList[7] = longList[19] = 0x22222222;
    CHECK(LooksLikeCubeList(longList.data(), many));
    longList[12] = 0x33333333;
    CHECK(!LooksLikeCubeList(longList.data(), many));
    longList[7] = longList[12] = longList[19] = 1001;
    longList[0] = 0x22222222;  // the search starts at a legendary it knows
    CHECK(!LooksLikeCubeList(longList.data(), many));
    std::vector<uint32_t> none(kCubeListDwords, kCubeEmpty);
    none[kCubeListEntries] = 0;
    CHECK(!LooksLikeCubeList(none.data(), legendary));  // nothing extracted: indistinguishable from any empty run
    CubeSnapshot snap;
    CHECK(snap.valid == 0 && snap.gbid[3] == kCubeEmpty && snap.name[0][0] == '\0');
}

static void TestItemTags() {
    CHECK(HoradricCacheTag("HoradricCacheA3") == "A3");
    CHECK(HoradricCacheTag("HoradricCacheA5Hard") == "A5: H");
    CHECK(HoradricCacheTag("HoradricCacheA1Expert") == "A1: E" && HoradricCacheTag("HoradricCacheA2Master") == "A2: M");
    CHECK(HoradricCacheTag("BonusAct3Bag") == "A3");
    CHECK(HoradricCacheTag("BonusAct2BagT10") == "A2: T10" && HoradricCacheTag("BonusAct5BagT16") == "A5: T16");
    CHECK(HoradricCacheTag("BonusAct4BagMaster") == "A4: M");
    CHECK(HoradricCacheTag("DoubleBountyBagAct1T3") == "A1: T3");
    CHECK(HoradricCacheTag("HoradricCacheA2Torment9") == "A2: T9");
    // not bounty bags, or no act: no tag
    CHECK(HoradricCacheTag("HoradricCacheBonusAct").empty() && HoradricCacheTag("Bonus_Act1_Bag_1-69").empty());
    CHECK(HoradricCacheTag("GreaterHoradricCache").empty() && HoradricCacheTag("Helm_003").empty() && HoradricCacheTag(nullptr).empty());
    CHECK(HoradricCacheTag("BonusAct6Bag").empty());
    CHECK(HoradricCacheTag("BonusAct5BagT16").size() < kItemTagLen);
}

static void TestArmory() {
    const std::unordered_set<uint32_t> known = {0x78FC013F, 0x7949018C, 0x799401D7, 0x793F0182, 0x79B301F6, 0x79AE01F1, 0x79400183};
    // a loadout as measured live: head, torso, empty off hand, main hand, hands, waist, feet, shoulders, ...
    uint32_t t[kArmoryEntries] = {0x78FC013F, 0x7949018C, 0xFFFFFFFF, 0x799401D7, 0x793F0182, 0x79B301F6, 0x79AE01F1,
                                  0x79400183, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0x786000A3};
    CHECK(LooksLikeArmoryTable(t, kArmoryEntries, known));  // the potion's id is stray (not placed yet): one is tolerated
    t[13] = 0x78FC013F;
    CHECK(LooksLikeArmoryTable(t, kArmoryEntries, known));
    t[13] = 0x786000A3;
    t[12] = 0x1234;  // two stray entries: a region of ids, not a loadout
    CHECK(!LooksLikeArmoryTable(t, kArmoryEntries, known));
    t[12] = 0xFFFFFFFF;
    t[13] = 0x786000A3;
    // noise: a list that happens to hold three known ids, or empty slots only
    uint32_t noise[kArmoryEntries] = {0x78FC013F, 1, 2, 3, 4, 0x7949018C, 5, 6, 7, 8, 0x799401D7, 9, 10, 11};
    CHECK(!LooksLikeArmoryTable(noise, kArmoryEntries, known));
    // a gem list: our ids at every second entry (five of them) is not a loadout
    uint32_t gems[kArmoryEntries] = {0x78FC013F, 0, 0x7949018C, 0, 0x799401D7, 0, 0x793F0182, 0, 0x79B301F6, 0, 0, 0, 0, 0};
    CHECK(!LooksLikeArmoryTable(gems, kArmoryEntries, known));
    uint32_t empty[kArmoryEntries];
    for (uint32_t& v : empty) v = 0xFFFFFFFF;
    CHECK(!LooksLikeArmoryTable(empty, kArmoryEntries, known));
    // several hits of one table merge into one start; a second set 0x318 further on is its own table
    const std::vector<uint64_t> hits = {0x1000, 0x1030, 0x1090, 0x1000 + 0x318, 0x1000 + 0x318 + 0x30};
    const std::vector<uint64_t> starts = MergeArmoryStarts(hits);
    CHECK(starts.size() == 2 && starts[0] == 0x1000 && starts[1] == 0x1318);
    // a loadout has no known id right before or after its 14 entries; a run inside a big list of all our items does
    CHECK(ArmoryTableIsDelimited(0xFFFFFFFF, 0, known));
    CHECK(ArmoryTableIsDelimited(kNoNeighbour, kNoNeighbour, known));  // not readable: no evidence against
    CHECK(!ArmoryTableIsDelimited(0x78FC013F, 0, known));
    CHECK(!ArmoryTableIsDelimited(0, 0x7949018C, known));
}

// A table as the game keeps it, with something else behind it: every id in its place, the amounts given, the rest zero.
struct FakeWallet {
    std::vector<uint8_t> mem = std::vector<uint8_t>(kWalletBytes + 64, 0xAB);
    explicit FakeWallet(std::initializer_list<std::pair<size_t, uint64_t>> amounts = {}) {
        for (size_t k = 0; k < kWalletRecords; ++k) Put(k, k, 0, 0);
        for (const auto& [record, amount] : amounts) Put(record, record, amount, 0);
    }
    void Put(size_t record, uint64_t id, uint64_t amount, uint64_t third) {
        const uint64_t words[3] = {id, amount, third};
        memcpy(mem.data() + record * kWalletRecord, words, sizeof(words));
    }
    uint64_t base() const { return reinterpret_cast<uint64_t>(mem.data()); }
};

static void TestWallet() {
    // as measured live: gold (more than 32 bits), blood shards, an unused id, then materials
    FakeWallet t({{0, 5000000000ull},
                  {1, 1032},
                  {3, 7338},    // reusable parts
                  {12, 1411},   // Westmarch holy water, the tenth
                  {13, 1},      // vial of putridness
                  {20, 54},     // greater rift keystones
                  {21, 195}});  // primordial ashes: the last record
    CHECK(LooksLikeWallet(t.mem.data()));
    WalletSnapshot w;
    DecodeWallet(t.mem.data(), &w);
    CHECK(w.valid == 1 && w.gold == 5000000000ull && w.bloodShards == 1032);
    CHECK(w.materials[static_cast<int>(Material::ReusableParts)] == 7338);
    CHECK(w.materials[static_cast<int>(Material::WestmarchHolyWater)] == 1411);
    CHECK(w.materials[static_cast<int>(Material::PrimordialAshes)] == 195);
    CHECK(w.materials[static_cast<int>(Material::GreaterRiftKeystone)] == 54);
    CHECK(w.materials[static_cast<int>(Material::VialOfPutridness)] == 1 && w.materials[static_cast<int>(Material::LeoricsRegret)] == 0);
    CHECK(std::string(MaterialKey(static_cast<int>(Material::DeathsBreath))) == "deaths_breath" && std::string(MaterialKey(99)).empty());
    CHECK(!WalletIsEmpty(w) && WalletIsEmpty(WalletSnapshot{}));
    // not a table: a wrong id, a third word that is not zero, more than 32 bits of a material - in any record, also the last
    for (const size_t k : {size_t{0}, size_t{1}, size_t{5}, size_t{12}, kWalletRecords - 1}) {
        FakeWallet id({{3, 7338}}), third({{3, 7338}}), amount({{3, 7338}});
        CHECK(LooksLikeWallet(id.mem.data()));
        id.Put(k, k + 100, 0, 0);
        third.Put(k, k, 0, 1);
        amount.Put(k, k, 0x100000000ull, 0);
        CHECK(!LooksLikeWallet(id.mem.data()));
        CHECK(!LooksLikeWallet(third.mem.data()));
        CHECK(LooksLikeWallet(amount.mem.data()) == (k == 0));  // gold may be that much
    }
    std::vector<uint8_t> zeros(kWalletBytes, 0);
    CHECK(!LooksLikeWallet(zeros.data()));
}

// A new character owns nothing, so every table of the game is empty. The reader then showed a list of addresses that is
// numbered like a table (seen live 2026-12-23): 4294967295 of every material, and the cube automation took it for plenty.
static void TestWalletOfNewCharacter() {
    const std::optional<Process> proc = Process::OpenByPid(GetCurrentProcessId());
    CHECK(proc.has_value());
    if (!proc) return;
    FakeWallet list;  // as it was in the game: 20 entries, the last two with something in the third word
    for (size_t k = 0; k < 20; ++k) list.Put(k, k, 0x1C09AE07BE8ull + 24 * k, k == 18 ? 0x1C09ADB7398ull : k == 19 ? 0xC0000000ull : 0);
    list.Put(20, 0, 0, 0x7FF74BB86EADull);
    list.Put(21, 0, 0x1C09ADB7060ull, 0x101);
    FakeWallet longer;  // the same list with more entries: only the addresses give it away
    for (size_t k = 0; k < kWalletRecords; ++k) longer.Put(k, k, 0x1C09AE07BE8ull + 24 * k, 0);
    CHECK(!LooksLikeWallet(list.mem.data()) && !LooksLikeWallet(longer.mem.data()));

    // a table per player slot, ours is not the first one
    FakeWallet other, ours;
    WalletTable table;
    const auto search = [&] {
        WalletScan scan;
        for (const FakeWallet* f : {&list, &longer, &other, &ours}) scan.Match(f->mem.data(), f->mem.size(), f->base(), f->mem.size());
        table.SetBases(scan.hits());
        return scan.hits();
    };
    CHECK((search() == std::vector<uint64_t>{other.base(), ours.base()}));
    WalletSnapshot w;
    CHECK(table.Read(*proc, &w) && w.valid == 1 && WalletIsEmpty(w));
    CHECK(UpgradeRareAffordable(w) == 0);
    // also when the address is known already and the memory was used for something else since
    table.SetBases({list.base(), longer.base(), other.base(), ours.base()});
    CHECK(table.Read(*proc, &w) && w.valid == 1 && WalletIsEmpty(w));
    ours.Put(0, 0, 17, 0);  // the first gold
    CHECK(table.Read(*proc, &w) && w.gold == 17 && w.materials[0] == 0);
    // everything spent but the materials: it is still ours
    ours.Put(0, 0, 0, 0);
    ours.Put(3, 3, 5, 0);
    CHECK(table.Read(*proc, &w) && w.gold == 0 && w.materials[static_cast<int>(Material::ReusableParts)] == 5);
    // no table left: say so, the reader then searches again
    table.SetBases({list.base(), longer.base()});
    CHECK(!table.Read(*proc, &w));
}

static void TestDisplayNames() {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "d3hud_names_test.tsv";
    {
        File f = OpenFile(path, L"wb");
        const char* text = "name\tenglish\r\nZombieSkinny_A\tRisen\r\nUnique_Amulet_010\tSquirt's Necklace\n";
        fwrite(text, 1, strlen(text), f);
    }
    DisplayNames n;
    CHECK(n.Load(path) && n.size() == 2);
    CHECK(n.Find("zombieskinny_a") != nullptr && *n.Find("ZOMBIESKINNY_A") == "Risen");  // case does not matter
    CHECK(n.Of("Unique_Amulet_010") == "Squirt's Necklace");
    CHECK(n.Find("Goatman_Melee_A") == nullptr && n.Of("Goatman_Melee_A") == "Goatman_Melee_A");
    CHECK(!n.Load("no_such_names.tsv"));
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

static void TestRareNames() {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "d3hud_rare_test.tsv";
    {
        File f = OpenFile(path, L"wb");
        const char* text = "gbid\ttext\r\n1\tKauza\r\n2\t, Torturer of Souls\n3\t the Doomed\n";
        fwrite(text, 1, strlen(text), f);
    }
    RareNames r;
    CHECK(r.Load(path) && r.size() == 3);
    CHECK(r.Compose(1, 2) == "Kauza, Torturer of Souls");
    CHECK(r.Compose(1, 3) == "Kauza the Doomed");
    CHECK(r.Compose(1, 99) == "Kauza" && r.Compose(0, 0).empty());
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

static void TestPowerNames() {
    CHECK(PowerNames::Prettify("Generic_EnchantressCheatDeathPassive") == "Enchantress Cheat Death Passive");
    CHECK(PowerNames::Prettify("DemonHunter_SmokeScreen") == "Smoke Screen");
    CHECK(PowerNames::Prettify("Generic_ItemPassiveUniqueRing735x1") == "Item Passive Unique Ring 735x1");
    CHECK(PowerNames::Prettify("Generic_DOTSomething") == "DOT Something");
    CHECK(PowerNames::Prettify("NoPrefix") == "No Prefix");

    const char* path = "test_sno_powers.tsv";
    {
        File f = OpenFile(path, L"wb");
        const char* text = "sno\tname\tenglish\r\n266258\tGeneric_PagesBuffInfiniteCasting\t\r\n30211\tGeneric_DrinkHealthPotion\tHealth Potion\r\n";
        fwrite(text, 1, strlen(text), f);
    }
    PowerNames n;
    CHECK(n.Load(path) && n.size() == 2);
    CHECK(n.Code(30211) != nullptr && *n.Code(30211) == "Generic_DrinkHealthPotion");
    CHECK(n.Readable(266258) == "Pages Buff Infinite Casting");  // no English name: made from the internal one
    CHECK(n.Readable(30211) == "Health Potion" && *n.Code(30211) == "Generic_DrinkHealthPotion");
    CHECK(n.Code(1) == nullptr && n.Readable(1) == "Power 1");
    CHECK(!n.Load("no_such_file.tsv"));
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

static void TestPluginSettings() {
    PluginSettings s;
    d3h_setting_desc d{};
    d.size = sizeof(d);
    d.key = "level"; d.type = D3H_SETTING_INT; d.min = 1; d.max = 5; d.def = 3;
    CHECK(s.Define("p", d));
    double v = 0;
    CHECK(s.GetNumber("p.level", v) && v == 3);
    CHECK(s.SetNumber("p.level", 99) && s.GetNumber("p.level", v) && v == 5);  // clamped
    CHECK(!s.SetNumber("p.unknown", 1) && !s.GetNumber("q.level", v));
    d.key = "name"; d.type = D3H_SETTING_STRING; d.def_string = "x";
    CHECK(s.Define("p", d));
    CHECK(s.SetString("p.name", "line1\nline2\\end"));

    // a value stored before the plugin defines the key survives and is applied (within the limits)
    PluginSettings t;
    t.LoadText(s.SaveText() + "p.later=7\n");
    d.key = "level"; d.type = D3H_SETTING_INT;
    CHECK(t.Define("p", d) && t.GetNumber("p.level", v) && v == 5);
    d.key = "name"; d.type = D3H_SETTING_STRING;
    CHECK(t.Define("p", d));
    std::string str;
    CHECK(t.GetString("p.name", str) && str == "line1\nline2\\end");
    d.key = "later"; d.type = D3H_SETTING_FLOAT; d.min = 0; d.max = 10; d.def = 1;
    CHECK(t.Define("p", d) && t.GetNumber("p.later", v) && v == 7);
    d.type = D3H_SETTING_BOOL;
    CHECK(!t.Define("p", d));  // same key, other type
    CHECK(t.Of("p").size() == 3);
}

static void TestLuaSandbox() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_plugins_é";
    std::error_code ec;
    fs::remove_all(root, ec);
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto load = [&](const char* folder, const std::string& code, const char* manifest = nullptr) {
        const fs::path dir = manifest ? WritePlugin(root, folder, code, manifest) : WritePlugin(root, folder, code);
        err.clear();
        return LuaPlugin::Load(dir, host, err);
    };

    CHECK(load("ok", "assert(os == nil and io == nil and require == nil and dofile == nil and loadfile == nil and load == nil "
                     "and debug == nil and package == nil and collectgarbage == nil and print == nil)\n"
                     "assert(string.dump == nil and d3hud.api == 14)\n"
                     "assert(string.format('%d', 3) == '3' and math.floor(2.5) == 2 and #table.concat({'a','b'}) == 2)") != nullptr);
    CHECK(err.empty());

    CHECK(load("syntax", "this is not lua") == nullptr && !err.empty());
    CHECK(load("loop", "while true do end") == nullptr && err.find("instructions") != std::string::npos);
    CHECK(load("memory", "local t = {} for i = 1, 1e7 do t[i] = string.rep('x', 4096) .. i end") == nullptr);
    CHECK(load("global", "x = 1\nassert(x == 1)") != nullptr);  // globals live in the plugin's own environment
    CHECK(load("badname", "", "return { name = '../evil', api = 1 }") == nullptr);
    CHECK(load("badapi", "", "return { name = 'x', api = 99 }") == nullptr && err.find("api") != std::string::npos);
    CHECK(load("manifestglobals", "", "return { name = os.getenv('PATH'), api = 1 }") == nullptr);
    CHECK(load("nomanifest", "", "this is not a table") == nullptr);
    (void)WritePlugin(root, "nomain", "");
    fs::remove(root / L"nomain" / L"main.lua");
    CHECK(LuaPlugin::Load(root / L"nomain", host, err) == nullptr && err.find("main.lua") != std::string::npos);

    // main.lua fails after it has registered one of everything: the plugin is gone, so the host must not have been told
    // (its pointers would lead into freed memory with the next frame)
    fake::g.Reset();
    const std::string registersAll = "d3hud.on('frame', function() d3hud.log('frame') end)\n"
                                     "d3hud.page{ id = 'a', title = 'Page', draw = function(ui) ui.text('page') end }\n"
                                     "d3hud.panel{ id = 'b', title = 'Panel', draw = function(ui) ui.text('panel') end }\n"
                                     "d3hud.box{ id = 'c', title = 'Box', draw = function() return 1, 1 end }\n";
    CHECK(load("halfway", registersAll + "error('gave up')") == nullptr && err.find("gave up") != std::string::npos);
    CHECK(fake::g.subs.empty() && fake::g.pages.empty() && fake::g.panels.empty() && fake::g.boxes.empty());
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.logs.empty() || fake::g.logs.back().find("gave up") != std::string::npos);  // no handler ran
    // the same plugin without the error: all of it is registered, under the plugin's name and in order, and the texts are
    // right although Lua has collected its own copies of them by then
    fake::g.Reset();
    const auto whole = load("whole", registersAll +
                            "for i = 1, 3 do d3hud.page{ id = 'p' .. i, title = 'Title ' .. i, group = 'Group ' .. i, order = i, draw = function(ui) end } end\n"
                            "for i = 1, 100000 do local garbage = 'x' .. i end\n"
                            "d3hud.on('hotkey', function() d3hud.on('world_change', function() d3hud.log('late') end) end)");
    CHECK(whole != nullptr && whole->errorCount() == 0);
    CHECK(fake::g.subs.size() == 2 && fake::g.panels.size() == 1 && fake::g.boxes.size() == 1 && fake::g.pages.size() == 4);
    if (fake::g.pages.size() == 4) {
        CHECK(fake::g.pages[0].title == "Page" && fake::g.pages[0].group == "Plugins");
        CHECK(fake::g.pages[3].id == "p3" && fake::g.pages[3].title == "Title 3" && fake::g.pages[3].group == "Group 3");
    }
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "frame");
    fake::Fire(D3H_EVENT_HOTKEY);        // registering later, from a handler, takes effect at once
    fake::Fire(D3H_EVENT_WORLD_CHANGE);
    CHECK(fake::g.subs.size() == 3 && fake::g.logs.size() == 2 && fake::g.logs[1] == "late");

    // a plugin that fills its memory to the last byte and keeps it: its calls fail and it is switched off. Building the
    // table for the next event once failed outside of any protected call, which ended the whole program.
    fake::g.Reset();
    auto hog = load("hog", "local head\n"
                           "d3hud.on('frame', function()\n"
                           "  pcall(function() while true do head = { head, string.rep('x', 4000) } end end)\n"
                           "  while true do head = { head } end\n"
                           "end)");
    CHECK(hog != nullptr);
    for (int i = 0; i < LuaPlugin::kMaxErrors + 2; ++i) fake::Fire(D3H_EVENT_FRAME, -1, 1, "text");
    CHECK(hog->disabled() && hog->errorCount() == LuaPlugin::kMaxErrors && hog->lastError().find("memory") != std::string::npos);
    CHECK(load("bigmanifest", "", "local t while true do t = { t } end") == nullptr && err.find("memory") != std::string::npos);
    // an error need not be a text
    fake::g.Reset();
    auto odd = load("odd", "d3hud.on('frame', function() error(42) end) d3hud.on('hotkey', function() error({}) end)");
    CHECK(odd != nullptr);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(odd->errorCount() == 1 && odd->lastError() == "42");
    fake::Fire(D3H_EVENT_HOTKEY);
    CHECK(odd->errorCount() == 2 && odd->lastError() == "(error object)");

    // errors are counted, logged with the plugin's name, and switch the plugin off after kMaxErrors
    fake::g.Reset();
    auto bad = load("bad", "d3hud.on('frame', function() error('boom') end)");
    CHECK(bad != nullptr);
    for (int i = 0; i < LuaPlugin::kMaxErrors + 3; ++i) fake::Fire(D3H_EVENT_FRAME);
    CHECK(bad->disabled() && bad->errorCount() == LuaPlugin::kMaxErrors);
    CHECK(!fake::g.logs.empty() && fake::g.logs[0].find("[testplugin]") == 0 && fake::g.logs[0].find("boom") != std::string::npos);

    // time spent in plugin code is measured per frame and published once per window
    fake::g.Reset();
    auto busy = load("busy", "d3hud.on('frame', function() local n = 0 for i = 1, 300000 do n = n + i end end)");
    CHECK(busy != nullptr && busy->timing().avgUs == 0.0);
    auto clock = std::chrono::steady_clock::now();
    for (int i = 0; i < 5; ++i) {
        fake::Fire(D3H_EVENT_FRAME);
        busy->EndFrame(clock + std::chrono::milliseconds(i * 10));  // 40 ms: still inside the first window
    }
    CHECK(busy->timing().avgUs == 0.0);  // nothing published yet, so a display does not flicker
    fake::Fire(D3H_EVENT_FRAME);
    busy->EndFrame(clock + std::chrono::milliseconds(600));
    CHECK(busy->timing().avgUs > 0.0 && busy->timing().peakUs >= busy->timing().avgUs);
    CHECK(busy->timing().calls == 1.0);
    const double published = busy->timing().avgUs;
    fake::Fire(D3H_EVENT_FRAME);
    busy->EndFrame(clock + std::chrono::milliseconds(700));
    CHECK(busy->timing().avgUs == published);  // unchanged until the next window ends

    // events carry their data; settings round trip through the host
    fake::g.Reset();
    auto ok = load("events", "d3hud.setting{ key = 'n', type = 'int', default = 2, min = 0, max = 9 }\n"
                             "d3hud.setting{ key = 'c', type = 'choice', default = 2, choices = {'a','b','c'} }\n"
                             "d3hud.on('world_change', function(ev) d3hud.set('n', ev.value) end)\n"
                             "d3hud.on('hotkey', function(ev) d3hud.set('c', 3); d3hud.log(ev.text .. d3hud.get('c') .. d3hud.get('n')) end)");
    CHECK(ok != nullptr);
    double v = 0;
    CHECK(fake::g.settings.GetNumber("testplugin.c", v) && v == 1);  // Lua default 2 is index 1
    fake::Fire(D3H_EVENT_WORLD_CHANGE, -1, 42);
    CHECK(fake::g.settings.GetNumber("testplugin.n", v) && v == 9);  // clamped by the host
    fake::Fire(D3H_EVENT_HOTKEY, -1, 0, "go");
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "go39");

    // d3hud.actors(): everything the snapshot knows, with names and the distance to the player
    fake::g.Reset();
    fake::g.frame.player_pos = {0.f, 5.f};
    fake::g.actors = {fake::Actor(D3H_ACTOR_RARE, 30.f, 0.25f, "Skeleton_Rare"), fake::Actor(D3H_ACTOR_TRASH, 4.f, -1.f, "Zombie")};
    auto lister = load("lister", "d3hud.on('frame', function()\n"
                                 "  local all = d3hud.actors()\n"
                                 "  local r = all[1]\n"
                                 "  d3hud.log(#all .. ' ' .. r.kind_name .. ' ' .. r.name .. ' ' .. r.dist .. ' ' .. r.hp .. ' ' .. r.hp_current .. '/' .. r.hp_max .. ' ' .. all[2].hp .. ' ' .. d3hud.actor(2).name .. ' ' .. tostring((d3hud.actor(3))))\n"
                                 "end)");
    CHECK(lister != nullptr);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "2 rare Skeleton_Rare 30.0 0.25 250.0/1000.0 -1.0 Zombie nil");

    // affixes: keys and names in the order of d3hud.affixes
    fake::g.Reset();
    fake::g.actors = {fake::Actor(D3H_ACTOR_CHAMPION, 10.f, 0.5f, "Champ",
                                  (1u << FindMonsterAffixIndex(4131130388u)) | (1u << FindMonsterAffixIndex(106438735)))};
    auto affixes = load("affixes", "d3hud.on('frame', function()\n"
                                   "  local a = d3hud.actor(1)\n"
                                   "  d3hud.log(#d3hud.affixes .. ' ' .. d3hud.affixes[2].key .. ' ' .. #a.affixes .. ' ' .. a.affixes[1] .. ' ' .. a.affix_names[2])\n"
                                   "end)");
    CHECK(affixes != nullptr);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "30 molten 2 molten Frozen");
    fs::remove_all(root, ec);
}

// Runs plugins/timetracker against the fake host: classification, percentages, persistence.
static void TestLuaEffects() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_plugins_effects";
    std::error_code ec;
    fs::remove_all(root, ec);
    fake::g.Reset();
    d3h_effect e{};
    e.size = sizeof(e);
    e.sno = 266258;
    e.kind = D3H_EFFECT_BUFF;
    e.stacks = 1;
    e.duration = 60.f;
    e.remaining = 15.f;
    e.elapsed = 45.f;
    e.timed = 1;
    e.slot = 5;
    strncpy_s(e.name, sizeof(e.name), "Pages Buff Infinite Casting", _TRUNCATE);
    strncpy_s(e.code, sizeof(e.code), "Generic_PagesBuffInfiniteCasting", _TRUNCATE);
    fake::g.effects.push_back(e);
    e.sno = 30211;
    e.kind = D3H_EFFECT_COOLDOWN;
    e.timed = 0;
    e.remaining = 0.f;
    fake::g.effects.push_back(e);
    const d3h_host host = fake::MakeHost();
    std::string err;
    const fs::path dir = WritePlugin(root, "fx",
        "local fx = d3hud.effects()\n"
        "assert(#fx == 2 and d3hud.frame().effect_count == 2)\n"
        "assert(fx[1].sno == 266258 and fx[1].kind == 'buff' and fx[1].stacks == 1 and fx[1].slot == 5)\n"
        "assert(fx[1].name == 'Pages Buff Infinite Casting' and fx[1].code == 'Generic_PagesBuffInfiniteCasting')\n"
        "assert(fx[1].duration == 60 and fx[1].remaining == 15 and fx[1].elapsed == 45 and fx[1].fraction == 0.25 and fx[1].timed)\n"
        "assert(fx[2].kind == 'cooldown' and not fx[2].timed and fx[2].fraction == 0)\n");
    CHECK(LuaPlugin::Load(dir, host, err) != nullptr);
    CHECK(err.empty());
    // a host without the function: the binding is simply absent
    d3h_host old = fake::MakeHost();
    old.size = static_cast<uint32_t>(offsetof(d3h_host, get_effect));
    const fs::path dir2 = WritePlugin(root, "nofx", "assert(d3hud.effects == nil)");
    err.clear();
    CHECK(LuaPlugin::Load(dir2, old, err) != nullptr);

    // the wallet: nil while the reader has not found the counters, then the numbers by key
    fake::g.wallet = d3h_wallet{};
    CHECK(LuaPlugin::Load(WritePlugin(root, "nowallet", "assert(d3hud.wallet() == nil)"), host, err) != nullptr);
    fake::g.wallet.valid = 1;
    fake::g.wallet.gold = 3219835433.0;
    fake::g.wallet.blood_shards = 1032;
    fake::g.wallet.material_count = 15;
    fake::g.wallet.materials[0] = 7338;
    fake::g.wallet.materials[3] = 11404;
    fake::g.wallet.materials[10] = 195;
    fake::g.wallet.materials[11] = 54;
    CHECK(LuaPlugin::Load(WritePlugin(root, "wallet",
        "local w = d3hud.wallet()\n"
        "assert(w.gold == 3219835433 and w.blood_shards == 1032 and w.reusable_parts == 7338)\n"
        "assert(w.deaths_breath == 11404 and w.primordial_ashes == 195 and w.greater_rift_keystone == 54 and w.arcane_dust == 0)\n"
        "assert(math.type(w.gold) == 'integer')\n"), host, err) != nullptr);
    CHECK(err.empty());
    d3h_host older = fake::MakeHost();
    older.size = static_cast<uint32_t>(offsetof(d3h_host, get_wallet));
    CHECK(LuaPlugin::Load(WritePlugin(root, "nowalletapi", "assert(d3hud.wallet == nil)"), older, err) != nullptr);

    // Kanai's Cube: nil until the reader has found the data; then the item names by slot, absent keys for empty slots
    fake::g.cube = d3h_cube{};
    CHECK(LuaPlugin::Load(WritePlugin(root, "nocube", "assert(d3hud.cube() == nil)"), host, err) != nullptr);
    fake::g.cube.valid = 1;
    for (uint32_t& gbid : fake::g.cube.gbid) gbid = 0xFFFFFFFFu;
    fake::g.cube.gbid[0] = 0x508DE899u;
    strcpy_s(fake::g.cube.name[0], "In-geom");
    fake::g.cube.gbid[2] = 0xC7350C9Fu;  // a name the host does not know: the plugin still gets something readable
    CHECK(LuaPlugin::Load(WritePlugin(root, "cube",
        "local c = d3hud.cube()\n"
        "assert(c.weapon == 'In-geom' and c.armor == nil and c.universal == nil and c.count == 2)\n"
        "assert(c.jewelry == 'Item C7350C9F')"), host, err) != nullptr);
    CHECK(err.empty());
    d3h_host noCube = fake::MakeHost();
    noCube.size = static_cast<uint32_t>(offsetof(d3h_host, get_cube));
    CHECK(LuaPlugin::Load(WritePlugin(root, "nocubeapi", "assert(d3hud.cube == nil)"), noCube, err) != nullptr);

    // the player's numbers: nil until the reader has read them
    fake::g.player = d3h_player{};
    CHECK(LuaPlugin::Load(WritePlugin(root, "noplayer", "assert(d3hud.player() == nil)\nassert(#d3hud.skills() == 0)"), host, err) != nullptr);
    fake::g.player.valid = 1;
    fake::g.player.hero_class = 3;
    fake::g.player.level = 70;
    fake::g.player.paragon_level = 1280;
    fake::g.player.deaths = 4;
    fake::g.player.life = 500000.f;
    fake::g.player.life_max = 1000000.f;
    fake::g.player.resource_type[0] = 5;
    fake::g.player.resource_type[1] = 255;
    fake::g.player.resource[0] = 125.f;
    fake::g.player.resource_max[0] = 125.f;
    fake::g.player.paragon_xp_to_next = 56000000000.0;
    fake::g.player.move_speed = 1.65f;
    fake::g.player.resist[3] = 940.5f;
    fake::g.skills.clear();
    d3h_skill strafe{};
    strafe.sno = 134030;
    strafe.rune = 4;
    strncpy_s(strafe.name, "Strafe", _TRUNCATE);
    strncpy_s(strafe.code, "DemonHunter_Strafe", _TRUNCATE);
    d3h_skill passive{};
    passive.sno = 155721;
    passive.passive = 1;
    passive.on_cooldown = 1;
    passive.cooldown_duration = 10.f;
    passive.cooldown_remaining = 2.5f;
    passive.timed = 1;
    fake::g.skills = {strafe, passive};
    fake::g.health = d3h_health{};
    fake::g.health.state[0] = 1;
    fake::g.health.state[2] = 2;
    fake::g.health.state[7] = 3;
    fake::g.health.actors_dropped = 17;
    CHECK(LuaPlugin::Load(WritePlugin(root, "player",
        "local p = d3hud.player()\n"
        "assert(p.class == 'Demon Hunter' and p.class_id == 3 and p.level == 70 and p.paragon == 1280)\n"
        "assert(p.life == 500000 and p.life_max == 1000000 and p.deaths == 4)\n"
        "assert(#p.resources == 1 and p.resources[1].name == 'Hatred' and p.resources[1].current == 125)\n"
        "assert(p.paragon_xp_to_next == 56000000000 and math.abs(p.move_speed - 1.65) < 0.001 and p.resist.cold == 940.5)\n"
        "assert(d3hud.frame().skill_count == 2)\n"
        "local s = d3hud.skills()\n"
        "assert(#s == 2 and s[1].name == 'Strafe' and s[1].rune == 4 and s[1].rune_letter == 'D' and not s[1].passive)\n"
        "assert(s[1].sno == 134030 and s[1].code == 'DemonHunter_Strafe' and not s[1].on_cooldown)\n"
        "assert(s[2].passive and s[2].on_cooldown and s[2].cooldown_remaining == 2.5 and s[2].rune_letter == '')\n"
        "local h = d3hud.health()\n"
        "assert(not h.ok and h.actors == 'ok' and h.attributes == 'degraded' and h.wallet == 'missing' and h.records == 'unknown')\n"
        "assert(h.actors_dropped == 17)\n"), host, err) != nullptr);
    CHECK(err.empty());
    d3h_passive pp{};
    pp.sno = 483552;
    pp.slot = 5;
    pp.stacks = 10;
    strncpy_s(pp.name, "Squirt", _TRUNCATE);
    fake::g.passives = {pp};
    CHECK(LuaPlugin::Load(WritePlugin(root, "passives",
        "assert(d3hud.frame().passive_count == 1)\n"
        "local p = d3hud.passives()[1]\n"
        "assert(p.sno == 483552 and p.slot == 5 and p.stacks == 10 and p.name == 'Squirt')\n"), host, err) != nullptr);
    CHECK(err.empty());
    d3h_host older2 = fake::MakeHost();
    older2.size = static_cast<uint32_t>(offsetof(d3h_host, get_player));
    CHECK(LuaPlugin::Load(WritePlugin(root, "noplayerapi", "assert(d3hud.player == nil and d3hud.skills == nil and d3hud.health == nil)"), older2, err) != nullptr);
    fs::remove_all(root, ec);
}

static void TestPluginSwitch() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_plugins_switch";
    std::error_code ec;
    fs::remove_all(root, ec);
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;

    // a plugin that draws on every frame and has a panel
    auto p = LuaPlugin::Load(WritePlugin(root, "draws",
                                         "d3hud.on('frame', function() d3hud.draw_text(0, 0, 0xFFFFFFFF, 'tick') end)\n"
                                         "d3hud.panel{ id = 'p', title = 'P', draw = function(ui) ui.text('panel body') end }"),
                             host, err);
    CHECK(p != nullptr && p->enabled());
    if (p == nullptr) return;
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.drawn.size() == 1);
    p->SetEnabled(false);  // the user's switch: nothing runs any more
    CHECK(!p->enabled());
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.drawn.size() == 1);
    fake::g.lines.clear();
    fake::DrawPanels();
    CHECK(fake::g.lines.size() == 1 && fake::g.lines[0].find("switched off") != std::string::npos);
    p->SetEnabled(true);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.drawn.size() == 2);
    fake::g.lines.clear();
    fake::DrawPanels();
    CHECK(fake::g.lines.size() == 1 && fake::g.lines[0] == "panel body");

    // a plugin that gave up after repeated errors gets another try when it is switched on again
    fake::g.Reset();
    auto bad = LuaPlugin::Load(WritePlugin(root, "bad", "d3hud.on('frame', function() error('boom') end)"), host, err);
    CHECK(bad != nullptr);
    if (bad == nullptr) return;
    for (int i = 0; i < LuaPlugin::kMaxErrors + 2; ++i) fake::Fire(D3H_EVENT_FRAME);
    CHECK(bad->disabled() && bad->errorCount() == LuaPlugin::kMaxErrors);
    bad->SetEnabled(false);
    bad->SetEnabled(true);
    CHECK(!bad->disabled() && bad->errorCount() == 0 && bad->lastError().empty());
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(bad->errorCount() == 1);  // it runs again (and fails again)
    fs::remove_all(root, ec);
}

// ---- movable boxes: placement math (pure) and the Lua binding -----------------------------------------

static void TestBoxes() {
    const Vec2 unset{kBoxUnset, kBoxUnset};
    const Vec2 size{100.f, 40.f};
    // never moved: the corner the plugin asked for
    Vec2 o = BoxOrigin(unset, {0.5f, 0.25f}, size, 1920.f, 1080.f);
    CHECK(o.x == 960.f && o.y == 270.f);
    // moved: where the user put it
    o = BoxOrigin({0.1f, 0.2f}, {0.5f, 0.25f}, size, 1920.f, 1080.f);
    CHECK(std::fabs(o.x - 192.f) < 1e-3f && std::fabs(o.y - 216.f) < 1e-3f);
    // always fully on the screen, also when the screen got smaller or the box bigger
    o = BoxOrigin({1.f, 1.f}, {0.f, 0.f}, size, 1920.f, 1080.f);
    CHECK(o.x == 1820.f && o.y == 1040.f);
    o = BoxOrigin({0.5f, 0.5f}, {0.f, 0.f}, {5000.f, 4000.f}, 1920.f, 1080.f);
    CHECK(o.x == 0.f && o.y == 0.f);
    // dragging
    o = BoxMoved({100.f, 100.f}, {30.f, -250.f}, size, 1920.f, 1080.f);
    CHECK(o.x == 130.f && o.y == 0.f);
    o = BoxMoved({1800.f, 1000.f}, {500.f, 500.f}, size, 1920.f, 1080.f);
    CHECK(o.x == 1820.f && o.y == 1040.f);
    // what is stored round-trips (a fraction, so another resolution keeps the place)
    const Vec2 f = BoxFraction({960.f, 270.f}, 1920.f, 1080.f);
    CHECK(f.x == 0.5f && f.y == 0.25f);
    o = BoxOrigin(f, unset, size, 2560.f, 1440.f);
    CHECK(o.x == 1280.f && o.y == 360.f);
    const Vec2 bad = BoxFraction({10.f, 10.f}, 0.f, 0.f);
    CHECK(bad.x < 0.f && bad.y < 0.f);
}

// ---- images: what a plugin may load, and the Lua binding ---------------------------------------------

static void TestPluginAssets() {
    CHECK(IsPlainImageName("fire.png") && IsPlainImageName("Fire_2-b.png") && IsPlainImageName("a.png"));
    CHECK(!IsPlainImageName(".png") && !IsPlainImageName("") && !IsPlainImageName("fire"));
    CHECK(!IsPlainImageName("fire.jpg") && !IsPlainImageName("fire.PNG") && !IsPlainImageName("fire.png.exe"));
    CHECK(!IsPlainImageName("../fire.png") && !IsPlainImageName("sub/fire.png") && !IsPlainImageName("sub\\fire.png"));
    CHECK(!IsPlainImageName("C:fire.png") && !IsPlainImageName("fi.re.png") && !IsPlainImageName("fire .png"));
    CHECK(!IsPlainImageName(std::string(70, 'a') + ".png"));
    CHECK(!IsPlainImageName(std::string_view("fi\0re.png", 9)));
}

static void TestLuaImage() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_plugins_image";
    std::error_code ec;
    fs::remove_all(root, ec);
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(WritePlugin(root, "pics",
        "local a = d3hud.image('fire.png')\n"
        "assert(a and a.id == 1 and a.w == 48 and a.h == 32)\n"
        "assert(d3hud.image('fire.png').id == 1)  -- the same name is the same picture\n"
        "local m, why = d3hud.image('missing.png')\n"
        "assert(m == nil and why:find('missing.png'))\n"
        "assert(d3hud.image('../secret.png') == nil and d3hud.image('dir/x.png') == nil and d3hud.image('x.jpg') == nil)\n"
        "d3hud.draw_image(a, 10, 20)                       -- its own size\n"
        "d3hud.draw_image(a, 100, 200, 24, 16, 0x80FF0000)  -- scaled and tinted\n"
        "assert(not pcall(d3hud.draw_image, 5, 0, 0))       -- needs the table that image() returned\n",
        "return { name = 'pics', version = '1', api = 4 }"), host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "pics: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.imageNames.size() == 1 && fake::g.imageNames[0] == "fire.png");  // only the one real, plain name got through
    CHECK(fake::g.imagesDrawn.size() == 2);
    if (fake::g.imagesDrawn.size() == 2) {
        const auto& a = fake::g.imagesDrawn[0];
        CHECK(a.layer == D3H_LAYER_OVERLAY && a.image == 1 && a.tint == 0xFFFFFFFFu);
        CHECK(a.rect.x0 == 10.f && a.rect.y0 == 20.f && a.rect.x1 == 58.f && a.rect.y1 == 52.f);
        const auto& b = fake::g.imagesDrawn[1];
        CHECK(b.rect.x0 == 100.f && b.rect.x1 == 124.f && b.rect.y1 == 216.f && b.tint == 0x80FF0000u);
    }

    // a host without images: the binding is absent, so a plugin can check for it
    d3h_host old = fake::MakeHost();
    old.size = static_cast<uint32_t>(offsetof(d3h_host, load_image));
    err.clear();
    CHECK(LuaPlugin::Load(WritePlugin(root, "noimg", "assert(d3hud.image == nil and d3hud.draw_image == nil)"), old, err) != nullptr);
    fs::remove_all(root, ec);
}

static void TestLuaBox() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_plugins_box";
    std::error_code ec;
    fs::remove_all(root, ec);
    fake::g.Reset();
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(WritePlugin(root, "boxes",
        "d3hud.box{ id = 'a', title = 'Box A', x = 0.25, y = 0.5, fill = 0x102030, fill_alpha = 200, padding = 9,\n"
        "            draw = function(x, y) d3hud.log(x .. ' ' .. y) d3hud.draw_text(x, y, 0xFFFFFFFF, 'hi') return 40, 12 end }\n"
        "d3hud.box{ id = 'b', title = 'Box B', border = 0x405060, draw = function(x, y) end }\n",
        "return { name = 'boxes', version = '1', api = 3 }"), host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "boxes: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.boxes.size() == 2);
    const d3h_box_desc& a = fake::g.boxes[0].desc;
    CHECK(fake::g.boxes[0].id == "a" && fake::g.boxes[0].title == "Box A");
    CHECK(a.default_x == 0.25f && a.default_y == 0.5f && a.padding == 9.f);
    CHECK(a.flags == D3H_BOX_FILL_SET && a.fill == ((200u << 24) | 0x102030u));  // a suggested look, with the opacity given
    const d3h_box_desc& b = fake::g.boxes[1].desc;
    CHECK(b.default_x == 0.4f && b.default_y == 0.3f && b.padding == 0.f);       // defaults
    CHECK(b.flags == D3H_BOX_BORDER_SET && b.border == ((160u << 24) | 0x405060u));  // the default opacity of a border

    // the host calls draw with the corner of the content; the plugin says how much room it used
    fake::DrawBoxes();
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "480.0 540.0");
    CHECK(fake::g.boxes[0].size.x == 40.f && fake::g.boxes[0].size.y == 12.f);
    CHECK(fake::g.drawn.size() == 1 && fake::g.drawn[0] == "hi");
    CHECK(fake::g.boxes[1].size.x == 0.f && fake::g.boxes[1].size.y == 0.f);  // nothing returned: nothing to show

    // switched off: nothing is drawn and no room is taken
    p->SetEnabled(false);
    fake::g.drawn.clear();
    fake::DrawBoxes();
    CHECK(fake::g.drawn.empty() && fake::g.boxes[0].size.x == 0.f);
    p->SetEnabled(true);

    // a host without boxes: the binding is simply absent
    d3h_host old = fake::MakeHost();
    old.size = static_cast<uint32_t>(offsetof(d3h_host, register_box));
    err.clear();
    CHECK(LuaPlugin::Load(WritePlugin(root, "nobox", "assert(d3hud.box == nil)"), old, err) != nullptr);
    // a box needs an id and a title
    fake::g.boxes.clear();
    err.clear();
    CHECK(LuaPlugin::Load(WritePlugin(root, "badbox", "d3hud.box{ id = 'x', draw = function() end }"), host, err) == nullptr);
    CHECK(fake::g.boxes.empty());
    fs::remove_all(root, ec);
}

static void TestTimeTracker() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"timetracker", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "timetracker: %s\n", err.c_str());
        return;
    }
    CHECK(p->manifest().name == "timetracker" && fake::g.pages.size() == 1 && fake::g.panels.size() == 1);

    auto tick = [&](double ms, uint32_t world, uint32_t uiFlags = 0) {
        fake::g.frame.time_ms = ms;
        fake::g.frame.world_sno = world;
        fake::g.frame.ui_flags = uiFlags;
        fake::Fire(D3H_EVENT_SNAPSHOT);
    };
    // 10 s in an unassigned world, then assign it to Town and stay 20 s, 30 s in a rift, a stall that is not
    // counted, 10 s in a greater rift
    double t = 0;
    for (int i = 0; i <= 10; ++i, t += 1000) tick(t, 1000);
    fake::g.comboPick = 1;  // "Town" is the first area
    fake::DrawPages();
    fake::g.comboPick = 0;
    for (int i = 0; i < 20; ++i, t += 1000) tick(t, 1000);
    for (int i = 0; i < 30; ++i, t += 1000) tick(t, 2000, D3H_UI_RIFT);
    t += 20000;
    tick(t, 2000);  // after the stall only the reference time moves
    for (int i = 0; i < 10; ++i) {
        t += 1000;
        tick(t, 2000, D3H_UI_RIFT | D3H_UI_GREATER_RIFT);
    }

    std::string totals;
    CHECK(fake::g.settings.GetString("timetracker.totals", totals));
    CHECK(totals.find("Town=") != std::string::npos && totals.find("Rift=") != std::string::npos);  // saved every 30 s

    fake::g.lines.clear();
    fake::DrawPages();
    std::string page;
    for (const std::string& l : fake::g.lines) page += l + "\n";
    CHECK(page.find("This session") != std::string::npos && page.find("All time") != std::string::npos);
    CHECK(page.find("Town") != std::string::npos && page.find("Greater Rift") != std::string::npos);
    // session: Other 10 s, Town 20 s, Rift 30 s, Greater Rift 10 s, together 70 s
    CHECK(page.find("42.9%") != std::string::npos);  // Rift 30 / 70
    CHECK(page.find("total 0:01:10") != std::string::npos);
    CHECK(!p->disabled());

    // the split on the screen is a box: the plugin draws the percentages, the host the fill and border
    CHECK(fake::g.settings.SetNumber("timetracker.show_hud", 1));
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    fake::g.drawn.clear();
    fake::DrawBoxes();
    CHECK(fake::g.boxes.size() == 1 && !fake::g.drawn.empty() && fake::g.drawn[0].find("Rift 43%") != std::string::npos);
    CHECK(fake::g.boxes[0].size.x > 50.f && fake::g.boxes[0].size.y > 5.f);

    // the dock panel shows the same split
    fake::g.lines.clear();
    fake::DrawPanels();
    page.clear();
    for (const std::string& l : fake::g.lines) page += l + "\n";
    CHECK(page.find("This session") != std::string::npos && page.find("42.9%") != std::string::npos);

    // the totals survive a restart: a new plugin instance reads them from the stored setting
    fake::g.subs.clear();
    fake::g.pages.clear();
    fake::g.panels.clear();
    p.reset();
    p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"timetracker", host, err);
    CHECK(p != nullptr);
    fake::g.lines.clear();
    fake::DrawPages();
    page.clear();
    for (const std::string& l : fake::g.lines) page += l + "\n";
    CHECK(page.find("nothing recorded yet") != std::string::npos);  // this session is empty again ...
    CHECK(page.find("Town") != std::string::npos);                  // ... but the all-time table is not
}

// The shared Lua libraries (plugins/lib): d3hud.require, and the standard way to draw.
// The instruction budget counts everything a call of the plugin sets in motion, and nothing in the plugin can go on after it.
static void TestLuaBudget() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_budget";
    std::error_code ec;
    fs::remove_all(root, ec);
    const d3h_host host = fake::MakeHost();
    std::string err;
    const auto load = [&](const char* folder, const std::string& code) {
        fake::g.Reset();
        auto p = LuaPlugin::Load(WritePlugin(root, folder, code), host, err);
        CHECK(p != nullptr);
        if (p == nullptr) fprintf(stderr, "%s: %s\n", folder, err.c_str());
        return p;
    };
    const std::pair<const char*, const char*> endless[] = {
        {"plain", "while true do end"},
        {"pcall", "while true do pcall(function() while true do end end) end"},
        {"nested", "local function f(n) while true do if n > 0 then pcall(f, n - 1) end end end f(5)"},
        {"coroutines", "while true do coroutine.wrap(function() pcall(function() while true do end end) end)() end"},
        {"halves", "for k = 1, 2 do coroutine.wrap(function() local n = 0 for i = 1, 600000 do n = n + 1 end end)() end"},
        {"handler", "xpcall(function() while true do end end, function() while true do end end)"},
        {"close", "coroutine.wrap(function()\n"
                  "  local x <close> = setmetatable({}, { __close = function() while true do end end })\n"
                  "  while true do end\n"
                  "end)()"},
        {"closed", "local co = coroutine.create(function() while true do end end)\n"
                   "while true do coroutine.resume(co) coroutine.close(co) end"}};
    for (const auto& [name, body] : endless) {
        const auto p = load(name, std::string("d3hud.on('frame', function()\n") + body + "\nend)");
        if (p == nullptr) continue;
        for (int call = 1; call <= 2; ++call) {
            fake::Fire(D3H_EVENT_FRAME);
            CHECK(p->errorCount() == call && p->lastError().find("instructions") != std::string::npos);
            if (p->errorCount() != call) fprintf(stderr, "%s: %d error(s) after %d call(s): %s\n", name, p->errorCount(), call, p->lastError().c_str());
        }
    }
    // every call has a budget of its own, also for a coroutine that goes on from frame to frame
    const auto steady = load("steady", "local co = coroutine.wrap(function()\n"
                                       "  while true do local n = 0 for i = 1, 600000 do n = n + 1 end coroutine.yield() end\n"
                                       "end)\n"
                                       "d3hud.on('frame', function() co() end)");
    for (int i = 0; i < 10; ++i) fake::Fire(D3H_EVENT_FRAME);
    CHECK(steady != nullptr && steady->errorCount() == 0);
    // finalizers run without hooks, so there are none; setmetatable is otherwise what it always was
    CHECK(load("nofinalizer", "assert(not pcall(setmetatable, {}, { __gc = function() end }))\n"
                              "local mt = { __index = { a = 1 } }\n"
                              "do\n"
                              "  local late = setmetatable({}, mt)\n"
                              "  mt.__gc = function() while true do end end\n"  // added afterwards: Lua does not look at it
                              "  assert(late.a == 1 and getmetatable(late) == mt)\n"
                              "end\n"
                              "for i = 1, 200000 do local garbage = { i } end\n"
                              "local t = {}\n"
                              "assert(setmetatable(t, { __metatable = 'locked' }) == t and getmetatable(t) == 'locked')\n"
                              "assert(not pcall(setmetatable, t, nil) and not pcall(setmetatable, 1, {}) and not pcall(setmetatable, {}))\n"
                              "local plain = setmetatable({}, { __len = function() return 7 end })\n"
                              "assert(#plain == 7 and #setmetatable(plain, nil) == 0)") != nullptr);
    fs::remove_all(root, ec);
}

static void TestLuaLibraries() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / L"d3hud_libs_\u00e9";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    fs::copy(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"lib", root / L"lib", fs::copy_options::recursive, ec);
    CHECK(!ec);
    {
        File f = OpenFile(root / L"lib" / L"selfref.lua", L"wb");
        const char* src = "return d3hud.require('selfref')";
        fwrite(src, 1, strlen(src), f);
    }
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto load = [&](const char* folder, const std::string& code) {
        const fs::path dir = WritePlugin(root, folder, code);
        err.clear();
        return LuaPlugin::Load(dir, host, err);
    };

    // pure helpers
    auto pure = load("pure", R"lua(
local draw, fmt, store = d3hud.require("draw"), d3hud.require("fmt"), d3hud.require("store")
assert(draw.contrast(0xFFC040, 112) == draw.WHITE, "amber on a translucent fill: white text")
assert(draw.contrast(0xFFFFFF, 255) == draw.BLACK, "a solid white fill: black text")
assert(draw.contrast(0x000000, 112) == draw.WHITE)
assert(draw.argb(0x102030, 0x80) == 0x80102030 and draw.argb(0x102030) == 0xFF102030)
assert(fmt.hms(3725) == "1:02:05" and fmt.pct(0.427) == "43%")
assert(fmt.big(999) == "999" and fmt.big(1000) == "1.00K" and fmt.big(45600) == "45.6K" and fmt.big(1234567) == "1.23M")
assert(fmt.big(1.5e12) == "1.50T" and fmt.big(0) == "0" and fmt.dur(3.14) == "3.1s" and fmt.dur(75) == "1:15")
assert(fmt.pretty("x1_Fallen_Champion") == "Fallen Champion" and fmt.pretty("FallenHound") == "Fallen Hound")
assert(fmt.grouped(1234567) == "1,234,567" and fmt.grouped(999) == "999" and fmt.grouped(0) == "0" and fmt.grouped(1000) == "1,000")
assert(fmt.grouped(-1234) == "-1,234" and fmt.grouped(3219835433.0) == "3,219,835,433")
assert(fmt.clock(75.4) == "1:15" and fmt.clock(9) == "0:09" and fmt.clock(-3) == "0:00" and fmt.clock(59.6) == "1:00")
assert(fmt.trim("  a b \t") == "a b" and fmt.trim("") == "")
local typed = fmt.split_list(" Foo, bar ,,Foo ,baz ")
assert(#typed == 4 and typed[1] == "Foo" and typed[2] == "bar" and typed[3] == "Foo" and typed[4] == "baz")
typed = fmt.split_list(" Foo, bar ,,Foo ,baz ", { lower = true, unique = true })
assert(#typed == 3 and typed[1] == "foo" and typed[3] == "baz")
assert(#fmt.split_list("a;b ; c", { sep = ";" }) == 3 and #fmt.split_list("") == 0 and #fmt.split_list(" , ,") == 0)
assert(type(draw.line_height(1)) == "number")
assert(store.pack_map({ b = 2, a = 1 }) == "a=1;b=2")
assert(store.unpack_map("a=1;b=2", { number = true }).b == 2 and store.unpack_map("a=x;b=y").a == "x")
assert(store.pack_map({ k = 1.5 }, { sep = ",", format = function(v) return string.format("%.1f", v) end }) == "k=1.5")
local m = store.unpack_map("molten=1,frozen=2", { sep = ",", number = true })
assert(m.molten == 1 and m.frozen == 2)
local l = store.unpack_list("a,b,c")
assert(#l == 3 and store.pack_list(l) == "a,b,c" and #store.unpack_list("") == 0)
assert(d3hud.require("draw") == draw, "a library is loaded once")
assert(not pcall(d3hud.require, "../evil") and not pcall(d3hud.require, "C:/x") and not pcall(d3hud.require, "nosuchlib"))
assert(not pcall(d3hud.require, "selfref"), "a library that requires itself is an error, not an endless loop")
)lua");
    CHECK(pure != nullptr);
    if (pure == nullptr) fprintf(stderr, "libs: %s\n", err.c_str());

    // paragon experience, from the level and what is missing for the next one
    fake::g.Reset();
    const auto counter = load("counter", "local gained = d3hud.require('paragon').counter()\n"
                                         "d3hud.on('snapshot', function() d3hud.log(string.format('%.0f', gained(d3hud.player()))) end)");
    CHECK(counter != nullptr);
    double clock = 0.0;
    const auto read = [&](int level, double missing) {  // one snapshot; level -1: no character
        fake::g.frame.time_ms = clock += 100.0;
        fake::g.player.valid = level >= 0;
        fake::g.player.paragon_level = level;
        fake::g.player.paragon_xp_to_next = missing;
        fake::Fire(D3H_EVENT_SNAPSHOT);
        return fake::g.logs.empty() ? -1.0 : atof(fake::g.logs.back().c_str());
    };
    const auto stay = [&](int level, double missing) {  // long enough to count
        for (int i = 0; i < 12; ++i) (void)read(level, missing);
        return read(level, missing);
    };
    const auto slip = [&](int level, double missing) {  // a reading that was wrong: the reader repeats it for a few snapshots
        for (int i = 0; i < 4; ++i) (void)read(level, missing);
    };
    CHECK(stay(500, 1000) == 0 && stay(500, 900) == 100 && stay(500, 200) == 800);
    CHECK(stay(501, 1010) == 1000);  // the rest of the old level
    // a big reward over three levels: the rest of the first, two whole ones (at least 1010 each), 310 of the next
    CHECK(stay(504, 700) == 1000 + 1010 + 2 * 1010 + 310);
    CHECK(stay(504, 50) == 4340 + 650);
    // a new level with the old experience or the other way round, half a number
    slip(505, 50);
    CHECK(stay(505, 1030) == 4990 + 50);
    slip(505, 5);
    CHECK(stay(505, 1020) == 5040 + 10);
    slip(505, 1040);
    CHECK(stay(506, 1040) == 5050 + 1020);
    // numbers that are not there, for as long as you like
    CHECK(stay(506, 0) == 6070 && stay(0, 1040) == 6070 && stay(0, 0) == 6070 && stay(-1, 0) == 6070);
    CHECK(stay(506, 1000) == 6070 + 40);
    // another character after the menu: its level is no gain, what it earns is
    CHECK(stay(-1, 0) == 6110 && stay(1500, 90000) == 6110 && stay(1500, 89000) == 6110 + 1000);
    CHECK(stay(-1, 0) == 7110 && stay(200, 500) == 7110 && stay(200, 100) == 7110 + 400);
    CHECK(stay(201, 400) == 7510 + 100 + 100);  // what the high levels take says nothing here
    for (int missing = 399; missing >= 300; --missing) (void)read(201, missing);  // a steady stream, level-up included
    for (int missing = 600; missing > 500; --missing) (void)read(202, missing);
    CHECK(stay(202, 500) == 7710 + 400 + 100);
    CHECK(counter == nullptr || counter->errorCount() == 0);

    // tags: a translucent fill and a border in the colour, black / white text; what does not fit is left out
    fake::g.Reset();
    auto tags = load("tags", R"lua(
local draw = d3hud.require("draw")
d3hud.on("frame", function()
    draw.tag(10, 10, "Molten", 0xFF6A3D, 1)
    local w, h = draw.tags(100, 50, { {text = "AAAA", color = 0xFF0000}, {text = "BBBB", color = 0x00FF00}, {text = "CCCC", color = 0x0000FF} }, 1, 80)
    d3hud.log(w .. " " .. h)
end)
)lua");
    CHECK(tags != nullptr);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(!tags->disabled());
    // Molten: fill + border; two of the three AAAA/BBBB/CCCC tags fit into 80 px: two rects and one text each
    CHECK(fake::g.rects.size() == 2 + 2 * 2);
    CHECK(fake::g.drawn.size() == 3 && fake::g.drawn[0] == "Molten" && fake::g.drawn[1] == "AAAA" && fake::g.drawn[2] == "BBBB");
    CHECK(fake::g.logs.size() == 1 && fake::g.logs[0] == "71.0 19.0");  // 34 + 3 + 34 wide, 13 + 6 tall

    // tag_rows leaves nothing out: what does not fit goes on below, and a tag that is too wide has a row of its own
    fake::g.Reset();
    auto rows = load("tagrows", R"lua(
local draw = d3hud.require("draw")
local function tag(text) return { text = text, color = 0xFF0000 } end
d3hud.on("frame", function()
    d3hud.log(table.concat({ draw.tag_rows(100, 50, { tag("AAAA"), tag("BBBB"), tag("CCCC") }, 1, 80) }, " "))
    d3hud.log(table.concat({ draw.tag_rows(100, 50, { tag("DD"), tag("a very long one"), tag("EE") }, 1, 80, { anchor = "center" }) }, " "))
    d3hud.log(table.concat({ draw.tag_rows(100, 50, {}, 1, 80) }, " "))
    d3hud.log(table.concat({ draw.tags(100, 50, {}, 1, 80) }, " "))
end)
)lua");
    CHECK(rows != nullptr);
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(rows != nullptr && rows->errorCount() == 0);
    CHECK((fake::g.drawn == std::vector<std::string>{"AAAA", "BBBB", "CCCC", "DD", "a very long one", "EE"}));
    CHECK(fake::g.logs.size() == 4 && fake::g.logs[0] == "71.0 41.0");  // two rows: 19 + 3 + 19
    CHECK(fake::g.logs.size() == 4 && fake::g.logs[1] == "111.0 63.0" && fake::g.logs[2] == "0 0" && fake::g.logs[3] == "0 0");
    if (fake::g.rects.size() == 12) {  // two per tag: fill and border
        CHECK(fake::g.rects[0].x0 == 100.f && fake::g.rects[2].x0 == 137.f && fake::g.rects[2].y0 == 50.f);
        CHECK(fake::g.rects[4].x0 == 100.f && fake::g.rects[4].y0 == 72.f);
        CHECK(fake::g.rects[8].x0 == 100.f - 111.f / 2 && fake::g.rects[8].x1 == 100.f + 111.f / 2);  // centred
    } else {
        CHECK(false);
    }
    fs::remove_all(root, ec);
}

// plugins/damagemeter: damage from how the life of elites falls
static d3h_effect FxEntry(uint32_t sno, int32_t kind, float duration, float remaining, const char* name, const char* code,
                          int32_t stacks = 1, bool timed = true) {
    d3h_effect e{};
    e.size = sizeof(e);
    e.sno = sno;
    e.kind = kind;
    e.stacks = stacks;
    e.duration = duration;
    e.remaining = timed ? remaining : 0.f;
    e.elapsed = timed ? duration - remaining : 0.f;
    e.timed = timed ? 1 : 0;
    strncpy_s(e.name, sizeof(e.name), name, _TRUNCATE);
    strncpy_s(e.code, sizeof(e.code), code, _TRUNCATE);
    return e;
}

// The rift log plugin follows a greater rift from the rift bar, the death counter and the paragon experience counter.
static void TestRiftLogPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"riftlog", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "riftlog: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.settings.SetString("riftlog.tracked", "266258:Pylon"));
    fake::g.player.valid = 1;
    fake::g.player.deaths = 5;
    fake::g.player.last_rift_level = 119;
    fake::g.player.paragon_level = 800;
    fake::g.player.paragon_xp_to_next = 1000000000.0;
    d3h_effect pylon{};
    pylon.sno = 266258;
    pylon.kind = D3H_EFFECT_BUFF;
    pylon.timed = 1;
    pylon.remaining = 30.f;
    auto snap = [&](double seconds, bool rift, float progress) {
        fake::g.frame.time_ms = seconds * 1000.0;
        fake::g.frame.ui_flags = rift ? (D3H_UI_RIFT | D3H_UI_GREATER_RIFT) : 0u;
        fake::g.frame.rift_progress = progress;
        fake::g.frame.rift_timer_fraction = rift ? static_cast<float>(seconds / 900.0) : -1.f;
        fake::Fire(D3H_EVENT_SNAPSHOT);
    };
    // 100 s in the rift in 1 s steps; the pylon is up for the first 40 s, the guardian appears at 80 s, one death at 50 s
    fake::g.effects.clear();
    for (int t = 0; t <= 100; ++t) {
        fake::g.effects.clear();
        if (t < 40) fake::g.effects.push_back(pylon);
        fake::g.player.deaths = t >= 50 ? 6 : 5;
        fake::g.player.paragon_xp_to_next = 1000000000.0 - t * 1000000.0;
        snap(t, true, t >= 80 ? 1.f : t / 100.f);
    }
    for (int t = 101; t <= 110; ++t) snap(t, false, 0.f);  // the bar is gone: the run is over
    std::string history;
    CHECK(fake::g.settings.GetString("riftlog.history", history));
    // greater rift, level 119, 100 s, guardian at 80 s, 1 death, 100 million xp, 800 s left, pylon up 39 of 100 s
    CHECK(history.rfind("G,119,100,80,1,100000000,", 0) == 0);
    CHECK(history.find("266258:Pylon:39") != std::string::npos);  // 39 of 100 counted seconds (the first snapshot has no step)
    // a rift of a few seconds is not a run
    for (int t = 200; t < 205; ++t) snap(t, true, 0.1f);
    for (int t = 205; t < 215; ++t) snap(t, false, 0.f);
    std::string after;
    CHECK(fake::g.settings.GetString("riftlog.history", after) && after == history);

    // 10 million xp per second for 100 s with a level-up in the middle, and a reward of 300 million just after the bar has gone
    const auto earn = [&](int t, double million) {
        const bool next = million >= 500.0;
        fake::g.player.paragon_level = next ? 801 : 800;
        fake::g.player.paragon_xp_to_next = ((next ? 2500.0 : 500.0) - million) * 1e6;
        snap(300 + t, t >= 0 && t <= 100, std::max(t, 0) / 200.f);
    };
    for (int t = -5; t < 0; ++t) earn(t, 0.0);
    for (int t = 0; t <= 100; ++t) earn(t, 10.0 * t);
    for (int t = 101; t <= 110; ++t) earn(t, 1300.0);
    CHECK(fake::g.settings.GetString("riftlog.history", after));
    CHECK(after.rfind("G,119,101,-1,0,1300000000,", 0) == 0);  // 101: the step into the rift counts too
    CHECK(p->errorCount() == 0);
}

// The Player panel counts experience whether it is open or not.
static void TestPlayerStatsPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    const auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"playerstats", host, err);
    CHECK(p != nullptr && fake::g.panels.size() == 1);
    if (p == nullptr) {
        fprintf(stderr, "playerstats: %s\n", err.c_str());
        return;
    }
    const auto snap = [&](int seconds, int level, double millionMissing) {
        fake::g.frame.time_ms = 5000.0 + seconds * 1000.0;
        fake::g.player.valid = level > 0;
        fake::g.player.paragon_level = level;
        fake::g.player.paragon_xp_to_next = millionMissing * 1e6;
        fake::Fire(D3H_EVENT_SNAPSHOT);
    };
    const auto shown = [&](const char* press = "") {
        fake::g.lines.clear();
        fake::g.press = press;
        fake::DrawPanels();
        fake::g.press.clear();
        for (const std::string& l : fake::g.lines)
            if (l.starts_with("gained in ")) return l;
        return std::string();
    };
    snap(0, 0, 0);  // no character yet
    CHECK(shown().empty());
    // 10 million per second with a level-up in the middle; a reading counts when the next one has agreed with it
    for (int t = 0; t < 50; ++t) snap(t, 700, 500 - 10 * t);
    for (int t = 50; t <= 101; ++t) snap(t, 701, 2000 - 10 * (t - 50));
    CHECK(shown() == "gained in 0:01:41: 1.00B  (35.6B per hour)");
    (void)shown("count the experience from now");
    snap(102, 701, 1480);
    CHECK(shown().starts_with("gained in 0:00:00: 0 "));
    snap(112, 701, 1380);
    snap(113, 701, 1370);
    CHECK(shown() == "gained in 0:00:11: 110M  (36.0B per hour)");
    CHECK(p->errorCount() == 0);
}

static void TestGroundEffectsPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"groundeffects", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "groundeffects: %s\n", err.c_str());
        return;
    }
    const char* kOculus = "p2_itemPassive_unique_ring_017_dome";
    const char* kTeal = "p2_itemPassive_unique_ring_017_dome_teal";
    fake::g.frame.player_pos = {100.f, 100.f};
    auto circle = [&](uint64_t id, const char* name, float x) {
        d3h_actor a = fake::Actor(D3H_ACTOR_GROUND_EFFECT, x, -1.f, name);
        a.id = id;
        a.pos = {x, 100.f};
        return a;
    };
    auto snap = [&](double seconds, std::vector<d3h_actor> actors) {
        fake::g.frame.time_ms = seconds * 1000.0;
        fake::g.actors = std::move(actors);
        fake::Fire(D3H_EVENT_SNAPSHOT);
    };
    auto frame = [&] {
        fake::g.segments.clear();
        fake::g.drawn.clear();
        fake::Fire(D3H_EVENT_FRAME);
    };
    auto said = [&](const char* text) {
        for (const std::string& d : fake::g.drawn)
            if (d == text) return true;
        return false;
    };

    CHECK(fake::g.settings.SetNumber("groundeffects.clock", 0));  // the plain rings first, the clock at the end

    // nothing on the ground: nothing drawn
    snap(1.0, {fake::Actor(D3H_ACTOR_RARE, 130.f, 1.f, "Rare")});
    frame();
    CHECK(fake::g.segments.empty());

    // an Oculus circle 30 units away, first seen at 1.0 s; at 3.4 s it has 5.0 s of its 7.4 left
    snap(1.0, {circle(7, kOculus, 130.f)});
    snap(3.4, {circle(7, kOculus, 130.f)});
    frame();
    CHECK(fake::g.segments.size() == 56);  // one ring, joined end to end
    CHECK(!fake::g.segments.empty() && fake::g.segments[0].color == 0xD27FDFFFu);  // the Oculus colour, not "inside"
    CHECK(said("Oculus 5.0"));

    // standing in it: the ring turns to the "inside" colour and gets thicker
    fake::g.frame.player_pos = {131.f, 100.f};
    snap(3.5, {circle(7, kOculus, 130.f)});
    frame();
    CHECK(!fake::g.segments.empty() && fake::g.segments[0].color == 0xFF70FF70u);
    CHECK(!fake::g.segments.empty() && fake::g.segments[0].thickness > 2.5f);
    fake::g.frame.player_pos = {100.f, 100.f};

    // a coloured variant is the altar's; each kind can be switched off on its own
    snap(4.0, {circle(7, kOculus, 130.f), circle(8, kTeal, 160.f)});
    frame();
    CHECK(fake::g.segments.size() == 112);
    CHECK(said("Cooldowns faster 7.4"));
    CHECK(fake::g.segments.size() > 56 && fake::g.segments[56].color == 0xD25CE07Cu);  // the green circle in its own colour
    snap(4.0, {circle(9, "p75_itemPassive_unique_ring_017_dome_purple_red", 160.f)});
    frame();
    CHECK(said("Damage +50% 7.4"));
    snap(4.0, {circle(9, "p2_itemPassive_unique_ring_017_dome_blue", 160.f)});
    frame();
    CHECK(said("Resource cost -50% 7.4"));
    snap(4.0, {circle(9, "p2_itemPassive_unique_ring_017_dome_red", 160.f)});
    frame();
    CHECK(said("Altar red 7.4"));  // a variant not known yet keeps its colour name
    snap(4.0, {circle(7, kOculus, 130.f), circle(8, kTeal, 160.f)});
    frame();
    CHECK(fake::g.settings.SetNumber("groundeffects.altar", 0));
    frame();
    CHECK(fake::g.segments.size() == 56);
    CHECK(fake::g.settings.SetNumber("groundeffects.altar", 1));

    // the radius is the option's, in world units: the ring's points lie that far from the centre
    CHECK(fake::g.settings.SetNumber("groundeffects.radius_oculus", 20));
    snap(4.1, {circle(7, kOculus, 130.f)});
    frame();
    float widest = 0.f;
    for (const auto& s : fake::g.segments) widest = std::max(widest, std::abs(s.a.x - 130.f));
    CHECK(std::abs(widest - 20.f) < 0.01f);

    // the areas monsters leave: their own radius and colour; a countdown only where their life is known; unknown names ignored
    snap(5.0, {circle(11, "monsterAffix_Desecrator_damage_AOE", 160.f), circle(12, "monsterAffix_Molten_deathStart_Proxy", 160.f),
               circle(13, "monsterAffix_Desecrator_telegraph", 160.f)});
    frame();
    CHECK(fake::g.segments.size() == 112);
    CHECK(!fake::g.segments.empty() && fake::g.segments[0].color == 0xD2FF5050u);
    CHECK(said("Molten blast 3.0") && !said("Desecrator 3.0"));
    float reach = 0.f;
    for (const auto& seg : fake::g.segments) reach = std::max(reach, std::abs(seg.a.x - 160.f));
    CHECK(std::abs(reach - 13.f) < 0.01f);  // the larger of the two (13 and 8)
    CHECK(fake::g.settings.SetNumber("groundeffects.hostile", 0));
    frame();
    CHECK(fake::g.segments.empty());
    CHECK(fake::g.settings.SetNumber("groundeffects.hostile", 1));

    // a circle that went and a new one with its id start the countdown again
    snap(9.0, {});
    snap(9.5, {circle(7, kOculus, 130.f)});
    frame();
    CHECK(said("Oculus 7.4"));

    // the clock: half of the life gone = half of the ring faint, plus the hand from the middle; the hostile area without a
    // known life stays a plain ring
    CHECK(fake::g.settings.SetNumber("groundeffects.clock", 1));
    snap(20.0, {circle(21, kOculus, 130.f)});
    snap(23.7, {circle(21, kOculus, 130.f)});  // 3.7 of 7.4 s left
    frame();
    int solid = 0, faint = 0;
    for (const auto& s : fake::g.segments) {
        if (s.color == 0xD27FDFFFu) ++solid;
        if (s.color == 0x3C7FDFFFu) ++faint;
    }
    CHECK(solid == 29 && faint == 28);  // 28 ring segments still to come plus the hand; 28 gone
    CHECK(fake::g.segments.size() == 57);
    float topmost = 1e9f;  // the clock starts at 12 o'clock: the first segment begins at the highest point of the ring
    for (const auto& s : fake::g.segments) topmost = std::min(topmost, s.a.y);
    CHECK(!fake::g.segments.empty() && std::abs(fake::g.segments[0].a.y - topmost) < 0.01f);
    snap(24.0, {circle(22, "monsterAffix_Desecrator_damage_AOE", 160.f)});
    frame();
    CHECK(fake::g.segments.size() == 56);
    snap(24.1, {circle(7, kOculus, 130.f)});

    // the list is a setting: it starts as the built-in areas, and an entry added by the user is drawn with its own radius,
    // seconds and label, while one taken out is not drawn any more
    std::string list;
    CHECK(fake::g.settings.GetString("groundeffects.list", list) && list == kDefaultGroundEffects);
    CHECK(fake::g.settings.SetString("groundeffects.list", "My_Area:20:4:Mine, monsteraffix_molten_firering, bare_name"));
    snap(30.0, {circle(31, "my_area", 160.f), circle(32, "Monsteraffix_Molten_FireRing", 160.f), circle(33, "bare_name", 160.f),
                circle(34, "monsterAffix_Desecrator_damage_AOE", 160.f)});
    frame();
    CHECK(fake::g.segments.size() == 168);  // my_area, the firering (radius from the default: none given, 10) and bare_name; the desecrator is out
    CHECK(said("Mine 4.0") && !said("Desecrator 3.0"));
    float reachMax = 0.f;
    for (const auto& seg : fake::g.segments) reachMax = std::max(reachMax, std::abs(seg.a.x - 160.f));
    CHECK(std::abs(reachMax - 20.f) < 0.01f);
    CHECK(fake::g.settings.SetString("groundeffects.list", std::string(kDefaultGroundEffects)));

    // the big map hides the rings
    fake::g.frame.ui_flags = D3H_UI_BIG_MAP;
    frame();
    CHECK(fake::g.segments.empty());

    if (p->disabled()) fprintf(stderr, "groundeffects: %s", p->lastError().c_str());
    CHECK(!p->disabled());
}

static void TestCorpsesPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"corpses", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "corpses: %s\n", err.c_str());
        return;
    }
    auto ground = [](const char* name, float x) {
        d3h_actor a = fake::Actor(D3H_ACTOR_GROUND_EFFECT, x, -1.f, name);
        a.pos = {x, 100.f};
        return a;
    };
    auto show = [] {
        fake::g.segments.clear();
        fake::Fire(D3H_EVENT_SNAPSHOT);
        fake::Fire(D3H_EVENT_FRAME);
        return fake::g.segments.size();
    };
    const char* kCorpse = "P6_Necro_Corpse_Flesh";
    fake::g.player.valid = 1;
    fake::g.player.hero_class = static_cast<int32_t>(HeroClass::Necromancer);

    // one ring per corpse, of the radius and colour set; other ground effects are not this plugin's
    fake::g.actors = {ground(kCorpse, 130.f), ground(kCorpse, 160.f), ground("monsterAffix_Desecrator_damage_AOE", 190.f)};
    CHECK(show() == 32);
    CHECK(!fake::g.segments.empty() && fake::g.segments[0].color == 0xDC40FFB0u);
    CHECK(!fake::g.segments.empty() && std::abs(fake::g.segments[0].a.x - 132.5f) < 0.01f);

    // a corpse down a stair: the ring is at its height, not at the player's
    const float level = fake::g.segments.empty() ? 0.f : fake::g.segments[0].a.y;
    fake::g.actors[0].height_above_player = -8.f;
    CHECK(show() == 32);
    CHECK(!fake::g.segments.empty() && std::abs(fake::g.segments[0].a.y - (level + 8.f)) < 0.01f);

    // a used corpse is gone from the list, and so is its ring
    fake::g.actors = {ground(kCorpse, 160.f)};
    CHECK(show() == 16);

    // the big map hides them; another class cannot use them; an unknown class (not read yet) sees them
    fake::g.frame.ui_flags = D3H_UI_BIG_MAP;
    CHECK(show() == 0);
    fake::g.frame.ui_flags = 0;
    fake::g.player.hero_class = static_cast<int32_t>(HeroClass::Wizard);
    CHECK(show() == 0);
    fake::g.player.hero_class = static_cast<int32_t>(HeroClass::Unknown);
    CHECK(show() == 16);
    fake::g.player.valid = 0;
    CHECK(show() == 16);

    if (p->disabled()) fprintf(stderr, "corpses: %s", p->lastError().c_str());
    CHECK(!p->disabled());
}

// The list of the areas monsters leave: its syntax, the settings file it is read from, and what the reader makes of it.
static void TestGroundEffectList() {
    const std::vector<GroundEffectSpec> defaults = ParseGroundEffects(kDefaultGroundEffects);
    CHECK(defaults.size() == 13);
    CHECK(defaults.size() == 13 && defaults[0].name == "monsteraffix_frozen_iceclusters" && defaults[0].radius == 15.8f &&
          defaults[0].life == 3.f && defaults[0].label == "Frozen ball");
    CHECK(defaults.size() == 13 && defaults[2].life == 0.f && defaults[2].label == "Molten");

    // spaces around parts, any case, missing and bad numbers, empty entries
    const std::vector<GroundEffectSpec> mine = ParseGroundEffects("  My_Area : 12 , baz:x:-3:, ,:5, qux ,Long:1:2:The Label");
    CHECK(mine.size() == 4);
    CHECK(mine.size() == 4 && mine[0].name == "my_area" && mine[0].radius == 12.f && mine[0].life == 0.f && mine[0].label.empty());
    CHECK(mine.size() == 4 && mine[1].name == "baz" && mine[1].radius == 0.f && mine[1].life == 0.f);
    CHECK(mine.size() == 4 && mine[2].name == "qux");
    CHECK(mine.size() == 4 && mine[3].radius == 1.f && mine[3].life == 2.f && mine[3].label == "The Label");
    CHECK(ParseGroundEffects("").empty() && ParseGroundEffects(" , ,").empty());

    // a value in the plugin settings file (plugins.ini): lines of key=value, the value escaped
    std::string v;
    const std::string ini = "# comment\r\nconvention.hud=1\r\ngroundeffects.list=a:1, b\\\\c\\nd\r\ngroundeffects.listing=no\r\n";
    CHECK(IniValue(ini, "groundeffects.list", &v) && v == "a:1, b\\c\nd");
    CHECK(!IniValue(ini, "groundeffects.lis", &v) && !IniValue(ini, "nothing", &v));
    CHECK(IniValue("k=\n", "k", &v) && v.empty());

    // the reader: only the names in the list are ground effects, whatever else the actor is
    ActorKind kind;
    CHECK(ClassifyActor("ClientEffect", "monsterAffix_Molten_fireRing", false, false, &kind) && kind == ActorKind::GroundEffect);
    SetGroundEffectNames({"My_Area", "monsteraffix_desecrator_damage_aoe"});
    CHECK(ClassifyActor("ClientEffect", "my_AREA", false, false, &kind) && kind == ActorKind::GroundEffect);
    CHECK(!ClassifyActor("ClientEffect", "monsterAffix_Molten_fireRing", false, false, &kind));
    CHECK(!ClassifyActor("Monster", "x1_monsteraffix_frozenpulse_monster", true, false, &kind) || kind != ActorKind::GroundEffect);
    SetGroundEffectNames({});
    CHECK(!ClassifyActor("ClientEffect", "my_area", false, false, &kind));
    std::vector<std::string> names;
    for (const GroundEffectSpec& e : defaults) names.push_back(e.name);
    SetGroundEffectNames(names);  // the default again for the tests after this one
    CHECK(ClassifyActor("ClientEffect", "creepmobarm", false, false, &kind) && kind == ActorKind::GroundEffect);
}

static void TestMaterialsPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"materials", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "materials: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.panels.size() == 1);
    auto panel = [&] {
        fake::g.lines.clear();
        fake::DrawPanels();
        std::string text;
        for (const std::string& l : fake::g.lines) text += l + "\n";
        return text;
    };
    CHECK(panel().find("not found the counters") != std::string::npos);

    fake::g.wallet.valid = 1;
    fake::g.wallet.gold = 3219835433.0;
    fake::g.wallet.blood_shards = 1032;
    fake::g.wallet.material_count = 15;
    fake::g.wallet.materials[0] = 7338;    // reusable parts
    fake::g.wallet.materials[3] = 11404;   // death's breath
    fake::g.wallet.materials[11] = 54;     // greater rift keystones
    std::string text = panel();
    CHECK(text.find("3,219,835,433") != std::string::npos);
    CHECK(text.find("Blood Shards") != std::string::npos && text.find("1,032") != std::string::npos);
    CHECK(text.find("Reusable Parts") != std::string::npos && text.find("7,338") != std::string::npos);
    CHECK(text.find("11,404") != std::string::npos);
    CHECK(text.find("+") == std::string::npos);  // nothing gained yet

    fake::g.wallet.blood_shards = 1100;
    text = panel();
    CHECK(text.find("1,100   +68") != std::string::npos);  // the gain since the first reading
    // the table that shows with the inventory open: nothing with it closed, then four rows of small label over number
    CHECK(fake::g.boxes.size() == 1);
    auto drawn = [&] {
        fake::g.drawn.clear();
        fake::DrawBoxes();
        std::string all;
        for (const std::string& d : fake::g.drawn) all += d + "\n";
        return all;
    };
    CHECK(drawn().find("7,338") == std::string::npos);  // inventory closed
    fake::g.frame.ui_flags = D3H_UI_INVENTORY;
    const std::string shown = drawn();
    for (const char* needle : {"Other", "Bounty", "Crafting", "Hellfire", "Blood Shards", "1,100", "Keystones", "54", "Parts",
                               "7,338", "Breath", "11,404", "Dust", "3.22B", "Leoric's"})
        CHECK(shown.find(needle) != std::string::npos);
    CHECK(fake::g.settings.SetNumber("materials.inv_box", 0));
    CHECK(drawn().find("7,338") == std::string::npos);
    if (p->disabled()) fprintf(stderr, "materials: %s", p->lastError().c_str());
    CHECK(!p->disabled());
}

static void TestTimeTrackerPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"timetracker", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "timetracker: %s\n", err.c_str());
        return;
    }
    // the list of areas is typed by the user: spaces, empty entries and repeats are tolerated
    CHECK(fake::g.settings.SetString("timetracker.areas", " Town , Rifts,, Town ,Bounties "));
    for (int t : {1000, 2000, 3000}) {  // two seconds in the area every world falls into
        fake::g.frame.time_ms = t;
        fake::Fire(D3H_EVENT_SNAPSHOT);
    }
    fake::g.lines.clear();
    fake::DrawPanels();
    std::string text;
    for (const std::string& l : fake::g.lines) text += l + "\n";
    CHECK(text.find("total 0:00:02") != std::string::npos);  // the panel built its rows from the typed area list
    if (p->disabled()) fprintf(stderr, "timetracker: %s", p->lastError().c_str());
    CHECK(!p->disabled());
}

static void TestCubePlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"cube", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "cube: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.boxes.size() == 1);
    auto drawn = [&] {
        fake::g.drawn.clear();
        fake::DrawBoxes();
        std::string all;
        for (const std::string& d : fake::g.drawn) all += d + "\n";
        return all;
    };
    fake::g.cube.valid = 1;
    for (uint32_t& gbid : fake::g.cube.gbid) gbid = 0xFFFFFFFFu;
    fake::g.cube.gbid[0] = 1;
    strcpy_s(fake::g.cube.name[0], "In-geom");
    fake::g.cube.gbid[1] = 2;
    strcpy_s(fake::g.cube.name[1], "The Crudest Boots");
    fake::g.cube.gbid[2] = 3;
    strcpy_s(fake::g.cube.name[2], "Ring of Royal Grandeur");
    CHECK(drawn().find("In-geom") == std::string::npos);  // inventory closed: nothing
    fake::g.frame.ui_flags = D3H_UI_INVENTORY;
    std::string shown = drawn();
    for (const char* needle : {"Kanai's Cube", "Weapon", "In-geom", "Armor", "The Crudest Boots", "Jewelry", "Ring of Royal Grandeur"})
        CHECK(shown.find(needle) != std::string::npos);
    CHECK(shown.find("Universal") == std::string::npos);  // the fourth slot is not shown while it is empty
    fake::g.cube.gbid[3] = 4;
    strcpy_s(fake::g.cube.name[3], "Fulminator");
    shown = drawn();
    CHECK(shown.find("Universal") != std::string::npos && shown.find("Fulminator") != std::string::npos);
    fake::g.cube.valid = 0;  // the reader has not found the cube data: nothing to show
    CHECK(drawn().find("In-geom") == std::string::npos);
    fake::g.cube.valid = 1;
    CHECK(fake::g.settings.SetNumber("cube.inv_box", 0));
    CHECK(drawn().find("In-geom") == std::string::npos);
    if (p->disabled()) fprintf(stderr, "cube: %s", p->lastError().c_str());
    CHECK(!p->disabled());
}

static void TestEffectsPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"effects", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "effects: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.panels.size() == 1);
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    auto panel = [&] {
        fake::Fire(D3H_EVENT_FRAME);  // the list is worked out once per drawn frame
        fake::g.lines.clear();
        fake::DrawPanels();
        std::string text;
        for (const std::string& l : fake::g.lines) text += l + "\n";
        return text;
    };
    auto at = [](const std::string& text, const char* needle) { return text.find(needle); };

    CHECK(panel().find("nothing running") != std::string::npos);

    fake::g.effects = {
        FxEntry(266258, D3H_EFFECT_BUFF, 60.f, 45.3f, "Pages Buff Infinite Casting", "Generic_PagesBuffInfiniteCasting"),
        FxEntry(485530, D3H_EFFECT_BUFF, 120.f, 75.f, "Enchantress Cheat Death Passive", "Generic_EnchantressCheatDeathPassive"),
        FxEntry(485530, D3H_EFFECT_BUFF, 1.5f, 0.5f, "Enchantress Cheat Death Passive", "Generic_EnchantressCheatDeathPassive"),
        FxEntry(30211, D3H_EFFECT_COOLDOWN, 30.f, 12.f, "Drink Health Potion", "Generic_DrinkHealthPotion"),
        FxEntry(90314, D3H_EFFECT_BUFF, 10.f, 4.f, "Monster Affix Molten", "Generic_MonsterAffixMolten"),
        FxEntry(134334, D3H_EFFECT_BUFF, 36000.f, 30000.f, "Banter Cooldown", "Generic_BanterCooldown"),
        FxEntry(318383, D3H_EFFECT_BUFF, 8.f, 3.f, "Item Passive Unique Ring 521x1", "Generic_ItemPassiveUniqueRing521x1", 3),
    };
    // the default: only the important ones. Cooldowns first (the potion 12 s, cheat death 1:15), then buffs (the pylon)
    std::string text = panel();
    CHECK(at(text, "Cooldowns") < at(text, "Health Potion") && at(text, "Health Potion") < at(text, "Cheat Death"));
    CHECK(at(text, "Cheat Death") < at(text, "Buffs") && at(text, "Buffs") < at(text, "Channeling Pylon"));
    CHECK(text.find("12.0s   Health Potion") != std::string::npos);
    CHECK(text.find("1:15   Cheat Death") != std::string::npos);
    CHECK(text.find("45.3s   Channeling Pylon") != std::string::npos);
    CHECK(text.find("Molten") == std::string::npos && text.find("Banter") == std::string::npos &&
          text.find("Item Passive") == std::string::npos);
    // the short cheat death renewal, the affix, the 10 hour cooldown and the ring passive
    CHECK(text.find("4 more hidden") != std::string::npos);
    CHECK(!fake::g.tips.empty());
    bool named = false;
    for (const std::string& t : fake::g.tips) named |= t.find("Generic_PagesBuffInfiniteCasting\npower 266258") != std::string::npos;
    CHECK(named);

    // the classes' own cheat death: the long cooldown after it has saved you, not the moment of safety itself
    const std::vector<d3h_effect> others = fake::g.effects;
    for (const uint32_t sno : {217819u, 324770u, 156484u, 208474u, 218501u, 309830u, 465952u}) {
        fake::g.effects = {FxEntry(sno, D3H_EFFECT_BUFF, 60.f, 41.f, "x", "Class_Passive_X"), FxEntry(sno, D3H_EFFECT_BUFF, 2.f, 1.f, "x", "Class_Passive_X")};
        text = panel();
        CHECK(at(text, "Cooldowns") < at(text, "41.0s") && at(text, "41.0s") != std::string::npos && text.find("1 more hidden") != std::string::npos);
        CHECK(text.find("41.0s   x") == std::string::npos);  // by the name people know
    }
    fake::g.effects = others;

    // a power of your own on the list of important ones
    CHECK(fake::g.settings.SetString("effects.extra", "1, 318383"));
    text = panel();
    CHECK(text.find("Item Passive Unique Ring 521x1  x3") != std::string::npos);
    CHECK(text.find("3 more hidden") != std::string::npos);
    CHECK(fake::g.settings.SetString("effects.extra", ""));

    // without noise: the filter by duration and by name
    CHECK(fake::g.settings.SetNumber("effects.mode", 1));  // stored 0-based: Without noise
    text = panel();
    CHECK(at(text, "Buffs") < at(text, "Item Passive Unique Ring 521x1  x3") &&
          at(text, "Item Passive Unique Ring 521x1  x3") < at(text, "Channeling Pylon"));  // soonest first
    CHECK(text.find("Molten") == std::string::npos && text.find("Banter") == std::string::npos);
    CHECK(text.find("3 more hidden") != std::string::npos);

    // everything
    CHECK(fake::g.settings.SetNumber("effects.mode", 2));  // Everything
    text = panel();
    CHECK(text.find("Monster Affix Molten") != std::string::npos);
    CHECK(text.find("Banter Cooldown") != std::string::npos);
    CHECK(text.find("hidden") == std::string::npos);
    CHECK(fake::g.settings.SetNumber("effects.mode", 0));  // Important only

    // the game clock is not known yet: no times, nothing broken
    fake::g.effects = {FxEntry(266258, D3H_EFFECT_BUFF, 60.f, 0.f, "Pages Buff Infinite Casting", "Generic_PagesBuffInfiniteCasting", 1, false)};
    CHECK(panel().find("?   Channeling Pylon") != std::string::npos);

    // the same list as bars on the screen
    fake::g.effects = {
        FxEntry(266258, D3H_EFFECT_BUFF, 60.f, 45.f, "Pages Buff Infinite Casting", "Generic_PagesBuffInfiniteCasting"),
        FxEntry(30211, D3H_EFFECT_COOLDOWN, 30.f, 12.f, "Drink Health Potion", "Generic_DrinkHealthPotion"),
    };
    fake::g.rects.clear();
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(fake::g.rects.empty());  // off by default
    CHECK(fake::g.boxes.size() == 1 && fake::g.boxes[0].size.x == 0.f);  // nothing to show: no room taken
    CHECK(fake::g.settings.SetNumber("effects.hud", 1));
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(fake::g.rects.size() == 6);  // three rectangles per bar, two bars
    bool potion = false, pylon = false;
    for (const std::string& d : fake::g.drawn) {
        potion |= d.find("Health Potion") != std::string::npos;
        pylon |= d.find("Channeling Pylon") != std::string::npos;
    }
    CHECK(potion && pylon);
    CHECK(fake::g.boxes[0].size.x > 100.f && fake::g.boxes[0].size.y > 30.f);  // two bars, one under the other
    CHECK(!p->disabled());
    if (p->disabled()) fprintf(stderr, "effects: %s", p->lastError().c_str());
}

static void TestConventionPlugin() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    const d3h_host host = fake::MakeHost();
    std::string err;
    const fs::path dir = fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"convention";
    auto p = LuaPlugin::Load(dir, host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "convention: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.panels.size() == 1);

    // the ring: one element buff of 4 s in the icon slot of the element that is active, plus the 16 s lap marker in slot 8
    auto ring = [&](double t, const std::vector<int>& order) {
        const double lapSeconds = 4.0 * static_cast<double>(order.size());
        const double within = std::fmod(t, 4.0);
        d3h_effect e = FxEntry(430674, D3H_EFFECT_BUFF, 4.f, static_cast<float>(4.0 - within), "Convention", "Generic_ConventionOfElements");
        e.slot = order[static_cast<size_t>(t / 4.0) % order.size()];
        d3h_effect marker = FxEntry(430674, D3H_EFFECT_BUFF, static_cast<float>(lapSeconds), static_cast<float>(lapSeconds - std::fmod(t, lapSeconds)),
                                    "Convention", "Generic_ConventionOfElements");
        marker.slot = 8;
        fake::g.effects = {marker, e};
    };
    auto frame = [&](double t, const std::vector<int>& order) {
        ring(t, order);
        fake::g.frame.time_ms = t * 1000.0;
        fake::g.drawn.clear();
        fake::Fire(D3H_EVENT_FRAME);
        fake::DrawBoxes();
    };
    auto hud = [&](const char* needle) {
        for (const std::string& d : fake::g.drawn)
            if (d.find(needle) != std::string::npos) return true;
        return false;
    };
    auto panel = [&](const char* press = "") {
        fake::g.press = press;
        fake::g.lines.clear();
        fake::DrawPanels();
        fake::g.press.clear();
        std::string text;
        for (const std::string& l : fake::g.lines) text += l + "\n";
        return text;
    };
    auto at = [](const std::string& text, const char* needle) { return text.find(needle); };
    const std::vector<int> dh = {3, 5, 6, 2};  // the order seen on a Demon Hunter

    CHECK(panel().find("not running") != std::string::npos);

    // the first lap is spent learning: the order is known once an element has come round again
    for (double t = 0; t <= 13.5; t += 0.5) frame(t, dh);
    CHECK(panel().find("Learning the order") != std::string::npos);
    for (double t = 14.0; t <= 16.5; t += 0.5) frame(t, dh);  // slot 3 again
    std::string text = panel();
    CHECK(text.find("Learning") == std::string::npos);
    // slots 3 5 6 2 are Fire, Lightning, Physical, Cold (the elements in alphabetical order are the slots 1..7)
    CHECK(at(text, "Fire") < at(text, "Lightning") && at(text, "Lightning") < at(text, "Physical") &&
          at(text, "Physical") < at(text, "Cold"));
    CHECK(text.find("now") != std::string::npos && text.find("yours") == std::string::npos);
    CHECK(hud("pick your element"));

    // choose Cold (slot 2): it is 3.5 s (rest of Fire) + 4 (Lightning) + 4 (Physical) away
    text = panel("mine##2");
    fake::g.imagesDrawn.clear();
    frame(16.5, dh);
    CHECK(hud("Cold in 11.5"));
    // the icon of the ACTIVE element (Fire, slot 3) is drawn left of the text, which still names the chosen Cold:
    // the box is a square icon + gap + text wide
    CHECK(fake::g.imagesDrawn.size() == 1 && fake::g.imageNames.size() == 7);
    if (fake::g.imagesDrawn.size() == 1) {
        const auto fire = std::find(fake::g.imageNames.begin(), fake::g.imageNames.end(), "fire.png") - fake::g.imageNames.begin() + 1;
        CHECK(fake::g.imagesDrawn[0].image == fire && fake::g.imagesDrawn[0].tint == 0xFFFFFFFFu);
        CHECK(fake::g.boxes[0].size.x > fake::g.boxes[0].size.y * 2.f);
    }
    CHECK(panel().find("Cold    <- yours") != std::string::npos);
    for (double t = 17.0; t <= 20.5; t += 0.5) frame(t, dh);  // Lightning active, 3.5 s left: Physical follows, then Cold
    CHECK(hud("Cold in 7.5"));
    {   // Lightning (slot 5) is active now: the icon follows the ring, the text keeps counting to Cold
        fake::g.imagesDrawn.clear();
        fake::DrawBoxes();
        const auto lightning = std::find(fake::g.imageNames.begin(), fake::g.imageNames.end(), "lightning.png") - fake::g.imageNames.begin() + 1;
        CHECK(fake::g.imagesDrawn.size() == 1 && fake::g.imagesDrawn[0].image == lightning);
    }
    for (double t = 21.0; t <= 29.0; t += 0.5) {
        if (t == 28.0) {
            // the moment between two elements, as polling often sees it: Physical has run out and Cold has not started
            fake::g.effects.clear();
            fake::g.frame.time_ms = t * 1000.0;
            fake::g.drawn.clear();
            fake::Fire(D3H_EVENT_FRAME);
            fake::DrawBoxes();
            CHECK(hud("Cold in 0.0"));
            continue;
        }
        frame(t, dh);
    }
    CHECK(!p->disabled());
    CHECK(hud("COLD NOW  3.0"));  // Cold, 3 s left
    for (double t = 29.5; t <= 33.0; t += 0.5) frame(t, dh);

    // the choice and the learned order survive a restart of the plugin
    p.reset();
    fake::g.subs.clear();
    fake::g.panels.clear();
    fake::g.pages.clear();
    fake::g.boxes.clear();  // the old plugin's box is gone with it
    p = LuaPlugin::Load(dir, host, err);
    CHECK(p != nullptr);
    if (p == nullptr) return;
    frame(33.0, dh);  // element 3, 3 s left
    CHECK(hud("Cold in 11.0"));

    // no ring for a while, then a hero with another order of the same elements: the game contradicts the order that was
    // learned, so it is learned again, and the choice (element 2) still applies: same elements
    fake::g.effects.clear();
    for (double t = 34.0; t < 38.0; t += 0.5) {
        fake::g.frame.time_ms = t * 1000.0;
        fake::Fire(D3H_EVENT_FRAME);
    }
    const std::vector<int> other = {3, 6, 5, 2};
    for (double t = 40.0; t <= 58.0; t += 0.5) frame(t, other);
    text = panel();
    // Lightning is active; the order learned again is Lightning, Cold, Fire, Physical (before: Fire was followed by Lightning)
    CHECK(at(text, "    Lightning") < at(text, "    Cold") && at(text, "    Cold") < at(text, "    Fire") &&
          at(text, "    Fire") < at(text, "    Physical"));  // the rows (the first line also names an element)
    CHECK(text.find("<- yours") != std::string::npos);

    // a hero with other elements: nothing chosen for that cycle yet
    fake::g.effects.clear();
    for (double t = 59.0; t < 63.0; t += 0.5) {
        fake::g.frame.time_ms = t * 1000.0;
        fake::Fire(D3H_EVENT_FRAME);
    }
    const std::vector<int> wizard = {1, 4, 7};
    for (double t = 64.0; t <= 80.0; t += 0.5) frame(t, wizard);
    text = panel();
    CHECK(text.find("Holy") != std::string::npos && text.find("<- yours") == std::string::npos);  // Arcane, Holy, Poison
    CHECK(hud("pick your element"));
    CHECK(!p->disabled());
    if (p->disabled()) fprintf(stderr, "convention: %s", p->lastError().c_str());
}

// With the hero class known, the order of the elements comes from the plugin's table: no lap to learn.
static void TestConventionClassTable() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    fake::g.player = d3h_player{};
    fake::g.player.size = sizeof(d3h_player);
    fake::g.player.valid = 1;
    fake::g.player.hero_class = 3;  // Demon Hunter: Cold, Fire, Lightning, Physical
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"convention", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) return;
    auto frame = [&](double t, int slot) {
        const double within = std::fmod(t, 4.0);
        d3h_effect e = FxEntry(430674, D3H_EFFECT_BUFF, 4.f, static_cast<float>(4.0 - within), "Convention", "Generic_ConventionOfElements");
        e.slot = slot;
        fake::g.effects = {e};
        fake::g.frame.time_ms = t * 1000.0;
        fake::g.drawn.clear();
        fake::Fire(D3H_EVENT_FRAME);
        fake::DrawBoxes();
    };
    auto panel = [&](const char* press = "") {
        fake::g.press = press;
        fake::g.lines.clear();
        fake::DrawPanels();
        fake::g.press.clear();
        std::string text;
        for (const std::string& l : fake::g.lines) text += l + "\n";
        return text;
    };
    auto hud = [&](const char* needle) {
        for (const std::string& d : fake::g.drawn)
            if (d.find(needle) != std::string::npos) return true;
        return false;
    };
    // the very first element seen is Lightning (slot 5): Physical, Cold, Fire follow, wrapping round the list
    frame(0.0, 5);
    std::string text = panel();
    CHECK(text.find("Learning") == std::string::npos);
    const auto at = [&](const char* needle) { return text.find(needle); };
    CHECK(at("    Lightning") < at("    Physical") && at("    Physical") < at("    Cold") && at("    Cold") < at("    Fire"));
    panel("mine##2");  // Cold: 4 s (rest of Lightning) + 4 (Physical) away
    frame(0.5, 5);
    CHECK(hud("Cold in 7.5"));

    // another hero: a Necromancer has three elements, the ring comes back to the first after Poison
    fake::g.player.hero_class = 5;
    frame(10.0, 7);
    frame(10.5, 7);
    text = panel();
    CHECK(at("    Poison") < at("    Cold") && at("    Cold") < at("    Physical"));
    CHECK(text.find("Fire") == std::string::npos || at("    Fire") == std::string::npos);
    CHECK(!p->disabled());
}

static void TestDamageMeter() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"damagemeter", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "damagemeter: %s\n", err.c_str());
        return;
    }
    CHECK(fake::g.panels.size() == 1);
    auto tick = [&](double seconds, std::vector<d3h_actor> actors) {
        fake::g.frame.time_ms = seconds * 1000.0;
        fake::g.actors = std::move(actors);
        fake::Fire(D3H_EVENT_SNAPSHOT);
    };
    auto panel = [&] {
        fake::g.lines.clear();
        fake::DrawPanels();
        std::string text;
        for (const std::string& l : fake::g.lines) text += l + "\n";
        return text;
    };
    auto rare = [&](uint64_t id, float x, int life) {
        d3h_actor a = fake::Actor(D3H_ACTOR_RARE, x, static_cast<float>(life) / 1000.f, "Rare");
        a.id = id;
        return a;
    };

    CHECK(panel().find("no fight right now") != std::string::npos);

    // 100 life lost every 0.1 s from 1000: a rare dying within a second, next to a second one that is never hurt
    for (int i = 0; i < 10; ++i) {
        tick(i * 0.1, {rare(77, 100.f, 1000 - 100 * i), rare(99, 200.f, 1000)});
        if (i == 5) {
            fake::g.drawn.clear();
            fake::Fire(D3H_EVENT_FRAME);
            fake::DrawBoxes();  // the line on the screen
            bool dps = false, ttk = false;
            for (const std::string& d : fake::g.drawn) {
                dps |= d.rfind("DPS ", 0) == 0;
                ttk |= d.find("2 elites on the screen") != std::string::npos;
            }
            CHECK(dps && ttk);
        }
    }
    tick(1.0, {rare(99, 200.f, 1000)});  // the first rare is gone at 10% life, just hurt: killed, its last life counts
    if (p->disabled()) fprintf(stderr, "damagemeter: %s", p->lastError().c_str());
    CHECK(!p->disabled());
    std::string text = panel();
    CHECK(text.find("this fight 1.00K") != std::string::npos);
    CHECK(text.find("peak 1.00K/s") != std::string::npos);

    // nothing hurt for the idle time: the fight is over and its summary is listed
    for (int i = 1; i <= 60; ++i) tick(1.0 + i * 0.1, {rare(99, 200.f, 1000)});
    text = panel();
    CHECK(text.find("no fight right now") != std::string::npos);
    CHECK(text.find("Rare   1.00K in 0.9s   1.11K/s   peak 1.00K/s   1 killed") != std::string::npos);
    CHECK(text.find("best DPS 1.11K/s") != std::string::npos);
    double best = 0;
    CHECK(fake::g.settings.GetNumber("damagemeter.best_dps", best) && std::fabs(best - 1000.0 / 0.9) < 1.0);

    // healing is not damage: no fight starts
    tick(8.0, {rare(55, 300.f, 500)});
    tick(8.1, {rare(55, 300.f, 600)});
    CHECK(panel().find("no fight right now") != std::string::npos);

    // a pause between snapshots (reader stopped) restarts the measuring instead of counting a huge jump
    tick(8.2, {rare(55, 300.f, 600)});
    tick(30.0, {rare(55, 300.f, 100)});
    CHECK(panel().find("no fight right now") != std::string::npos);

    // copies (an Illusionist's illusions): their life is no damage, whether they are shot down or vanish while hurt
    auto copy = [&](uint64_t id, int life) {
        d3h_actor a = rare(id, 400.f, life);
        a.flags |= D3H_FLAG_ILLUSION;
        return a;
    };
    for (int i = 0; i < 10; ++i) tick(40.0 + i * 0.1, {copy(300, 1000 - 100 * i), copy(301, 1000 - 50 * i)});
    tick(41.0, {});  // both gone: one at 10% life just after being hurt would be a kill if it were real
    tick(41.1, {});
    CHECK(panel().find("no fight right now") != std::string::npos);
    // a flag that arrives late: the copy was seen as a normal rare for a moment, and is dropped without a kill
    tick(50.0, {rare(310, 400.f, 1000)});
    tick(50.1, {rare(310, 400.f, 120)});  // real damage: a fight starts
    tick(50.2, {copy(310, 100)});         // now it is known to be a copy
    tick(50.3, {});
    CHECK(panel().find("this fight 880 in") != std::string::npos);  // the real 880 only: no kill of 100 left on top
    CHECK(!p->disabled());

    // Two minutes against 24 elites at once, all hurt in every snapshot, with the longest prediction window: the work per
    // snapshot does not grow with the fight. Adding up every hit of the window again ran into the instruction limit here.
    tick(60.0, {});
    CHECK(fake::g.settings.SetNumber("damagemeter.ttk_window", 120));
    constexpr int kElites = 24, kPerSecond = 64, kHit = 64;
    std::vector<d3h_actor> pack;
    for (int e = 0; e < kElites; ++e) pack.push_back(rare(1000 + e, 100.f + e, 1000));
    for (int i = 0; i <= 120 * kPerSecond; ++i) {
        for (d3h_actor& a : pack) {
            a.hp_max = 1e6f;
            a.hp_current = 1e6f - static_cast<float>(kHit * i);
            a.hp_fraction = a.hp_current / a.hp_max;
        }
        tick(70.0 + static_cast<double>(i) / kPerSecond, pack);
    }
    CHECK(p->errorCount() == 0);
    if (p->errorCount() > 0) fprintf(stderr, "damagemeter: %s\n", p->lastError().c_str());
    // 24 * 64 * 64 = 98304 per second, whatever the window; 24 * (1000000 - 491520) of life left at that rate: 124 s
    text = panel();
    CHECK(text.find("DPS 98.3K/s   peak 98.3K/s   this fight 11.8M in 1:59") != std::string::npos);
    CHECK(text.find("12.2M of life left, about 2:04 to go") != std::string::npos);
    CHECK(fake::g.settings.SetNumber("damagemeter.window", 10));  // a longer window has its damage at once
    tick(70.0 + 120.0 + 1.0 / kPerSecond, pack);
    CHECK(panel().find("DPS 98.2K/s") != std::string::npos);
}

// a monster that is a copy of another: the marker the reader looks for
static void TestIllusionMarker() {
    std::vector<AttribEntry> es = {{115, kAttribNoModifier, 1}, {865, 71108, 1}, {865, 210333, 1}};
    CHECK(!HasIllusionMarker(es));  // the original has other visual effects, among them the Illusionist affix itself (71108)
    es.push_back({865, kPowerIllusionistCast, 1});
    CHECK(HasIllusionMarker(es));
    CHECK(!HasIllusionMarker({}) && !HasIllusionMarker({{866, kPowerIllusionistCast, 1}}));
    // on the maps a copy is one monster among many; the flag means something else on things that are no monsters
    ActorSnapshot a;
    for (const ActorKind kind : {ActorKind::Champion, ActorKind::Rare, ActorKind::Minion, ActorKind::Boss}) {
        a.kind = kind;
        a.itemFlags = 0;
        CHECK(MapKind(a) == kind);
        a.itemFlags = kActorFlagIllusion;
        CHECK(MapKind(a) == ActorKind::Trash);
    }
    a.kind = ActorKind::GroundItem;
    CHECK(MapKind(a) == ActorKind::GroundItem);
    static_assert(kActorFlagIllusion == D3H_FLAG_ILLUSION && (kActorFlagIllusion & (kActorFlagUsed | kItemFlagBonus)) == 0);
}

// plugins/healthbars: bars for champions, rares and bosses that are on screen and alive
static void TestHealthBars() {
    namespace fs = std::filesystem;
    fake::g.Reset();
    const d3h_host host = fake::MakeHost();
    std::string err;
    auto p = LuaPlugin::Load(fs::path(D3HUD_SOURCE_DIR) / L"plugins" / L"healthbars", host, err);
    CHECK(p != nullptr);
    if (p == nullptr) {
        fprintf(stderr, "healthbars: %s\n", err.c_str());
        return;
    }
    fake::g.frame.screen_w = 1920.f;
    fake::g.frame.screen_h = 1080.f;
    fake::g.actors = {fake::Actor(D3H_ACTOR_CHAMPION, 100.f, 0.5f, "Champion"),
                      fake::Actor(D3H_ACTOR_RARE, 200.f, 1.0f, "Rare"),
                      fake::Actor(D3H_ACTOR_BOSS, 300.f, -1.f, "Boss, life not read"),
                      fake::Actor(D3H_ACTOR_TRASH, 400.f, 1.0f, "Trash"),
                      fake::Actor(D3H_ACTOR_RARE, 500.f, 0.f, "Dead rare"),
                      fake::Actor(D3H_ACTOR_CHAMPION, -50.f, 0.7f, "Off screen")};
    CHECK(fake::g.settings.SetNumber("healthbars.list", 0));  // the bars over the monsters first
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(!p->disabled());
    // two bars (border, background, fill each) and their percentages (each drawn twice: shadow and text)
    CHECK(fake::g.rects.size() == 6);
    CHECK(fake::g.drawn.size() == 4 && fake::g.drawn[0] == "50%" && fake::g.drawn[2] == "100%");
    if (fake::g.rects.size() == 6) {
        const d3h_rect fill = fake::g.rects[2];  // the champion's: half of the 80 px bar
        CHECK(std::fabs((fill.x1 - fill.x0) - 40.f) < 0.01f);
    }

    // the size option scales the bar: twice as large, so the half-filled bar is 80 px (160 * 0.5) wide
    CHECK(fake::g.settings.SetNumber("healthbars.over_scale", 2));
    fake::g.rects.clear();
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    if (fake::g.rects.size() == 6) {
        const d3h_rect fill = fake::g.rects[2];
        CHECK(std::fabs((fill.x1 - fill.x0) - 80.f) < 0.01f);
    } else {
        CHECK(false);
    }
    CHECK(fake::g.settings.SetNumber("healthbars.over_scale", 1));

    // options: no champions, no percentages; the boss's life is read now
    fake::g.rects.clear();
    fake::g.drawn.clear();
    fake::g.actors[2].hp_fraction = 0.9f;
    CHECK(fake::g.settings.SetNumber("healthbars.champion", 0) && fake::g.settings.SetNumber("healthbars.percent", 0));
    fake::Fire(D3H_EVENT_FRAME);
    CHECK(fake::g.rects.size() == 6 && fake::g.drawn.empty());  // rare and boss

    // the list on the side: a box, then one bar per elite with its name and percentage inside, nearest first
    CHECK(fake::g.settings.SetNumber("healthbars.over", 0) && fake::g.settings.SetNumber("healthbars.list", 1) &&
          fake::g.settings.SetNumber("healthbars.champion", 1));
    fake::g.actors[0].name[0] = 'x';
    strncpy_s(fake::g.actors[0].name, sizeof(fake::g.actors[0].name), "x1_Fallen_Champion", _TRUNCATE);
    fake::g.rects.clear();
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(!p->disabled());
    CHECK(fake::g.rects.size() == 3 * 3);  // champion, rare, boss: the fill and border behind them are the host's
    CHECK(fake::g.boxes.size() == 1 && fake::g.boxes[0].size.x > 200.f && fake::g.boxes[0].size.y > 50.f);
    // per row: percentage (shadow, text) then name (shadow, text); the first row is the champion, 100 units away
    CHECK(fake::g.drawn.size() == 12);
    if (fake::g.drawn.size() == 12) {
        CHECK(fake::g.drawn[0] == "50%" && fake::g.drawn[2] == "Fallen Champion");  // prettified name
        CHECK(fake::g.drawn[8] == "90%" && fake::g.drawn[10] == "Boss, life not read");
    }
    // the bars start at the box's corner (its default place, the left side), inside the screen
    CHECK(fake::g.rects[0].x0 >= 0.f && fake::g.rects[0].x1 < 400.f);

    // lowest life first
    CHECK(fake::g.settings.SetNumber("healthbars.list_sort", 1));
    fake::g.rects.clear();
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(fake::g.rects.size() == 9);
    CHECK(fake::g.drawn.size() == 12 && fake::g.drawn[0] == "50%");  // champion has the lowest life (0.5)

    // a name too long for the bar is cut short
    strncpy_s(fake::g.actors[0].name, sizeof(fake::g.actors[0].name), "AVeryLongMonsterNameThatCannotFitInTheBar", _TRUNCATE);
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    bool cut = false;
    for (const std::string& d : fake::g.drawn) cut |= d.size() > 2 && d.ends_with("..");
    CHECK(cut);

    // affixes under the bars: only the ticked ones the monster has, in the game's order
    fake::g.actors = {fake::Actor(D3H_ACTOR_CHAMPION, 100.f, 0.5f, "Champion",
                                  (1u << FindMonsterAffixIndex(4131130388u)) | (1u << FindMonsterAffixIndex(106438735)) |
                                      (1u << FindMonsterAffixIndex(1905614711)))};  // frozen, molten, orbiter
    (void)fake::g.settings.SetNumber("healthbars.champion", 1);  // some of these already have the value
    (void)fake::g.settings.SetNumber("healthbars.over", 1);
    (void)fake::g.settings.SetNumber("healthbars.list", 0);
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    bool molten = false, frozen = false, orbiter = false;
    for (const std::string& d : fake::g.drawn) {  // each affix has its own colour, so each is drawn on its own
        molten |= d == "Molten";
        frozen |= d == "Frozen";
        orbiter |= d.find("Orbiter") != std::string::npos;  // not ticked by default
    }
    CHECK(molten && frozen && !orbiter);
    CHECK(fake::g.rects.size() >= 4);  // each tag: a translucent fill and a border
    CHECK(fake::g.settings.SetNumber("healthbars.affixes_show", 0));
    fake::g.drawn.clear();
    fake::Fire(D3H_EVENT_FRAME);
    bool anyMolten = false;
    for (const std::string& d : fake::g.drawn) anyMolten |= d.find("Molten") != std::string::npos;
    CHECK(!anyMolten);
    CHECK(!p->disabled());

    // the page: ticking an affix is remembered in the hidden setting
    CHECK(fake::g.settings.SetNumber("healthbars.affixes_show", 1));
    CHECK(fake::g.pages.size() == 1);
    std::string keys;
    CHECK(fake::g.settings.GetString("healthbars.affix_keys", keys) && keys.find("molten") != std::string::npos);

    // the page shows all 30 affixes with a checkbox and a colour swatch each
    fake::g.checkboxes = fake::g.swatches = 0;
    fake::DrawPages();
    CHECK(fake::g.checkboxes == 30 && fake::g.swatches == 30);

    // every ticked affix of a monster is shown, over the monster and in the list, however many there are and at any text
    // size: the one missing at the end of the row used to be the one that killed
    fake::g.press = "all";
    fake::DrawPages();
    fake::g.press.clear();
    fake::g.actors = {fake::Actor(D3H_ACTOR_RARE, 200.f, 0.5f, "Rare", (1u << kMonsterAffixCount) - 1), fake::Actor(D3H_ACTOR_RARE, 900.f, 0.5f, "Other")};
    (void)fake::g.settings.SetNumber("healthbars.percent", 0);
    (void)fake::g.settings.SetNumber("healthbars.list_percent", 0);
    (void)fake::g.settings.SetNumber("healthbars.list_names", 0);
    for (const double size : {0.5, 1.0, 3.0}) {
        CHECK(fake::g.settings.SetNumber("healthbars.affix_scale", size) || size == 1.0);
        for (const bool list : {false, true}) {
            (void)fake::g.settings.SetNumber("healthbars.over", list ? 0 : 1);
            (void)fake::g.settings.SetNumber("healthbars.list", list ? 1 : 0);
            fake::g.drawn.clear();
            fake::g.rects.clear();
            fake::Fire(D3H_EVENT_FRAME);
            fake::DrawBoxes();
            CHECK(fake::g.drawn.size() == static_cast<size_t>(kMonsterAffixCount));
            if (!list) continue;
            // the bar of the next monster is below the last row, and the box is as large as what is in it
            const size_t rects = 3 + 2 * static_cast<size_t>(kMonsterAffixCount) + 3;
            CHECK(fake::g.rects.size() == rects);
            if (fake::g.rects.size() != rects) continue;
            const d3h_rect lastTag = fake::g.rects[rects - 4], otherBar = fake::g.rects[rects - 2];
            CHECK(otherBar.y0 > lastTag.y1);
            const float left = fake::g.boxes[0].desc.default_x * 1920.f, top = fake::g.boxes[0].desc.default_y * 1080.f;
            CHECK(std::fabs(top + fake::g.boxes[0].size.y - otherBar.y1) < 0.01f);
            for (size_t i = 3; i < rects - 3; ++i) CHECK(fake::g.rects[i].x1 <= left + fake::g.boxes[0].size.x + 0.01f);
        }
    }

    // copies of a monster (an Illusionist's illusions) have no bar, unless the user wants them
    fake::g.actors = {fake::Actor(D3H_ACTOR_RARE, 200.f, 0.5f, "Real"), fake::Actor(D3H_ACTOR_RARE, 300.f, 0.5f, "Copy")};
    fake::g.actors[1].flags = D3H_FLAG_ILLUSION;
    (void)fake::g.settings.SetNumber("healthbars.over", 1);
    (void)fake::g.settings.SetNumber("healthbars.list", 1);
    fake::g.rects.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(fake::g.rects.size() == 2 * 3);  // one bar over the monster, one in the list
    CHECK(fake::g.settings.SetNumber("healthbars.copies", 1));
    fake::g.rects.clear();
    fake::Fire(D3H_EVENT_FRAME);
    fake::DrawBoxes();
    CHECK(fake::g.rects.size() == 4 * 3);

    // "Bosses first": the bosses, and then everything else by its distance, whether it is a champion or a rare
    CHECK(fake::g.settings.SetNumber("healthbars.over", 0) && fake::g.settings.SetNumber("healthbars.list_sort", 2) &&
          fake::g.settings.SetNumber("healthbars.list_names", 1));
    for (int round = 0; round < 60; ++round) {
        fake::g.actors = {fake::Actor(D3H_ACTOR_BOSS, 900.f, 0.5f, "Boss")};
        for (int i = 0; i < 5; ++i) {
            const int x = 100 + (round * 37 + i * (round % 7 + 11)) % 101;
            fake::g.actors.push_back(fake::Actor((round >> i) % 2 ? D3H_ACTOR_CHAMPION : D3H_ACTOR_RARE, static_cast<float>(x), 0.5f,
                                                 std::format("At {}", x).c_str()));
        }
        fake::g.drawn.clear();
        fake::Fire(D3H_EVENT_FRAME);
        fake::DrawBoxes();
        CHECK(fake::g.drawn.size() == 6 * 2 && fake::g.drawn[0] == "Boss");  // each name twice: shadow and text
        CHECK(fake::g.drawn.size() < 2 || std::is_sorted(fake::g.drawn.begin() + 2, fake::g.drawn.end()));
    }
    CHECK(!p->disabled() && p->errorCount() == 0);
}

static void TestPaths() {
    namespace fs = std::filesystem;
    const fs::path exe = ExePath();
    CHECK(!exe.empty() && fs::exists(exe) && ExeDir() == exe.parent_path());
    // files must work in a folder whose name is not plain ASCII
    const fs::path dir = fs::temp_directory_path() / L"d3hud-t\u00ebst-\u00fcn\u00efc\u00f6de \u65e5\u672c";
    std::error_code ec;
    fs::create_directories(dir, ec);
    BasesCache c;
    c.pid = 7;
    c.created = 9;
    c.actorBase = 0x1234;
    c.acd = {1, 2};
    c.ui = {5};
    CHECK(c.Save(dir / L"bases.ini"));
    BasesCache d;
    d.pid = 7;
    d.created = 9;
    CHECK(d.Load(dir / L"bases.ini") && d.actorBase == 0x1234 && d.acd.size() == 2 && d.ui.size() == 1);
    CHECK(!Utf8(dir).empty() && Utf8(dir).find("d3hud-t") != std::string::npos);
    CHECK(OpenFile(dir / L"missing" / L"x.bin", L"rb") == nullptr);
    fs::remove_all(dir, ec);
}

// Profiles are files next to d3hud.ini. The user can rename them in Explorer, to anything a file can be called.
static void TestProfiles() {
    namespace fs = std::filesystem;
    CHECK(ProfileName(L"C:/x/d3hud.farm.ini") == "farm" && ProfileName(L"d3hud.a.b.ini") == "a.b");
    CHECK(ProfileName(L"C:/x/d3hud.ini").empty() && ProfileName(L"d3hud..ini").empty() && ProfileName(L"d3hud_drops.csv").empty());
    CHECK(ProfileName(L"plugins.ini").empty() && ProfileName(L"d3hud.farm.ini.bak").empty());
    CHECK(CleanProfileName("my farm_2-x/..\\\xC3\xBC") == "myfarm_2-x" && CleanProfileName("/ .").empty());
    const fs::path dir = fs::temp_directory_path() / "d3hud_profiles_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK(ListProfiles(dir).empty());  // no such folder
    fs::create_directories(dir);
    // Cyrillic and Japanese at once: no ANSI code page has both, so one of them always was a name that threw
    const std::vector<std::string> names = {"farm", "\xD0\xBF\xD1\x80\xD0\xBE\xD1\x84\xD0\xB8\xD0\xBB\xD1\x8C", "\xE6\x97\xA5\xE6\x9C\xAC"};
    for (const std::string& name : names) {
        CHECK(ProfileName(ProfilePath(dir, name)) == name);
        const File f = OpenFile(ProfilePath(dir, name), L"wb");
        CHECK(f != nullptr);
    }
    { const File f = OpenFile(dir / L"d3hud.ini", L"wb"); }
    CHECK(ListProfiles(dir) == names);
    fs::remove_all(dir, ec);
}

static void TestRaii() {
    HANDLE raw = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    {
        UniqueHandle a(raw);
        UniqueHandle b = std::move(a);
        CHECK(!a && b && b.get() == raw);  // moved from: empty; the new owner holds it
        CHECK(!UniqueHandle(INVALID_HANDLE_VALUE));  // CreateFile's failure value counts as empty
    }
    DWORD flags = 0;
    CHECK(!GetHandleInformation(raw, &flags));  // closed when the owner went out of scope

    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / L"d3hud-raii-test.bin";
    {
        File f = OpenFile(tmp, L"wb");
        CHECK(f != nullptr);
        fputs("abc", f);
    }  // closed (and flushed) here, no fclose
    std::error_code ec;
    CHECK(fs::file_size(tmp, ec) == 3);
    File missing = OpenFile(tmp.parent_path() / L"no-such-dir" / L"x", L"rb");
    CHECK(missing == nullptr);
    fs::remove(tmp, ec);
}

static void TestRiftTimer() {
    // measured in a greater rift: bar 1505..1827 (322 units), marker moved 25 units in 70 s
    CHECK(std::fabs(RiftTimerFractionFromRects(1505.f, 1827.f, 1507.2f) - 0.0068f) < 1e-3f);
    CHECK(std::fabs(RiftTimerFractionFromRects(1505.f, 1827.f, 1666.f) - 0.5f) < 1e-4f);
    CHECK(RiftTimerFractionFromRects(1505.f, 1827.f, 454060.f) < 0.0f);  // control not laid out yet
    CHECK(RiftTimerFractionFromRects(1505.f, 1827.f, 26869.f) < 0.0f);   // recycled control after the rift
    CHECK(RiftTimerFractionFromRects(1505.f, 1505.f, 1505.f) < 0.0f);
    CHECK(RiftTimerFractionFromRects(1505.f, 1827.f, 1830.f) == 1.0f);   // slightly past the end clamps
}

static void TestSalvageAll() {
    SafeArea safe;
    SalvageRules rules;
    auto gear = [](ItemRarity r, int x, int y, const char* type = "Boots") {
        ItemSnapshot it;
        it.location = kItemLocationBackpack;
        it.rarity = r;
        it.gridX = static_cast<uint8_t>(x);
        it.gridY = static_cast<uint8_t>(y);
        strcpy_s(it.typeName, type);
        strcpy_s(it.name, "Some Item");
        return it;
    };
    ItemSnapshot items[3] = {gear(ItemRarity::Magic, 1, 0), gear(ItemRarity::Magic, 2, 0), gear(ItemRarity::Legendary, 3, 0)};
    CHECK(CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Rare, items, 3, safe, rules));   // none of that quality
    safe.Toggle(2, 0);                                                         // a blue item sits in the safe area
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));  // the game button would destroy it
    safe.Toggle(2, 0);
    rules.neverFamilies = 1u << GearFamily("Boots");
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));  // protected item type
    rules = SalvageRules();
    rules.rarityMask &= ~(1u << static_cast<int>(ItemRarity::Magic));
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));  // quality not allowed
    rules = SalvageRules();
    items[2].rarity = ItemRarity::Unknown;                                     // an unclassified item could be blue
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));
    items[2].rarity = ItemRarity::Legendary;
    items[0].location = 3;                                                     // equipped items are not in the bag
    CHECK(CanSalvageAllOfQuality(ItemRarity::Magic, items, 3, safe, rules));
}

static void TestRiftProgress() {
    CHECK(RiftProgressFromRects(1505.f, 1827.f, 1504.67f) == 0.0f);    // marker at the start (slightly left): 0%
    CHECK(RiftProgressFromRects(1505.f, 1827.f, 1827.0f) == 1.0f);
    CHECK(std::fabs(RiftProgressFromRects(1505.f, 1827.f, 1666.0f) - 0.5f) < 1e-4f);
    CHECK(RiftProgressFromRects(1505.f, 1827.f, 1900.0f) == 1.0f);     // clamped
    CHECK(RiftProgressFromRects(1505.f, 1505.f, 1505.0f) < 0.0f);      // unlaid-out bar
}

// One rift is one rift, however many floors it has, and its pace survives a bar that is gone for a moment.
static void TestRiftTracker() {
    constexpr uint32_t kTown = 10, kFloor1 = 20, kFloor2 = 30;
    struct Drive {
        RiftTracker rift;
        double now = 100.0;
        float progress = 0.f;
        // `seconds` at 10 updates per second; the progress goes up evenly by `gain`
        void Go(double seconds, int bar, uint32_t place, float gain = 0.f) {
            const int n = static_cast<int>(seconds * 10.0 + 0.5);
            for (int i = 0; i < n; ++i) {
                now += 0.1;
                progress += gain / n;
                rift.Update(now, bar, progress, place);
            }
        }
    };
    Drive d;
    d.Go(60, 0, kTown);
    CHECK(d.rift.Current() == 0 && d.rift.Eta() < 0.0 && !d.rift.Full());
    d.Go(60, 2, kFloor1, 0.3f);
    CHECK(d.rift.Current() == 1 && d.rift.Greater() && std::fabs(d.rift.Seconds() - 60.0) < 0.2);
    CHECK(std::fabs(d.rift.Eta() - 140.0) < 2.0);  // 0.3 per minute, 0.7 to go
    // the next floor loads: no bar, first an unknown place, then the new one
    d.Go(4, 0, 0);
    d.Go(4, 0, kFloor2);
    CHECK(d.rift.Current() == 1);
    d.Go(52, 2, kFloor2, 0.3f);
    CHECK(d.rift.Current() == 1 && std::fabs(d.rift.Seconds() - 120.0) < 0.3);
    CHECK(std::fabs(d.rift.Eta() - 80.0) < 2.0);  // loading counts, so the pace is the same
    // a single snapshot without the bar, or with nonsense in it (a bar that has only just been laid out reads 0 or 100 %)
    d.Go(0.1, 0, kFloor2);
    const float real = d.progress;
    for (const float nonsense : {0.f, 1.f}) {
        d.progress = nonsense;
        d.Go(1, 2, kFloor2);
        d.progress = real;
        d.Go(1, 2, kFloor2);
    }
    d.Go(1, 1, kFloor2);  // the other kind of bar
    d.Go(1, 2, kFloor2);
    CHECK(d.rift.Current() == 1 && std::fabs(d.rift.Progress() - real) < 0.001f && std::fabs(d.rift.Seconds() - 126.0) < 0.5);
    // the town and back: the same rift, without the time in the town
    d.Go(10, 0, kTown);
    CHECK(d.rift.Current() == 1);  // might still be the next floor
    d.Go(290, 0, kTown);
    CHECK(d.rift.Current() == 0);
    d.Go(20, 2, kFloor2, 0.1f);
    CHECK(d.rift.Current() == 1 && std::fabs(d.rift.Seconds() - 146.0) < 0.5);
    CHECK(std::fabs(d.now - d.rift.Start() - 446.0) < 1.0);  // the game's own clock went on, though
    CHECK(d.rift.Eta() > 0.0 && d.rift.Eta() < 90.0);
    // the guardian: full, so there is no time to give. Its bar goes when it is dead; the loot still belongs to the rift
    d.Go(60, 2, kFloor2, 0.997f - d.progress);  // the game's bar does not always end at exactly 1
    CHECK(d.rift.Full() && d.rift.Eta() < 0.0);
    const double end = d.rift.Seconds();
    d.Go(60, 0, kFloor2);
    CHECK(d.rift.Current() == 1 && d.rift.Seconds() == end);
    d.Go(30, 0, kTown);
    CHECK(d.rift.Current() == 0);
    // the next one starts at the bottom again
    d.progress = 0.f;
    d.Go(30, 2, kFloor1, 0.1f);
    CHECK(d.rift.Current() == 2 && !d.rift.Full() && std::fabs(d.rift.Seconds() - 30.0) < 0.2);
    // and one of the other kind is another one, even at the same progress
    d.Go(30, 0, kTown);
    d.Go(5, 1, kFloor2, 0.01f);
    CHECK(d.rift.Current() == 3 && !d.rift.Greater() && d.rift.Seconds() < 5.2);
}

static void TestItemSearch() {
    ItemSnapshot it;
    it.rarity = ItemRarity::Legendary;
    it.identified = true;
    strcpy_s(it.name, "Convention of Elements");
    strcpy_s(it.typeName, "Ring");
    CHECK(ItemMatchesQuery(it, "convention"));
    CHECK(ItemMatchesQuery(it, "ELEMENTS ring"));       // case-insensitive, all words
    CHECK(!ItemMatchesQuery(it, "convention boots"));    // every word must match
    CHECK(ItemMatchesQuery(it, "legendary"));
    CHECK(!ItemMatchesQuery(it, "ancient"));
    CHECK(!ItemMatchesQuery(it, "") && !ItemMatchesQuery(it, "   "));  // empty matches nothing
    it.ancient = true;
    CHECK(ItemMatchesQuery(it, "ancient ring") && !ItemMatchesQuery(it, "primal"));
    it.primal = true;
    CHECK(ItemMatchesQuery(it, "primal") && ItemMatchesQuery(it, "ancient"));  // primal is ancient too
    it.identified = false;
    CHECK(ItemMatchesQuery(it, "unidentified"));
}

static void TestShrineLabels() {
    CHECK(!strcmp(ShrineLabel("x1_LR_Shrine_Electrified_TieredRift"), "Conduit Pylon"));
    CHECK(!strcmp(ShrineLabel("x1_LR_Shrine_Damage"), "Power Pylon"));
    CHECK(!strcmp(ShrineLabel("x1_LR_Shrine_Infinite_Casting"), "Channeling Pylon"));
    CHECK(!strcmp(ShrineLabel("a4_Heaven_Shrine_Global_Hoarder"), "Fleeting Shrine"));
    CHECK(!strcmp(ShrineLabel("p43_AD_Shrine_TreasureGoblin"), "Bandit Shrine"));
    CHECK(!strcmp(ShrineLabel("SomeNew_Shrine_X"), "Shrine"));
    CHECK(ShrineLabel("Waypoint") == nullptr);
}

// Nav cells as the game keeps them in memory (32 bytes each), learned into the scene shapes.
static void TestLearnedSceneCells() {
    auto putCell = [](std::vector<uint8_t>& mem, float x0, float y0, float x1, float y1, uint16_t flags) {
        uint8_t c[kGameNavCellSize] = {};
        const float f[6] = {x0, y0, -0.1f, x1, y1, 0.f};
        memcpy(c, f, sizeof(f));
        memcpy(c + 24, &flags, 2);
        mem.insert(mem.end(), c, c + sizeof(c));
    };
    std::vector<uint8_t> mem;
    putCell(mem, 0.f, 0.f, 30.f, 40.f, 0x0C07);   // walkable
    putCell(mem, 30.f, 0.f, 45.f, 10.f, 0x3C42);  // not walkable: dropped
    putCell(mem, 45.f, 0.f, 50.f, 2.5f, 0x0C07);
    std::vector<CellRect> out;
    CHECK(ExtractWalkableCells(mem.data(), 3, &out) && out.size() == 2);
    CHECK(out.size() == 2 && out[1].x0 == 45.f && out[1].y1 == 2.5f);
    putCell(mem, 10.f, 10.f, 5.f, 20.f, 0x0C07);  // x1 < x0: not a cell, so the whole thing is not an array of cells
    CHECK(!ExtractWalkableCells(mem.data(), 4, &out) && out.empty());
    std::vector<uint8_t> solid;  // a tile with no walkable cell is a valid, empty shape (not an unknown scene)
    putCell(solid, 0.f, 0.f, 30.f, 40.f, 0x3C42);
    CHECK(ExtractWalkableCells(solid.data(), 1, &out) && out.empty());
    CHECK(!ExtractWalkableCells(solid.data(), 0, &out));
    const std::vector<uint8_t> noise(kGameNavCellSize * 2, 0xFF);  // NaN floats
    CHECK(!ExtractWalkableCells(noise.data(), 2, &out));

    // a learned scene is added once, saved, and merged into another table without replacing what that one knows
    SceneCells a;
    CHECK(ExtractWalkableCells(mem.data(), 3, &out));
    CHECK(a.Add(487056, out) && !a.Add(487056, {}));
    CHECK(a.Find(487056) != nullptr && a.Find(487056)->size() == 2);
    const char* path = "test_learned_cells.bin";
    CHECK(a.SaveLearned(path));
    SceneCells b;
    CHECK(b.Add(487056, {{1.f, 1.f, 2.f, 2.f}}));
    CHECK(b.Add(1, {{0.f, 0.f, 5.f, 5.f}}));
    CHECK(b.Merge(path) && b.sceneCount() == 2);
    CHECK(b.Find(487056)->size() == 1);  // the known shape stays
    SceneCells c;
    CHECK(c.Merge(path) && c.Find(487056) != nullptr && c.Find(487056)->size() == 2);
    // what a session merged from the file is saved again with what it learns itself (nothing is lost between runs)
    CHECK(c.Add(487057, {{0.f, 0.f, 2.5f, 2.5f}}));
    CHECK(c.SaveLearned(path));
    SceneCells d;
    CHECK(d.Merge(path) && d.Find(487056) != nullptr && d.Find(487057) != nullptr);
    CHECK(!c.Merge("no_such_learned_file.bin"));
    remove(path);
}

static void TestScenes() {
    // shape file: one scene with two walkable cells
    const char* path = "test_scene_cells.bin";
    FILE* f = fopen(path, "wb");
    CHECK(f != nullptr);
    if (f == nullptr) return;
    const uint32_t hdr[3] = {0x43533344u /* "D3SC" */, 2, 1}, sc[3] = {141, kSceneExit, 2};
    const float cells[8] = {25.f, 0.f, 40.f, 2.5f, 0.f, 0.f, 240.f, 240.f};
    fwrite(hdr, 4, 3, f);
    fwrite(sc, 4, 3, f);
    fwrite(cells, 4, 8, f);
    fclose(f);
    SceneCells known;
    CHECK(known.Load(path) && known.sceneCount() == 1);
    CHECK(known.Find(141) != nullptr && known.Find(141)->size() == 2 && (*known.Find(141))[0].x1 == 40.f);
    CHECK(known.Find(7) == nullptr);
    CHECK(known.Flags(141) == kSceneExit && known.Flags(7) == 0);
    remove(path);

    // live town record: id 0x79460007 (slot 7), world 0x7739000B, (240,240)-(480,480)
    std::vector<uint8_t> rec(kSceneStride, 0);
    auto putU = [&rec](uint32_t off, uint32_t v) { memcpy(&rec[off], &v, 4); };
    auto putF = [&rec](uint32_t off, float v) { memcpy(&rec[off], &v, 4); };
    putU(0, 0x79460007);
    putU(12, 0x7739000B);
    putU(236, 141);
    putF(256, 240.f);
    putF(260, 240.f);
    putF(376, 480.f);
    putF(380, 480.f);
    SceneRecord s;
    CHECK(DecodeScene(rec.data(), 7, known, &s) && s.world == 0x7739000Bu && s.x1 == 480.f);
    CHECK(!DecodeScene(rec.data(), 8, known, &s));  // id index must match the slot
    putU(236, 999);
    CHECK(!DecodeScene(rec.data(), 7, known, &s));  // unknown scene SNO
    putU(236, 141);
    putF(376, 240.5f);
    CHECK(!DecodeScene(rec.data(), 7, known, &s));  // degenerate rectangle
}

static void TestBigMap() {
    const Vec2 player{500.f, 500.f};
    const int kLiveOrientation = 2;  // "rotate -135", confirmed in-game
    // the player (no pan) is the window centre
    Vec2 p = WorldToBigMap(player, player, {0.f, 0.f}, 2560.f, 1440.f, kLiveOrientation);
    CHECK(std::fabs(p.x - 1280.f) < 0.01f && std::fabs(p.y - 720.f) < 0.01f);
    // 1 world unit = H/1200 px; world (-1,-1) direction is screen up
    p = WorldToBigMap({player.x - 100.f, player.y - 100.f}, player, {0.f, 0.f}, 2560.f, 1440.f, kLiveOrientation);
    CHECK(std::fabs(p.x - 1280.f) < 0.5f && std::fabs((720.f - p.y) - 141.42f * 1.2f) < 0.5f);
    // panning the map by +d moves everything as if the player stood at player + d
    const Vec2 pan{30.f, -20.f};
    const Vec2 a = WorldToBigMap({600.f, 450.f}, player, pan, 2560.f, 1440.f, kLiveOrientation);
    const Vec2 b = WorldToBigMap({600.f, 450.f}, {player.x + pan.x, player.y + pan.y}, {0.f, 0.f}, 2560.f, 1440.f,
                                 kLiveOrientation);
    CHECK(std::fabs(a.x - b.x) < 0.01f && std::fabs(a.y - b.y) < 0.01f);
}

static void TestWorldToScreen() {
    const Vec2 player{1000.f, 900.f};
    Vec2 p;
    // the player: horizontally centred, a little above the vertical centre
    CHECK(WorldToScreen(player, 0.f, player, 2560.f, 1440.f, &p));
    CHECK(std::fabs(p.x - 1280.f) < 1.f && p.y > 0.4f * 1440.f && p.y < 0.5f * 1440.f);
    Vec2 up, right;
    // same axes as the minimap check: world (-1,-1) is screen up, (-1,+1) screen right
    CHECK(WorldToScreen({player.x - 10.f, player.y - 10.f}, 0.f, player, 2560.f, 1440.f, &up));
    CHECK(WorldToScreen({player.x - 10.f, player.y + 10.f}, 0.f, player, 2560.f, 1440.f, &right));
    CHECK(up.y < p.y - 50.f && std::fabs(up.x - p.x) < 5.f);
    CHECK(right.x > p.x + 50.f && std::fabs(right.y - p.y) < 5.f);
    CHECK(!WorldToScreen({player.x + 500.f, player.y + 500.f}, 0.f, player, 2560.f, 1440.f, &p));  // off screen

    CHECK(IsBonusDrop("GeneralUtility", "Angelic Crucible"));
    CHECK(IsBonusDrop("GeneralUtility", "Ramaladni's Gift"));
    CHECK(IsBonusDrop("DemonicKey", "Key of Terror"));
    CHECK(IsBonusDrop("UpgradeableJewel", "Bane of the Stricken"));
    CHECK(IsBonusDrop("CraftingReagent", "Key of War"));
    CHECK(!IsBonusDrop("CraftingReagent", "Death's Breath"));
    CHECK(!IsBonusDrop("Ring", "Puzzle Ring"));
}

static void TestUiGeometry() {
    auto near1 = [](float a, float b) { return std::fabs(a - b) < 1.0f; };
    // live, 2560x1440: backpack control UI rect -> measured screen rect
    const UiRect bp{1293.f, 622.f, 1853.f, 954.f};
    const UiRect s = UiToScreen(bp, 2560.f, 1440.f);
    CHECK(near1(s.x0, 1871.f) && near1(s.y0, 746.f) && near1(s.x1, 2543.f) && near1(s.y1, 1145.f));
    // 4:3 screen: no horizontal offset
    const UiRect q = UiToScreen({0.f, 0.f, 1600.f, 1200.f}, 1600.f, 1200.f);
    CHECK(near1(q.x0, 0.f) && near1(q.x1, 1600.f) && near1(q.y1, 1200.f));

    UiLayout ui;
    ui.backpack = {0.f, 0.f, 100.f, 60.f};  // 10 x 6 cells of 10 x 10
    ui.stash = {0.f, 0.f, 70.f, 100.f};     // 7 x 10 cells of 10 x 10
    ui.slots[1] = {5.f, 6.f, 7.f, 8.f};
    UiRect r;
    CHECK(!ItemScreenRect(ui, kItemLocationBackpack, 3, 2, 2, &r));  // inventory closed
    ui.inventoryOpen = 1;
    CHECK(ItemScreenRect(ui, kItemLocationBackpack, 3, 2, 2, &r) && r.x0 == 30.f && r.y0 == 20.f &&
          r.x1 == 40.f && r.y1 == 40.f);  // 2 cells tall
    CHECK(ItemScreenRect(ui, 1, 0, 0, 2, &r) && r.x0 == 5.f && r.y1 == 8.f);  // head slot rect
    CHECK(!ItemScreenRect(ui, kItemLocationStash, 1, 23, 1, &r));          // stash closed
    ui.stashOpen = 1;
    ui.stashTab = 2;
    CHECK(ItemScreenRect(ui, kItemLocationStash, 1, 23, 1, &r) && r.x0 == 10.f && r.y0 == 30.f);  // tab 2, row 3
    CHECK(!ItemScreenRect(ui, kItemLocationStash, 1, 13, 1, &r));          // tab 1: not shown
    ui.stashTab = -1;
    CHECK(!ItemScreenRect(ui, kItemLocationStash, 1, 23, 1, &r));          // tab unknown
}

static void TestItemAttributes() {
    // quality levels seen live: gems 1, Ascended Armor 7/Greaves 8 (rare), legendaries 9
    CHECK(RarityFromQuality(1, false) == ItemRarity::Common);
    CHECK(RarityFromQuality(3, false) == ItemRarity::Magic);
    CHECK(RarityFromQuality(5, false) == ItemRarity::Magic);
    CHECK(RarityFromQuality(6, false) == ItemRarity::Rare);
    CHECK(RarityFromQuality(8, false) == ItemRarity::Rare);
    CHECK(RarityFromQuality(9, false) == ItemRarity::Legendary);
    CHECK(RarityFromQuality(9, true) == ItemRarity::Set);  // e.g. Guardian's Gaze (no _Set_ in its code)
    CHECK(RarityFromQuality(7, true) == ItemRarity::Rare); // set flag only matters for legendaries
    // keys: no modifier -> 0xFFFFF000 | index; bucket = (key ^ key >> 12) & mask
    CHECK(AttribKey(kAttrItemQualityLevel) == 0xFFFFF17Fu);
    CHECK(AttribBucket(0xFFFFF17Fu, 255) == ((0xFFFFF17Fu ^ 0x000FFFFFu) & 255));
    CHECK(AttribBucket(AttribKey(kAttrAncientRank), 255) < 256);
}

static void TestSnoTable() {
    const char* path = "test_sno_actors.tsv";
    FILE* f = fopen(path, "wb");
    CHECK(f != nullptr);
    if (f == nullptr) return;
    fputs("sno\tname\tsubtype\tmobility\tkind\r\n74706\tDemonhunter_Female\tPlayer\tdynamic\tPlayer\r\n"
          "4675\tMarkerLocation\tNone\tstatic\tServerProp\r\n", f);
    fclose(f);
    SnoTable t;
    CHECK(t.Load(path) && t.size() == 2);
    const SnoInfo* i = t.Find(74706);
    CHECK(i != nullptr && i->name == "Demonhunter_Female" && i->kind == "Player");
    CHECK(t.Find(1) == nullptr);
    remove(path);
}

// Attribute groups as the game lays them out, in this process's own memory: a block of groups, each with its id at +0, the
// bucket mask at +0x18, the buckets at +0x34 and chains of { u64 next, u32 key, u32 value }.
struct FakeAttribBlock {
    std::vector<uint8_t> mem = std::vector<uint8_t>(static_cast<size_t>(kAttribGroupStride) * 4);
    std::vector<std::unique_ptr<uint8_t[]>> entries;
    [[nodiscard]] uint64_t base() const { return reinterpret_cast<uint64_t>(mem.data()); }
    uint8_t* Group(uint32_t id) { return mem.data() + static_cast<size_t>(id & 0xFFFF) * kAttribGroupStride; }
    void Header(uint32_t id) {
        const uint32_t mask = 31;
        memcpy(Group(id), &id, 4);
        memcpy(Group(id) + 0x18, &mask, 4);
    }
    // the attribute, at the head of its bucket (or of `bucket`, to put it where it does not belong)
    void Set(uint32_t id, uint32_t index, uint32_t value, int bucket = -1) {
        Header(id);
        const uint32_t key = AttribKey(index);
        uint8_t* slot = Group(id) + kAttribBucketsOffset + 8ull * (bucket >= 0 ? static_cast<uint32_t>(bucket) : AttribBucket(key, 31));
        auto e = std::make_unique<uint8_t[]>(16);
        memcpy(e.get(), slot, 8);
        memcpy(e.get() + 8, &key, 4);
        memcpy(e.get() + 12, &value, 4);
        const uint64_t at = reinterpret_cast<uint64_t>(e.get());
        memcpy(slot, &at, 8);
        entries.push_back(std::move(e));
    }
};

// A rescan looks for the groups that are missing. It must not cost the blocks that work: the life bars and buffs in them
// would be gone until the next one.
static void TestAttribRescan() {
    const std::optional<Process> proc = Process::OpenByPid(GetCurrentProcessId());
    CHECK(proc.has_value());
    if (!proc) return;
    constexpr uint32_t kPlayer = 0x50001, kMonster = 0x60002;
    FakeAttribBlock player, monster;
    player.Set(kPlayer, kAttrHitpointsMaxTotal, 111);
    monster.Set(kMonster, kAttrHitpointsMaxTotal, 222);
    AttribTable table;
    const auto rescan = [&](uint32_t group) {
        AttribBlockScan scan({group});
        for (const FakeAttribBlock* b : {&player, &monster}) scan.Match(b->mem.data(), b->mem.size(), b->base(), b->mem.size());
        CHECK(scan.Finish(&table) == 1);
    };
    const auto life = [&](uint32_t group) {
        uint32_t v = 0;
        return table.Get(*proc, group, kAttrHitpointsMaxTotal, &v) == AttribTable::Result::Found ? v : 0u;
    };
    rescan(kPlayer);
    CHECK(life(kPlayer) == 111 && life(kMonster) == 0);
    rescan(kMonster);
    CHECK(life(kPlayer) == 111 && life(kMonster) == 222);
    CHECK((table.GetBases() == std::vector<uint64_t>{monster.base(), player.base()}));  // the newest first
    rescan(kMonster);
    CHECK(table.GetBases().size() == 2);  // found again: not listed twice
    std::vector<uint64_t> many(100, 0x1000);
    table.SetBases(many);
    rescan(kPlayer);
    CHECK(table.GetBases().size() <= kMaxAttribBases && table.GetBases().front() == player.base());
    for (size_t i = 0; i < many.size(); ++i) many[i] = 0x100000 + i * 0x1000;
    table.SetBases(many);
    rescan(kPlayer);
    CHECK(table.GetBases().size() == kMaxAttribBases && life(kPlayer) == 111);
}

// An item in a block the game has freed (header still there, attributes gone) is unknown, not "common, neither ancient
// nor primal": as such a primal went into the anvil in spite of "keep every primal".
static void TestItemReader() {
    const std::optional<Process> proc = Process::OpenByPid(GetCurrentProcessId());
    CHECK(proc.has_value());
    if (!proc) return;
    ItemNameTable names;
    const char* path = "test_items_reader.tsv";
    {
        File f = OpenFile(path, L"wb");
        CHECK(f != nullptr);
        if (f == nullptr) return;
        fputs("gbid\tsno\ttype\tcode\tname\tset_gbid\twidth\theight\n"
              "11\t1\tRing\tUnique_Ring_017_p4\tOculus Ring\t4294967295\t1\t1\n"
              "12\t2\tGenericHelm\tHelm_003\tCoif\t4294967295\t1\t2\n"
              "13\t3\tGem\tx1_Emerald_07\tImperial Emerald\t4294967295\t1\t1\n", f);
    }
    CHECK(names.Load(path));
    remove(path);
    const SnoInfo info{"sno_name", "Item"};
    enum : uint32_t { kRing = 11, kHelm = 12, kEmerald = 13 };  // item ids of the table above
    constexpr uint32_t kSomeAttr = 380;                          // durability: says nothing about the quality
    auto record = [](uint32_t gbid, uint32_t group, int location) {
        AcdItemRecord r;
        r.acd = 100;
        r.sno = 5;
        r.gbid = gbid;
        r.attribGroup = group;
        r.location = location;
        return r;
    };
    AttribTable table;
    auto describe = [&](const AcdItemRecord& r, ItemSnapshot* it) {
        *it = ItemSnapshot{};
        const bool known = DescribeItem(*proc, table, names, info, r, it);
        it->location = static_cast<uint8_t>(r.location);
        return known;
    };
    SalvageRules keep;
    keep.keepAncient = keep.keepPrimal = true;
    ItemSnapshot it;

    // everything there: an unidentified primal ring, kept by the rules
    FakeAttribBlock good, freed;
    good.Set(1, kAttrItemQualityLevel, 9);
    good.Set(1, kAttrAncientRank, 2);
    good.Set(1, kAttrUnidentified, 1);
    table.SetBases({good.base()});
    CHECK(describe(record(kRing, 1, kItemLocationBackpack), &it));
    CHECK(it.rarity == ItemRarity::Legendary && it.primal && !it.ancient && !it.identified);
    CHECK(!strcmp(it.name, "Oculus Ring") && !strcmp(it.typeName, "Ring") && it.height == 1);
    CHECK(!IsSalvageCandidate(it, SafeArea{}, keep, &it, 1));

    // the block we know was freed: unknown, never a candidate, and "salvage all" is off as long as one such item is there
    freed.Header(1);
    freed.Header(2);
    table.SetBases({freed.base()});
    CHECK(!table.HasEntries(*proc, 1) && !table.HasEntries(*proc, 3));
    CHECK(!describe(record(kRing, 1, kItemLocationBackpack), &it));
    CHECK(it.rarity == ItemRarity::Unknown && !IsSalvageCandidate(it, SafeArea{}, SalvageRules{}, &it, 1));
    CHECK(!describe(record(kHelm, 2, kItemLocationBackpack), &it) && it.rarity == ItemRarity::Unknown);  // not only legendaries
    ItemSnapshot two[2] = {it, it};
    two[1].rarity = ItemRarity::Rare;
    CHECK(!CanSalvageAllOfQuality(ItemRarity::Rare, two, 2, SafeArea{}, SalvageRules{}));
    // the block the item moved to is known as well: the freed one does not hide it
    table.SetBases({freed.base(), good.base()});
    CHECK(describe(record(kRing, 1, kItemLocationBackpack), &it) && it.primal);

    // the freed group's buckets lead to memory that is used for something else by now
    FakeAttribBlock reused;
    const uint32_t home = AttribBucket(AttribKey(kSomeAttr), 31);
    reused.Set(2, kSomeAttr, 1, static_cast<int>((home + 1) & 31));
    table.SetBases({reused.base()});
    CHECK(!table.HasEntries(*proc, 2) && !describe(record(kHelm, 2, kItemLocationBackpack), &it));

    // a grey item may do without a quality, and a stack of gems does: those are common, not unknown
    FakeAttribBlock plain;
    plain.Set(2, kSomeAttr, 1);
    plain.Set(3, kAttrItemStackQuantityLo, 104);
    plain.Set(1, kSomeAttr, 1);
    table.SetBases({plain.base()});
    CHECK(table.HasEntries(*proc, 2));
    CHECK(describe(record(kHelm, 2, kItemLocationBackpack), &it) && it.rarity == ItemRarity::Common && it.identified);
    CHECK(describe(record(kEmerald, 3, kItemLocationBackpack), &it) && it.rarity == ItemRarity::Common && it.stack == 104);
    // but worn gear and legendaries always have one: something was not read
    CHECK(!describe(record(kHelm, 2, 1), &it) && it.rarity == ItemRarity::Unknown);
    CHECK(!describe(record(kRing, 1, kItemLocationBackpack), &it) && it.rarity == ItemRarity::Unknown);
}

// The reader's loop: decide about the refresh first, then read what the game shows into a snapshot that starts empty.
static void TestInventoryPace() {
    InventoryPace pace;
    int refreshes = 0;
    auto run = [&](uint64_t from, uint64_t to, bool salvage, bool cube) {
        refreshes = 0;
        for (uint64_t now = from; now < to; now += 10) {
            UiLayout ui;  // a new snapshot: nothing is open until the game's dialogs have been read
            if (pace.Due(now)) {
                pace.Read(now);
                ++refreshes;
            }
            ui.salvageOpen = salvage ? 1 : 0;
            ui.cubeOpen = cube ? 1 : 0;
            pace.Seen(ui);
        }
        return refreshes;
    };
    CHECK(pace.Due(0));                         // the first read is due at once
    CHECK(run(0, 10000, false, false) == 10);   // once a second
    CHECK(run(10000, 20000, true, false) == 50);  // at the anvil five times a second
    CHECK(run(20000, 30000, false, true) == 50);  // and at the cube
    CHECK(run(30000, 40000, false, false) == 10);
}

static void TestItemNames() {
    const char* path = "test_items_gbid.tsv";
    FILE* f = fopen(path, "wb");
    CHECK(f != nullptr);
    if (f == nullptr) return;
    // the one-handed type column is free text; names carry apostrophes
    fputs("gbid\tsno\ttype\tcode\tname\tset_gbid\r\n"
          "1638662964\t210851\tHelm\tUnique_Helm_009\tNatalya's Gaze\t269541907\r\n"
          "335491449\t221518\tHelm\tUnique_Helm_015_x1\tCoif\t4294967295\r\n"
          "760767651\t395305\tHandXbow\tP42_handXbow_norm_unique_03\tThe Demon's Demise\t4294967295\r\n"
          "2549354844\t460892\tHelm_Necromancer\tP6_Necro_Set_1_Helm\tRathma's Skull Helm\t1113279415\r\n"
          "1565454584\t4448\tGenericHelm\tHelm_003\tCoif\t4294967295\r\n"
          "12345\t1\tRing\tOld_Format\tNo Set Column\r\n", f);  // 5-column rows still load
    fclose(f);
    ItemNameTable t;
    CHECK(t.Load(path) && t.size() == 6);
    const ItemNameInfo* n = t.Find(1638662964u);  // > INT_MAX: must parse as unsigned
    CHECK(n != nullptr && n->name == "Natalya's Gaze" && n->type == "Helm" && n->inSet);
    CHECK(t.Find(335491449u) != nullptr && !t.Find(335491449u)->inSet);  // -1 = no set
    CHECK(t.Find(12345u) != nullptr && !t.Find(12345u)->inSet);
    CHECK(t.Find(1) == nullptr);
    // legendary by the code, however "unique" is written, or by belonging to a set; one missing legendary made the
    // reader reject the whole list of cubed items
    CHECK(t.LegendaryGbids() == (std::unordered_set<uint32_t>{1638662964u, 335491449u, 760767651u, 2549354844u}));
    remove(path);
    // slot names (live: quiver in 3, bow in 4)
    CHECK(!strcmp(ItemLocationName(3), "Off hand") && !strcmp(ItemLocationName(4), "Main hand"));
    CHECK(!strcmp(ItemLocationName(kItemLocationBackpack), "Backpack"));
    CHECK(!strcmp(ItemLocationName(kItemLocationUnknown), "-"));
}

static void TestMapOrientation() {
    auto approx = [](Vec2 a, float x, float y) { return std::fabs(a.x - x) < 1e-4f && std::fabs(a.y - y) < 1e-4f; };
    const float r2 = 1.41421356f;
    // in-game measurement: player directly below a pylon -> world (-1,-1) is screen up
    CHECK(approx(OrientForMap({-1.f, -1.f}, 1), 0.f, r2));
    CHECK(approx(OrientForMap({-1.f, -1.f}, 2), 0.f, r2));
    // the two candidates differ only in left/right
    CHECK(approx(OrientForMap({1.f, -1.f}, 1), r2, 0.f));
    CHECK(approx(OrientForMap({-1.f, 1.f}, 2), r2, 0.f));
    CHECK(approx(OrientForMap({3.f, 4.f}, 0), 3.f, 4.f));  // raw is identity
}

int main() {
    TestSceneDeterminism();
    TestSceneContents();
    TestReplayRoundtrip();
    TestWorldToMinimap();
    TestAobScanner();
    TestPickPlayerCluster();
    TestSharedRing();
    TestActorRecords();
    TestClassifyActor();
    TestSnoTable();
    TestItemNames();
    TestItemReader();
    TestAttribRescan();
    TestInventoryPace();
    TestMonsterQuality();
    TestItemAttributes();
    TestUiGeometry();
    TestWorldToScreen();
    TestBigMap();
    TestScenes();
    TestLearnedSceneCells();
    TestShrineLabels();
    TestSalvageRules();
    TestKeepReasons();
    TestItemSearch();
    TestRiftProgress();
    TestRiftTracker();
    TestSalvageAll();
    TestRiftTimer();
    TestPaths();
    TestProfiles();
    TestSettingsTable();
    TestHostApi();
    TestMonsterAffixes();
    TestAffixMask();
    TestBoxes();
    TestPluginAssets();
    TestEffects();
    TestGameClock();
    TestWallet();
    TestWalletOfNewCharacter();
    TestArmory();
    TestItemTags();
    TestCube();
    TestPlayerStats();
    TestPowerNames();
    TestDisplayNames();
    TestRareNames();
    TestPluginSettings();
    TestLuaSandbox();
    TestLuaBudget();
    TestLuaEffects();
    TestPluginSwitch();
    TestLuaBox();
    TestLuaImage();
    TestTimeTracker();
    TestLuaLibraries();
    TestHealthBars();
    TestDamageMeter();
    TestIllusionMarker();
    TestEffectsPlugin();
    TestGroundEffectsPlugin();
    TestCorpsesPlugin();
    TestRiftLogPlugin();
    TestPlayerStatsPlugin();
    TestGroundEffectList();
    TestMaterialsPlugin();
    TestCubePlugin();
    TestTimeTrackerPlugin();
    TestConventionPlugin();
    TestConventionClassTable();
    TestRaii();
    TestScenesOfWorld();
    TestLocalPlayer();
    TestSnapshotInterp();
    TestAcdItemDecode();
    TestMapOrientation();
    TestCubeCraft();
    if (g_failures == 0) {
        std::print("all core tests passed\n");
        return 0;
    }
    std::print("{} test failure(s)\n", g_failures);
    return 1;
}
