# Engine mining — TurboHUD.exe decompilation (2026-10-30)

## Status (updated 2026-10-31): the findings below are implemented in the reader

Written as a log, oldest first: an early claim can be retracted further down (one is struck out), and the sections from
"Old TurboHUD ... de-protected" on are the current knowledge (actor list, ACDs, attributes, UI controls, scenes, gizmos, rift
progress, and at the end buffs, cooldowns and the ring). The first sections describe how the engine was taken apart and are kept
for the method.

## What was beaten

- TurboHUD.exe is protected by a serious .NET obfuscator:
  - type/method names replaced with invisible-Unicode identifiers
  - MethodDef RVAs booby-trapped (fake fat headers, absurd code sizes) that
    wedge naive IL parsers (dncil); metadata streams lie about their sizes
- dncil-based miner wedged on ~5% of methods; abandoned after stall-kill
  analysis showed the scale.
- **dnSpyEx (self-contained, dnSpy.Console.exe)** decompiled the whole engine
  cleanly to C#: 489 files under %TEMP%\d3hud_decomp\engine (+ sno\).

## Key artifacts found

1. Reader P/Invoke family: `engine\cf7cf57e2\93402.cs` — ReadProcessMemory
   overloads (RID 17662-17671), VirtualQueryEx, OpenProcess. Obfuscated names,
   readable signatures.
2. **Offset tables are DECIMAL literals** (not hex!):
   - `'GMCr-QP6t...'cs` (1.5 MB class, contains RPM calls): 76 distinct
     struct-sized decimals, evenly spaced (1136, 1144, 1172-1188 stride 4...)
     = struct walk offsets.
   - `'32...'cs`: 487 sequential ids (1000+) = attribute/SNO enumerations.
3. **Readable settings keys survive**: e.g. "utility.diablo_window_title"
   (semantic anchors for mapping obfuscated classes to purposes).
4. Huge named interface file (`'498‪.cs'`): thousands of named SNO powers
   (Generic_DiabloCharge...) — the SNO API surface, intact.
5. Turbo.SNO.dll decompiled clean (63 types) under sno\.

## Session 2 results (offset extraction + validation)

- **All FieldOffset struct layouts extracted**: 394 fields / 50 clusters from
  the decompiled engine -> analysis/struct_layouts.json (offsets + TYPES,
  names obfuscated). Multi-line [FieldOffset(N)] + declaration parsing.
- Notable clusters: #3 (floats 192-224, span 956), #33 (5 floats + 10 bools),
  #37 (floats 256-264, 376-392), #45 (span 2688: ptr@1136 int@1144 floats
  1176-1188, longs 2656/2688).
- **VALIDATED in captures**: actor transform records (x,z,y) with preceding
  quaternion; player's own record at 0x25FB2E19670 in cap_town reads
  (374.86, 502.84, y=24.05) - exactly the pre-walk position.
- ~~ACTOR TRANSFORM ARRAY FOUND~~ **RETRACTED (session 3)**: the claimed
  stride-0x70 [quat][x z y] array at 0x25FB1607680 does not hold up.
  tools/find_xform_array.py: at that address entries are [x z y r a ±a 0 ...]
  (no quaternion, mirrored pairs, all = player pos) - geometry/collision-like.
  Loose quat check: 85 runs in cap_town, top ones non-unit quat (0,0,0,-0.468),
  y=0.10, duplicated in 3 regions, nothing points to their starts; cap_combat2
  has 0. Strict unit-quat check: only one static 15-entry table (identical in
  both captures). => no actor list here; do not chase its header.
- Cluster-45 absolute-base mapping UNRESOLVED: 2145 pair-copies in cap_town
  have no pointer at pair-44; most pair hits are bare value-copies, not
  records. Need array-header discovery instead.

## Next (session 3 plan, in order)

1. **Module-base trace**: TurboHUD stores Process.MainModule.BaseAddress via a
   setter (files o9%N7W^... and ‫⁭.cs). Every exe-static root is base+const;
   find readers of that getter, collect the constants, test each in captures
   (D3 exe = 0x7FF645E30000, 32.1 MB in cap_town/cap_combat2).
   Known: base+0x1471570 (21435760, read as int[]) = static int table, NOT actors.
2. Layout-matched pool: find the player's record via cluster-45 offsets
   (pos floats 1176-1188), infer record size, walk neighbours.
3. Fallback: pointer-scan back from entity position families.

### Session 3 results
- Step 1 (static trace) BLOCKED: calls go through runtime-bound delegate
  proxies (fields of class 02..64.. initialised from encoded tokens), and
  constants are decrypted at runtime (<Module>.X<T>(long key)). Of 243
  literals in exe-image range, only 0x1471570 is a real exe offset (the rest
  are attribute keys / item SNOs). Roots likely live in the encrypted pool.
- Step 2 (layout match) NEGATIVE so far: no record in cap_town with player pos
  at c11@216 / c3@192..212 / c37@256 / c45@1176 plus ASCII name@8. Cluster #3
  shape (id@0, sno@136, unit quat@192, pos@208) gives 102 scattered hits, none
  near the player, no common stride. Live actors have no "Name-NNNN" ASCII
  strings (all 4213 such strings are sound assets). The FieldOffset structs
  may be TurboHUD-side interop structs, not raw game layouts.
- exe base 0x7FF645E30000 is IDENTICAL in cap_town and cap_combat2 while heaps
  differ (0x25F.. vs 0x13C..) -> cross-capture pointer-chain intersection
  (CE-style) is viable: a chain exe+off -> ... -> player pos valid in BOTH
  captures with the same offsets is a stable root.
- tools/ptrscan.py (town player (374.861,502.844) -> combat (414.145,1582.391)),
  depth 5, maxoff 0x1000: 42 exe roots / 365 chains in A, **0 valid in B**.

## Old TurboHUD (21.1.14.0, for D3 2.6.10.71814) - de-protected

- ConfuserEx (modified) with normal-mode anti-tamper. de4dot-cex detects it
  only with -p crx and crashes in block deob (even with --no-cflow-deob first).
- **tools/cex_antitamper.py**: static remover - parses the anti-tamper routine
  from the dnSpy output of <Module>, ports the key derivation, decrypts the
  protected section (VA 0x2000, 861 KB) into a copy. Works; dnSpy then gives
  full method bodies. Plain-text strings label the managers.
  Work copies: %TEMP%\th_old_work, decompile %TEMP%\d3hud_decomp_old2(_named),
  helpers %TEMP%\th_tools (rename.py = stable i_xxxxxx names).
- **How it finds everything ("daf scan") = heap allocator walk, no pointer chains:**
  - exe-static ptr -> allocator obj -> (104-B struct).ptr -> (112-B struct)
    holds [start, end]. Walk blocks: 32-byte header, uint at +24 =
    (size<<1)|inUse, data at +32, next = block + 32 + size. First in-use block
    is a small-block arena walked the same way. Builds addr->size map.
  - Managers are then found by SIZE signature + shape check, e.g. ObjectManager
    (2.6.10): block size AlignUp(3064,32)=3072 (or +32) with ptr@+2928 -> block
    of 320(+32) bytes (container hdr), int@hdr+256 = count > 0, ptr@hdr+288 ->
    block of 152*count(+32) bytes. Same pattern for AcdManager, PlayerData,
    LevelArea, TrickleManager, containers (log strings name them all).
- **Current TurboHUD uses the SAME walk** (new decompile, renamed copy in
  %TEMP%\d3hud_decomp_new_named, file TCPMessageServer.cs ~L280-355): reads
  104-B then 112-B struct, 32-B headers, (size<<1)|inUse at +24.
- 2.6.10 map (old decompile): heap root = exe+37687424 (0x23F1180) [globals
  class i_74dda6 has more exe offsets]. 104-B struct: ptr@+88 -> 112-B
  struct: start@+8, end@+104. Everything else hangs off ObjectManager (OM):
  actor container = *(OM+2672), world = *(OM+2928), scene = *(OM+2808),
  acd container = *(*(AcdManager+8)+24), fast-attrib-group via *(OM+400)...
  Container header (364 B): name[256]@0, max index (short) @+264, ptr to
  block list @+288, magic 0x600DF00D @+328, block bit-shift @+360; element =
  blocks[i>>shift] + itemSize*(i & mask).
- **CAPTURE BUG (root cause of several dead ends)**: Reader --capture skipped
  every region > 64 MB. Exe globals hold 3742 ptrs into 0x25F.., only 24 land
  in captured memory; 3704 fall in the uncaptured giant arena below
  0x25F38018000. Fixed (2026-10-30): big MEM_PRIVATE regions now dumped in
  16 MB chunks (64 KB fallback on read failure); only big MEM_MAPPED skipped.
  **All existing captures are incomplete - re-capture before further analysis.**
- **Full captures (2026-10-30): cap_full_town, cap_full_town_pylon+bos**
  (exe 0x7FF664CF0000; heap ptrs in exe data now 3720/3731 readable).
- **ALLOCATOR ROOT FOUND (current client)**: exe+0x146DD08 with the exact
  2.6.10 offsets (*root -> +88 -> start@+8 / end@+104): 940 MB arena, 39 big
  blocks; first block's data (0x...C060) = 67 MB small-block sub-arena, also
  rooted at exe+0x146DCE8/+0x146DCF8; 250,053 small blocks. Walk stops at a
  zero-size header (unused tail). Block list: cap_full_town/daf_blocks.npy.
  - BUT: no 0x600DF00D at +328 in any of its blocks, and none of the top
    position-pair copies lie inside it -> actors/containers live in ANOTHER
    allocator. Other root candidates from brute force (looser offsets):
    exe+0x14641E8, exe+0x1464610 (~2 GB ranges), more in exe+0x146DCxx..DExx.
  - Container names exist only as exe string literals (RActors @exe+0xFE6A18,
    ActorCommonData @exe+0x109B028, FastAttribGroups, Markers) and NOTHING in
    the heap points at them -> containers no longer carry the name (inline or
    pointer). Identify containers by layout instead.
  - Player position in cap_full_town not yet pinned down (candidates
    (969.81,223.43) x879, (402.55,410.45) x367 ...).
- **ACTOR LIST FOUND (2026-10-30, cap_full_town_new_tristam_waypoint +
  cap_full_town_pylon+bos)** - tools/actors.py:
  - Player (waypoint) pos (401.730, 555.009, y 24.908), x3035 copies.
  - Actor array, stride 0x4F8 (1272 B), slot i at base + i*0x4F8:
    +0x00 u32 id (low16 = slot, 0xFFFFFFFF = free), +0x08 name[128] (EMPTY
    in this client), +0x88 u32 ACD id (-1 = client-only), +0x8C u32 actor
    SNO, +0x90 u32 -1 for gizmos/players/items BUT a real value for monsters
    (e.g. 0x668E) - do not require -1 when decoding (live bug 2026-10-30:
    no monster dots), +0xA8 rotation (2 floats), +0xB0 pos (x, z, y).
  - Live monsters mostly have acd -1 at +0x88 -> no acd filter for monsters.
  - Map orientation (in-game: player directly below pylon): world (-1,-1) is
    screen UP; user confirmed "rotate -135" (screen right = world (-1,+1)),
    no mirror. Now the live default.
  - +0x250 is NOT a death flag: activity/LOD state, 5 within ~60 u of the
    player, 0/4 farther away, alive or dead (F10 dumps 130733 vs 130743).
  - **Death = acd link at +0x88 cleared to -1**: F10 dumps 131044 (pack alive)
    vs 131050 (same spot, pack dead): 10/10 monsters went valid -> -1. Also
    flipping on death: +0x2E0 (-1 -> value), +0x16C/+0x170 (0 -> 1/6).
    Earlier "live monsters without acd" were corpses; the original no-monsters
    bug was the +0x90 == -1 decode requirement. Corpses despawn after a while
    (slot freed).
  - Portals are Gizmos, e.g. p76_Portal_GraveyardAct1_SeasonTheme (its
    P76_PortalSpawner_* monster is hidden).
- **ACD records (game state) - src/reader/AcdTable.cpp**: stride 0x3C0,
  +0x00 u32 acd id (== actor +0x88), +0x90 u32 actor SNO, **+0xB8 u32 monster
  quality** (0 normal, 1 champion, 2 rare, 3 minion, 4 unique, 5 hireling,
  7 boss). Verified live: 3 blue Dark Berserkers = 1, hireling = 5, 35 others
  0. Records live in >= 2 memory blocks with interleaved indices (block
  layout not decoded); lookup tries every implied base
  (addr - (id & 0xFFFF) * 0x3C0) and accepts only an exact id match.
  Bases found by scanning for (acd id, sno@+0x90) of linked actors.
  (The record with the sno 4 bytes after the id is a different structure.)
- **Items are ACD records** (no world actor): +0xB4 u32 GBID, +0x124 i32
  location (0 backpack, 1..13 equipped: 1 head 2 torso 3 OFF hand 4 MAIN
  hand 5 hands 6 waist 7 feet 8 shoulders 9 legs 10 bracers 11/12 rings
  13 neck; 15 stash; 16/17 potions; 20 socketed gems; 22..34 follower),
  +0x128 column, +0x12C row. Some blocks hold only items -> AcdTable
  discovery also accepts "known SNO + plausible location" records (>= 3 per
  block). Live: 13 equipped + 43 backpack + 292 stash.
- **Unidentified flag: ACD +0x190 u32 == 1** (pointers at +0x180/+0x188 set
  only then). Verified: user banked all identified items -> backpack 8/8
  gear = 1, gems/crucibles 0, equipped 13/13 = 0; stash 5/314 = 1.
- **Item attributes (src/reader/AttribTable.cpp)**: ACD +0x130 = fast
  attribute group id. Group (stride 0x12E8, >= 2 blocks; exact-id lookup like
  ACDs): +0 id, +4 flags, inline map at +0x18 (mask at map+0, buckets
  u64[mask+1] at map+0x1C = group+0x34). Entries [u64 next][u32 key][u32 val],
  key = idx | mod<<12 (0xFFFFF000|idx = no modifier), bucket =
  (key ^ key>>12) & mask (32/32 live). analysis/attributes.tsv = 2.6.10 list
  (from TurboHUD data/actor_attributes.bin); current indices are +5 from ~380:
  383 Item_Quality_Level (1 normal, 3-5 magic, 6-8 rare, 9 legendary),
  413 Ancient_Rank (1 ancient, 2 primal), 414 Unidentified (also on
  crucibles/consumables - authoritative; ACD +0x190 is gear-only), 386
  Item_Equipped, 380/381 durability, 1209 Dexterity_Item, 1322 Season.
  Ancient rank is readable on UNIDENTIFIED items (unided reveal).
  Set membership: items_gbid.tsv set_gbid column (gamebalance col 6; -1 none)
  - codes without "_Set_" (Guardian's Gaze) are sets too.
  Pitfall: an ACD+0x4 "group id" match was the empty name field (0) - always
  require non-zero ids.
- **Hovered item (src/reader/UiTooltip.cpp)**: UI control
  "Root.TopLayer.tooltip_dialog_background.tooltip_2" (TurboHUD
  IInventoryController.HoveredItem). Control: +0x18 u64 flags (bit 2 =
  visible), +0x30 u64 path hash, +0x38 path string, +0xCB0 u32 ACD id of the
  shown item (same as 2.6.10; live: last hovered = Unholy Plates). Found via
  the UI manager table (536-byte entries: path inline, control ptr 512 bytes
  after the path); 8 copies of the path string exist in memory.
- **UI geometry (src/reader/UiControls.cpp)**: same control layout gives
  +1176 f32 rect x0,y0,x1,y1 (virtual UI units, 1200 tall, centred 4:3
  area: screen x = (x + (W - 4H/3)*600/H) * H/1200, y = y * H/1200 - live
  2560x1440 backpack (1293,622)-(1853,954) -> (1871,746)-(2543,1145)) and
  +1224 i32 anim state. Controls: inventory_button_backpack (10x6 grid),
  inventory_button_<head|torso|armRight(=loc 3)|armLeft(=loc 4)|hands|waist|
  feet|shoulders|legs|bracers|fingerRight(=11)|fingerLeft(=12)|neck>,
  stash_dialog_mainPage.panel (open) / .button_stash (7x10 grid of the tab),
  .tab_1..5 (selected: visible && anim % 3 == 1), .TabPageButtons.
  stash_pages.page_1..4 (selected: anim == 14); global tab = page*5 + tab =
  stash row / 10. Item sizes: items_gbid.tsv width/height columns.
- **World -> screen**: no camera read needed - D3's camera is fixed, TurboHUD
  2.6.10 IWindow.WorldToScreenCoordinate uses constants relative to the
  player (see WorldToScreen in Snapshot.h); agrees with the minimap axes.
  Augment: attribute 432 CubeEnchantedGemRank (live: 125 on helm/belt/rings).
  Bonus drops by item type: GeneralUtility, DemonicKey, UpgradeableJewel,
  CraftingReagent "Key of ...".
- **Item display names**: analysis/items_gbid.tsv (5835 rows: gbid, sno,
  type, code, English name) extracted from Turbo.SNO resources; GBID at
  ACD+0xB4 resolved 384/384 items, table SNO == ACD SNO for all.
  - Found offset-free by signature (id low16 == slot, -1 @+0x90, consecutive
    slot at +0x4F8). Base 0x1E699133D80 in this session, 252 live actors.
  - Validated: player Demonhunter_Female, rift boss X1_LR_Boss_sniperAngel,
    pylon x1_LR_Shrine_Infinite_Casting all at the right spots.
  - Labels: analysis/sno_actors.tsv (19,176 SNO -> name/kind, from
    Turbo.SNO resources; kinds Monster/Gizmo/Item/Player/ServerProp/...).
- (Earlier conclusion, now suspect because of the capture bug:)
- **Does NOT carry over directly to our client**: in cap_town the uint at
  addr-8 of pointed-to heap objects is NOT (size<<1)|1 (3.4% vs 5.8% random
  baseline); no consistent header at -4..-32 either. Current client changed
  allocator/header encoding. Size-signature idea still valid if we can get
  block sizes another way (e.g. find the new allocator's metadata).

Note: keep decompiled sources in %TEMP% (working copy); facts extracted into
D3Hud are ours (offsets/layouts), no code copying.

## Scenes (map prediction)

- Record stride 1976: +0 id (low16 = slot), +12 world id, +236 scene SNO,
  +256/+260 x0/y0, +376/+380 x1/y1. Nav cells (from the game data, see
  `tools/extract_scene_cells.py` -> `scene_cells.bin`) are scene-relative.
- Town: many 240x240 scenes in one block -> base found by >= 2 votes.
- Rift level (world 774D001A): a single 320x320 scene (SNO 448403) was the
  only record in memory, so discovery also keeps the block of a lone record
  that contains the player (noise excluded: id 0 / 0xFF000000, world 0).
- Coverage: the reader drops every record whose scene SNO is not in `scene_cells.bin`, so a game version with new tiles
  shows up as "scene table: 0 block base(s)" and no prediction (`--scenes` then lists only noise). TurboHUD 2.6.10 data
  stops at SNO 483080 (3279 scenes); the rift tileset of the current game (487xxx) came from the newer data folder of
  a TurboHUD LightningMOD build (3444 scenes, a strict superset: no old scene changed). Regenerate with
  `tools/extract_scene_cells.py <newer data dir> analysis/scene_cells.bin` when a rift or zone stops predicting.
- The nav cells are in the game's memory too, so a scene the table lacks is read from the game (`NavAssetScan`).
  Measured live in a rift (`--scenes`, nothing from the table used): a loaded scene ASSET (one per scene SNO, shared by
  every instance of that scene) keeps `+0 u32 scene SNO`, `+384 u32 cell count`, `+392 u64 pointer to the cells`,
  `+404 u32 byte size (= count * 32)`. A cell is 32 bytes: `f32 minX, minY, minZ, maxX, maxY, maxZ`, `u16 flags` (bit 0 =
  walkable, as in the TurboHUD file), `u16 neighbour count`, `u32 first neighbour`. All coordinates and sizes are
  multiples of 2.5 (scene-relative). The walkable cells equalled `scene_cells.bin` for 682 of 682 scenes found (the SNO
  at -392 from the pointer held for 379 of 379 uniquely identifiable arrays); one scene (1885) differs. The scene
  RECORD (stride 1976) holds no pointer to it: the table is keyed by SNO. Scene names (hence the entrance/exit flags) are
  not in memory, so learned scenes have flags 0. The reader writes what it learns to `scene_cells_learned.bin` next to
  the exes; the overlay merges that file when it changes. `--scenes` ends with a comparison of the game's cells against
  `scene_cells.bin` (with an empty table, so it is a real test of the extraction).
- `D3Hud.Reader --attach "Diablo III64.exe" --scenes` lists every
  self-consistent record with its implied block base.

## Gizmos (pylons / shrines)

- Attributes (2.6.10 index + 5): Gizmo_State 464, Gizmo_Has_Been_Operated
  475, read from the gizmo's ACD attribute group. Unverified live; the F10
  dump's `gizmo` column shows both values.

## Rift helpers (how TurboHUD does them)

- Possible pylon spawns: actors with SNO 428690 MarkerLocation_TieredRiftPylon
  (ServerProp, in the normal actor list); TurboHUD's MarkerPlugin draws them as
  "pylon?" in greater rifts only. D3Hud: ActorKind::PylonSpawn.
- Entrance / exit areas: rift levels are built from dungeon tilesets whose
  scene names carry the role: "*_entrance_01" (arrival tile), "*_exit_01" and
  the rift-only "*_dungeonstone_exit_01" (next-level portal). scene_cells.bin
  v2 stores this as a per-scene flag (328 entrance, 411 exit scenes).
- TurboHUD's SceneHintPlugin is something else: a hand-made list of 31 scene
  SNOs -> campaign dungeon names ("Cave of the Betrayer"), drawn at the scene
  centre when the scene has no portal.

## Rift progress (UI geometry, measured live in a greater rift)

Under `Root.NormalLayer.eventtext_bkgrnd.eventtext_region.stackpanel.rift_wrapper.` the containers
`greater_rift_container` and `challenge_rift_container` each hold `rift_progress_bar` (rect 1505..1827,
576..608 UI units, visible while the rift runs) and `rift_progress_marker`. The marker control
slides along the bar: its left edge (rect x0, +0x498) goes from the bar left edge (0%) to the bar right
edge (100%), monotonically, ~115 updates over 75 s. progress = (marker.x0 - bar.x0) / (bar.x1 - bar.x0).
Found with `D3Hud.Reader --ui-watch rift_progress`. Only the greater-rift container was seen moving;
the other container is read the same way but is untested.

## Greater rift timer (UI geometry, measured live)

Same containers as the rift progress: `greater_rift_container.rift_timer_progress_bar` (rect 1505..1827,
553..585) and `rift_timer_marker`. The marker slides along the bar at 0.358 UI units/s (25 units in 70 s),
i.e. a 322 unit bar in ~900 s = the 15 minute limit. elapsed = (marker.x0 - bar.x0) / (bar.x1 - bar.x0) * 900 s.
Before the rift UI is laid out and after it ends the marker rect holds garbage (x0 ~ 454060, later 4470..156000),
so values outside the bar (+-3%) are rejected. Found with `--ui-watch rift_timer`.

## Rift progress, second finding: the bar control holds it as a float

The `rift_progress_bar` control stores the progress as a 0..1 float at +0xA60 (duplicated at +0xA64).
Normal rift (`rift_wrapper.rift_container.rift_progress_bar`): 0.0 -> 0.91 over 115 updates, monotonic.
Greater rift (`greater_rift_container.rift_progress_bar`): equals the marker-derived progress within 0.002
at every sample; resets to 0.0 when the rift ends. The normal rift container has no marker control.
The reader reads +0xA60 for whichever bar is visible and, for greater rifts, takes the larger of it and
the marker position (the float drops to 0 at the end while the marker stays at 100%).

## The game minimap control

`Root.NormalLayer.minimap_dialog_backgroundScreen.minimap_dialog_pve.minimap_pve_arrow_region` is the
square the minimap icons are placed in: (1515,80)-(1815,380) UI units, i.e. centre (1665,230) and radius 150.
That equals the hand-calibrated overlay placement (0.19 H from the top, ~0.168 H from the right on 16:9,
radius ~0.125 H), so the overlay follows this control instead of using calibrated offsets.

## Buffs, cooldowns and timers (how TurboHUD does it; confirmed live 2026-10-31 with `--player-attrs`)

All of it is attributes of the **player's** ACD attribute group, the same `idx | mod<<12` map as items/monsters
(AttribTable.h), where the modifier is the **power SNO** (a pylon, a passive, a skill, an item power).
Indices are the 2.6.10 ones from `attributes.tsv` +5 from ~380 (check each one live before trusting it).

- **Buff running**: for power P the attributes `Buff_Icon_Start_Tick<N>` and `Buff_Icon_End_Tick<N>` (N = 0..31, the
  buff's icon slot; 589+N and 621+N in 2.6.10, so shifted) exist with modifier P. Value = game tick.
  `Buff_Icon_Count<N>` = stack count.
  time left = (End_Tick<N>[P] - game tick) / 60;  elapsed = (game tick - Start_Tick<N>[P]) / 60.
  An attribute that is absent or has End <= now means the buff is gone. TurboHUD's pylon timers and
  its cheat death *buff* (the "ready/active" icon) are this.
- **Skill / passive cooldown**: `Power_Cooldown` (357) = tick at which it is ready again, `Power_Cooldown_Start` (358) =
  tick it started, both with modifier = the power SNO; only meaningful when > 0. Remaining = (Power_Cooldown - tick)/60,
  total = (Power_Cooldown - Power_Cooldown_Start)/60. Cheat death is a passive on a cooldown, so it is this pair
  (powers: Generic_ScoundrelCheatDeathPassive 485531, Generic_TemplarCheatDeathPassive 485532,
  Generic_EnchantressCheatDeathPassive 485530, Generic_EnchantressCheatDeath 484963; follower versions).
  Also `Skill_Charges` (modifier = power) for charge based skills, `Reincarnation_Buff` (523).
- **Game tick** ("CurrentGameTick", 60 per second of game time): a single int in the game state, not an attribute.
  Not located by us yet. a probe that snapshots the game's private memory twice a few seconds apart and keeps the int32 values that advanced by 60 per second finds ~200 such counters in a live game, clustered in a few families (one
  family had >25 identical copies). To pick the real one: read `Power_Cooldown_Start` / `Buff_Icon_Start_Tick` right
  after using a skill or clicking a pylon; that value equals the tick at that moment.
- **What is needed in the reader**: (1) the player's ACD id -> `attribGroup` (should work like monsters: the player
  actor has an ACD), (2) an enumerate-all-entries call on the group (AttribTable only has Get by exact key), or Get
  with modifier for a watch list of power SNOs, (3) the game tick, (4) publish a small `BuffSnapshot[]`
  (power sno, start, end, count) + cooldowns in WorldSnapshot (ABI bump). Names/icons for the power SNOs come from
  the Turbo.SNO power table, like `sno_actors.tsv` does for actors.

**Verified live (`D3Hud.Reader.exe --attach "Diablo III64.exe" --player-attrs --seconds N`)**

- The player's ACD +0x130 group exists, but its **inline map is empty**. The hero's attributes (1071 entries) are in a
  second map the group points to at **group +0x10**: same layout as the inline one (u32 mask at +0, u64 pointer to the
  buckets at +0x10; live: mask 0x1FF, buckets at map+0x1C). `AttribTable::Enumerate` walks both. `Get` only reads
  the inline map, so a hero attribute needs the external one too (monsters/items did not).
- **Indices in this client** (2.6.10 + 5 already below 357): `Power_Cooldown` **362** (finish tick), `Power_Cooldown_Start`
  **363**, `Buff_Icon_Start_Tick<N>` **594+N**, `Buff_Icon_End_Tick<N>` **626+N**, `Buff_Icon_Count<N>` **767+N**
  (N = 0..31, modifier = power SNO). Idle values are sentinels: cooldown finish 0xFFFFFFFF and start 0x7FFFFFFF
  (not on cooldown), buff ticks 0. A running buff e.g. SNO 485530 (Enchantress cheat death passive) had
  Start 45298 / End 45388 in slot 3, i.e. 90 ticks (1.5 s) and the start was refreshed every 30 ticks.
- **Game tick**: the values of fresh start ticks (~47,200 at that moment, 60/s) are the tick. Memory scanning
  found only per-object copies (two smooth counters, both inside heap records, no stable address). Until the
  global is found, "now" can be estimated as: the newest changed Start_Tick/Power_Cooldown_Start seen by the
  reader, advanced with the wall clock at 60 ticks/s (error < one poll interval).

**Cheat death cooldown, seen live (a 90 s `--player-attrs` log)**

- The Enchantress follower's cheat death passive (SNO 485530) holds a **buff slot of its own for the cooldown**:
  slot 1 had Start 55268 / End 62468 / Count 1, i.e. **7200 ticks = 120 s**. Slot 3 of the same SNO is a separate
  short buff that is re-armed every 60 ticks (start/end both advance; it is the "passive is on" refresh, not the cooldown).
  Other passives/ring powers refresh the same way every 30 or 60 ticks (485107 combined shield, 485108, the unique ring passives).
- At 69.5 s into the log the cooldown slot went to 0 in Start, End and Count (and idx 871 1 -> 0): the buff
  expires by being zeroed, not by the entry disappearing. The tick at that moment was ~62468 = its End tick, and
  tick(t) = 58314 + 60*(t - 0.27) matched to within ~8 ticks over 69 s, so the wall-clock estimate of the tick
  (anchored on a freshly refreshed Start tick) is good enough for timers.
- Reading a timer therefore = find the slots N where `Buff_Icon_Count<N>[P] > 0` and `End_Tick<N>[P] > now`, and use the
  slot whose duration (End - Start) is the interesting one; a power can occupy several slots at once.
- Generic_BanterCooldown (134334) shows a stack count falling 3 -> 1 (slot 0): not every "buff" is a visible status.
- Not captured in that log: a pylon click and the `Power_Cooldown` (362/363) pair, which stayed at their sentinels
  (skills with real cooldowns were not used).

**Pylon and skill cooldown, seen live (pylon.log, 90 s)**

- **Pylon duration**: Channeling pylon = power 266258 `Generic_PagesBuffInfiniteCasting`, slot 0: Start 74518, End 78118
  = **3600 ticks = 60 s**. It was zeroed (Start, End, Count, idx 865) at exactly the tick the End tick named
  (log second 48.7 -> tick ~78118). So a pylon's remaining time is the same buff-slot arithmetic as cheat death.
- **Skill / item cooldown**: `Power_Cooldown` 362 (finish) and `Power_Cooldown_Start` 363 with modifier = power SNO;
  health potion = power 30211 `Generic_DrinkHealthPotion`: Start 75520, finish 77320 = **1800 ticks = 30 s**; both go back to
  the sentinels (0xFFFFFFFF / 0x7FFFFFFF) when the cooldown ends (seen twice, to the tick). Each potion also started a
  10 minute buff (36000 ticks) under 30479 `Generic_ShrineDesecratedFrenzied` / 260348 `..DesecratedHoarder`
  (not understood; probably a season/shrine effect that rides on the potion).
- **Tick rate check**: ticks 75520 (log 5.53 s) and 78241 (log 50.84 s): 2721 ticks / 45.31 s = 60.05 per second.
- Monster affix casts on the player are buffs too (MonsterAffixMolten 90314, VortexCast 120305, DesecratorCast, FrozenCast,
  FastMummyDiseaseCloud) with short durations (18..280 ticks), so a plugin must filter by power SNO.
- Slot layout recap (all modifier = power SNO): Start 594+N, End 626+N, Count 767+N (N = 0..31), the
  Power_Buff_<N>_Visual_Effect_None flag at 865+6*N (1 while active; seen 865, 871, 895 for slots 0, 1, 5).

**In the product (2026-10-31)**: the reader enumerates the player's attribute map at ~10 Hz (`AttribTable::Enumerate`),
`ExtractEffects` (src/core/Effects.cpp) turns it into `WorldSnapshot::effects` and `GameClock` estimates `gameTick` from the
start ticks that just changed. Plugins get it as `d3hud.effects()`. Names: analysis/sno_powers.tsv (2788 powers TurboHUD
names; the rest show as "Power <sno>"). Live check: 14 effects, tick advancing 300 per 5 s, no change in publish rate.

**Convention of Elements (ring), seen live on a Demon Hunter (2026-10-31)**: power 430674 (`IBuff ConventionOfElements` in
TurboHUD). The active element is a buff of 240 ticks (4 s) in the icon slot of that element, and the next one starts on the
tick the last ends: slots 3 -> 5 -> 6 -> 2 -> 3 ... for 70 s. A second slot (8) holds a 960 tick (16 s) span that restarts
with every lap. The order differs between hero classes (the slot is the element, the order is not fixed), so the plugin
learns it from the transitions. Slot = element, the seven in alphabetical order: 1 Arcane, 2 Cold, 3 Fire, 4 Holy,
5 Lightning, 6 Physical, 7 Poison (the plugin's slot is TurboHUD's IconIndex 1..7). Evidence: TurboHUD's ConventionOfElements
plugin lists the slots each hero class uses, and they are the classes' elements: Wizard 1 2 3 5 (Arcane, Cold, Fire,
Lightning), Witch Doctor 2 3 6 7 (Cold, Fire, Physical, Poison), Crusader 2 3 4 5 6, Monk 3 4 5 6, Necromancer 2 6 7,
Barbarian and Demon Hunter 2 3 5 6; the Demon Hunter lap seen live was Fire, Lightning, Physical, Cold.

**Ground circles (Oculus Ring, Altar of Rites), seen live 2026-10-31 with `Reader --nearby`**: they are not buffs on the
player but `ClientEffect` actors (the minimap drops that SNO kind), named `p2_itemPassive_unique_ring_017_dome` (the Oculus Ring,
`Unique_Ring_017`) and the colour variants `..._dome_blue` (483599) and `..._dome_teal` (483618), which the Altar of Rites
makes when a potion is drunk (potion, kill, Oculus, potion gave blue, plain, teal). SNO table also has `_dome_purple` (483612), which is the altar's damage effect (user), and
`p75_..._dome_purple_red` (488528), which is the altar's damage circle (+50%; confirmed by the user 2026-11-01, who also found blue = resource cost -50% and teal = cooldowns faster; plain `_dome_purple` has no known meaning). Each circle existed for exactly 7.4 s, was first seen 13 to 27 units from
the player, and the actor holds a centre only: the radius is not in it (the plugin has it as an option; measure by standing
at the edge). `ClassifyActor` keeps them as `ActorKind::GroundEffect`; the same probe finds monster ground effects the same way.

**Monster ground effects (2026-10-31)**: a `--nearby` run with no elite fight caught none, so the list comes from TurboHUD's own
plugins (`plugins/Default/Monsters/EliteMonsterSkillPlugin.cs`): one actor SNO per area with a fixed radius (molten 13,
desecrator 8, plagued 12, arcane 6, frozen ball 15.8, frozen pulse 14, thunderstorm 16, Ghom's gas 20) and a 2 to 3 s countdown on the
molten blast, frozen ball and arcane spawn. `SnoTable.cpp` (`IsMonsterGroundEffect`) keeps those 13 names and `plugins/groundeffects`
holds the radii. TurboHUD finds the Oculus differently: a `Generic_Proxy` monster whose attribute `Power_Buff_1_Visual_Effect_None`
for the Oculus Ring power is 1, radius 10, counted down from 7 (we measured 7.4 s on the dome effect, and the user measured about 9.5).
Not checked in game yet: that these 13 actors really show up near the player and that the radii fit.

**Corpses a Necromancer can use (seen live 2026-12-24 with `--nearby` and `--nearby-attrs Necro_Corpse`)**: not the dead monsters
but an actor of their own, `Gizmo` `P6_Necro_Corpse_Flesh` (454066), one per corpse. While the user was using corpses the actors
simply went from the list: no spent state or charge count was seen on one that stayed, so an actor in the list is a corpse that can be
used. Attributes: 1461 holds 488566..488632, one value per kind of monster, probably `Necromancer_Corpse_Source_Monster_SNO`
(tsv 1455, so + 6 here; not confirmed: the ids are not in the actor table, they may be Monster SNOs);
no owner attribute was there in a solo game, so whether another player's corpses can be told apart is not known. The
actor's state is 5 near the player; far away (from about 60 units) it was 4, 1 or 0, with the attributes unchanged.

**Height (seen live 2026-12-25 with `--actors`)**: the vertical axis of an actor's position is on the ground for the player as for
what lies there: the player at 207.48, monsters 207.48, corpses 207.38, all on level ground (worn items and effects sit higher).
So actor minus player is the `dz` the screen projection wants. Published as `ActorSnapshot::height` / `WorldSnapshot::playerHeight`.

## Gold, blood shards and crafting materials (the wallet; found live 2026-10-31)

Not attributes of the player and not item records (`--stacks` lists every placed item: gems in the backpack carry their stack in
attribute `ItemStackQuantityLo`/`Hi`, live indices 401/400 = the tsv's 396/395 + 5, but the materials are not among them). The numbers
of the game's material panel sit together in one table, found by searching the heap for the panel's numbers with `--find-values`
(`7338,9174,6797,11404,494,195` found exactly one place):

- 22 records of 24 bytes, record k = currency id k (0..21): `+0x00 u64 id, +0x08 u64 amount, +0x10 u64 0`. (Read as "amount first,
  ids from 1" until 2026-12-23, 8 bytes too late: that is why the last id seemed not to be filled.)
- id 0 gold (3,219,835,433 = 0xBFEACA29, above 2^31), 1 blood shards, 2 not used here, 3..12 Reusable Parts, Arcane Dust,
  Veiled Crystal, Death's Breath, Forgotten Soul, Khanduran Rune, Caldeum Nightshade, Arreat War Tapestry, Corrupted Angel Flesh,
  Westmarch Holy Water (the panel's order, all matched the screenshot). The user's Hellfire materials read 0, 1, 1, 1 (Leoric's
  Regret, Vial, Idol, Heart), and ids 13..15 hold 1, 16..19 hold 0: so 13..15 are taken as Vial, Idol, Heart (all 1: their order
  is a guess) and 16 as Leoric's Regret (a guess); 17..19 are unknown. 20 Greater Rift Keystones (54, as in the game),
  21 Primordial Ashes (195).
- The game keeps one such table per player slot, eight evenly spaced (0xE7F0 apart); only ours holds numbers. `WalletTable` keeps all
  hits and uses the first table that holds anything. A new character (seen live 2026-12-23, level 1) has eight empty tables: all zero
  is then the right answer.
- Found by shape (`LooksLikeWallet`): all 22 ids in their place, every third word zero, every amount but gold within 32 bits. Checking
  only the first twelve records is not enough: the game also has a list of 20 heap addresses in 24-byte records that are numbered the
  same way. With the new character it was the only "table" that held something, and every material read 4294967295 (an address
  cut to 32 bits). One heap pass in a background thread, repeated (at most every 8 s) when a read fails the shape check. Published as
  `WorldSnapshot::wallet`
  (snapshot version 14) and to plugins as `d3hud.wallet()` (API 6). Probes: `--wallet`, `--stacks`, `--find-values a,b,c`.

## Player stats and skills (the player's attribute map; measured live 2026-11-01, Demon Hunter level 70)

`--player-attrs` dumps the whole map (about 1000 entries). Indices are the 2.6.10 list in `attributes.tsv` up to about 350 and +5
from there (the cooldown attribute is 357 + 5 = 362; below 115 the list matches). Everything the reader publishes in
`PlayerSnapshot` (core/PlayerStats.h) is one of these:

| Index | Name | Modifier | Value |
|---|---|---|---|
| 14..17 | Strength/Dexterity/Intelligence/Vitality_Total | - | float |
| 38 | Armor_Total | - | float |
| 41/42, 43/44 | Experience_Next_Hi/Lo, Alt_Experience_Next_Hi/Lo | - | u32 halves of the experience still **missing** for the next level / paragon level (the current experience is not stored: it is the difference) |
| 56, 65 | Gold_Find_Total, Magic_Find_Total | - | float, percent |
| 57, 59 | Level, Alt_Level | - | int (Alt_Level = paragon level, read 1280) |
| 95, 96 | Resistance_Total (per type), Resistance_All | damage type 1..6 / - | float |
| 100, 102 | Skill, Skill_Total | power SNO | nonzero = the power is equipped (Skill_Total also lists the `Generic_*` powers every hero has: use item, punch, potion, stone of recall...) |
| 115, 124, 133 | Hitpoints_Cur, Hitpoints_Max_Total, Hitpoints_Regen_Per_Second_Total | - | float |
| 148/149 | Resource_Type_Primary/Secondary | - | the resource id (Demon Hunter 5 Hatred / 6 Discipline) |
| 150, 153, 160 | Resource_Cur, Resource_Max_Total, Resource_Regen_Total | resource id | float |
| 167..169 | Highest_Solo_Rift_Level, Highest_Unlocked_Rift_Level, Last_Rift_Started_Level | - | int (135 / 136 / 119) |
| 185, 201, 211 | Movement_Scalar_Total, Attacks_Per_Second_Total, Power_Cooldown_Reduction_Percent_All_Capped | - | float (1.65, 2.04, 0.32) |
| 362/363 | Power_Cooldown / _Start | power SNO | finish / start tick; idle `0xFFFFFFFF` / `0x7FFFFFFF` (also exists for skills that are not on cooldown) |
| 695..699 | Rune_A..Rune_E | power SNO | 1 for the rune the skill uses; no entry for no rune |
| 1074 | Trait | power SNO | 1 = passive skill on (item powers use it too, so combine with Skill_Total) |
| 1315 | Paragon_Bonus_Points_Available | - | int |

Skills = the powers with Skill_Total nonzero that are not `Generic_*`. Live: 6 actives (Bolas D, Smoke Screen D, Shadow Power B,
Impale A, Strafe D, Vengeance B) and 4 passives (Cull the Weak, Thrill of the Hunt, Numbing Traps, Ambush). **Not found:** the
action bar slot of a skill (no attribute for it; the bar's UI controls show icons only), the difficulty / torment level (not in
the player's map; probably in the game or world object), crit chance (no plain attribute in the map: it is derived).

Reader health (`ReaderHealth`): a state per source, set each snapshot from what the reader already knows (block counts, whether
lookups resolve). Derived, not measured in the game.

## English names (where the game keeps them; found live 2026-11-01)

**SNO name table.** The game keeps a table of the assets it has loaded as 24-byte records `{u64 name pointer, u32 sno, u32 group,
u64 asset}`; the names are pooled NUL-separated strings (`P2_ItemPassive_Unique_Ring_016`). Group 27 is the powers (1941 loaded),
42 other assets, 41 conversations, 38 animations. Only loaded assets have a record, so some powers on the character (318801,
246515, 318820, 428348, 444522 on the Demon Hunter that was measured) have no name in memory. `analysis/sno_powers.tsv` has the
360 names this added.

**English text.** The StringLists are pooled strings too: a key, then its text, separated only by NUL bytes (`DemonHunter_SmokeScreen_name`
-> `Smoke Screen`; `<power>_desc` is the tooltip; an item power's own key holds its description, e.g.
`P66_ItemPassive_Unique_Ring_931` -> "While not taking damage, damage dealt is increased by up to 100% and damage taken is
increased by up to 50%."). `tools/extract_game_strings.py` reads all of them out of the running process (76,800 key/text
pairs) and `tools/build_power_names.py` puts the English name of each power into the third column of `sno_powers.tsv` (317 powers: skills
and passives via `<name>_name`; item powers have no name of their own, an item is linked to its power by game data). The overlay's
`d3hud.effects()` names use it; the rest are made readable from the internal name.

**Permanent powers.** Powers with no timer (passive skills, legendary item and gem powers, set bonuses) are buffs with a stack count
and no end tick. `PassiveSnapshot` / `d3hud.passives()` publish them (75 on the measured character). Squirt's Necklace is power 483552
(`P66_ItemPassive_Unique_Ring_931`): present only while the necklace is worn, 10 stacks in icon slot 5, description above.

**One list for all names.** `tools/build_names_en.py` writes `analysis/names_en.tsv` (internal name -> English, about 9,950 names:
items from `items_gbid.tsv`, powers, and actors looked up as `<name>_name` or `<name>` in the game's text, accepted only when the
text looks like a name). About 70% of the monsters get one (`ZombieSkinny_A` -> "Risen"); the others, and anything else without
text in the game, stay on their internal name. The pooled strings also hold unrelated pairs, so a few actors can get a wrong
name; the filter (capital letter, 3 to 48 characters, no underscore, no "test") keeps most of that out. The host
(`DisplayNames`, `d3h_actor.display_name`, Lua `actor.display_name`) uses it for the plugins; `name` stays the internal name to
match on.

**Rare names (found live 2026-11-01).** A rare's name ("Kauza, Torturer of Souls") is not its monster type's text: the game
generates it from two strings and keeps their GBIDs in the monster's ACD record, the prefix at `+0x1DC` and the suffix at `+0x1E0`.
The GBID is the same hash as for items (`h = h * 33 + lower(c)` over the key): `RareGenericPrefix068` = "Kauza",
`RareGenericSuffix043` = ", Torturer of Souls" (the suffix text carries its own separator). `--affixes` found them by hashing every
`RareGeneric*` key and looking for the values in a rare's dumped record. `ActorSnapshot::rarePrefix/rareSuffix` carry them,
`analysis/rare_names.tsv` (139 parts) maps them to text, `d3hud.actors()` gives `display_name` and `type_name`. Champions have no such name.

## Recording elites (`--elites-log`)

`D3Hud.Reader.exe --attach "Diablo III64.exe" --elites-log --seconds 300` (also `--radius R`, default 60 world units;
`--interval S`, default 1; `--elites-all` for every monster) writes `dumps/elites_<time>.tsv`: per second and per monster
whose ACD quality is not normal (champions, rares, minions, bosses): slot, acd id, SNO, name, quality, dead flag, position,
the attribute group id, hp and max hp, **every attribute** (`index[:modifier]=hex`; names in `attributes.tsv`), and the
raw ACD and actor records as hex (`=` when unchanged since that monster's previous row). Purpose: find what separates a
copy (Illusionist clone, Mirror Image) from the real monster. Candidates to check first: `Summoned_By_ACDID` (526),
`Spawned_by_ACDID` (525), `Summoner_ID` (527), `Champion_Clone_Next_Tick` (566), the quality value (3 = minion), and
fields of the ACD record that hold another acd id. Findings go below.

### Illusions and other copies (measured 2026-11-03)

Recording of a champion/rare pack with the Illusionist affix (Borgoz, `SoulRipper_B`, 5 originals + 4 waves of 4 copies):
- The copies have **`Power_Buff_0_Visual_Effect_E` (865) with modifier 264185** (`Generic_MonsterAffixIllusionistCast`)
  and `Weapons_Sheathed` (531) with a changing value. All 22 copies had them, no other monster in the recording.
- The originals have the affix buff itself (865 : 71108 `Generic_MonsterAffixIllusionist`) and `Champion_Clone_Next_Tick` (566);
  the copies have neither.
- A copy has about 4-5% of the original's life (3.5e14 against 7.96e15) and is never at full life when first seen; its
  ACD quality is the same as the original's (rare 2, minion 3), so quality does not tell them apart.
- `Spawned_by_ACDID` (525), `Summoned_By_ACDID` (526), `Summoner_ID` (527): never present on any monster.
- Copies vanish with whatever life they had left (several at once when their originals die): a life drop that is no damage.

The reader sets `kActorFlagIllusion` (32) from that marker (once per ACD id, `IsIllusion` in `src/reader/main.cpp`), and for
actors with `_Clone` in their SNO name (`TerrorDemon_Clone_A`, a guardian's clones, not measured yet). The damage meter ignores
flagged actors and logs any single-snapshot loss of more than a quarter of an elite's life ("big step" / "big kill").

## Armory loadouts (which items are in a set; found live 2026-11-04)

- **Not an item attribute.** `Item_Was_Touched_By_Armory` (tsv 1465) is not it: across the 12 worn items the attributes
  1455..1480 are empty, and updating the loadout changed nothing. (1066 = the tsv's `Set_Item_Count` 1061 + 5 is the set-bonus
  marker, which is a different thing.)
- **Not plain ids either at first sight.** Scanning for ACD ids or item-type ids (gbid) of the worn items finds only the static
  item database (hundreds of copies of every gbid). The loadouts refer to the item's **AnnId, ACD record +0x88** - a different field
  from the ACD id at +0 (TurboHUD: `IPlayerArmorySet.ItemAnnIds`, `ContainsItem(IItem)`; it reads them from the player data block).
- **Layout (this client)**: a loadout is a table of **14 entries, 0x30 bytes apart**, the first dword of each entry the AnnId
  (0xFFFFFFFF = empty): head, torso, off hand, main hand, hands, waist, feet, shoulders, legs, bracers, ring, ring, amulet,
  potion. Sets follow each other **0x318** bytes apart. The game keeps at least two copies of the sets in the heap (one
  with a different set count), so the reader merges all tables it finds. Items in a loadout can be anywhere (stash, backpack, worn).
- **How the reader finds them** (`src/reader/ArmoryTable.h`, rules in `src/core/Armory.h`): a background pass over private
  memory looks for runs where >= 5 entries are AnnIds of items the reader knows (every placed ACD item) and at least three
  neighbouring entries are known. The second rule was needed because a gem list holds our gems at every second entry. The table
  addresses are kept; each inventory refresh (1 s) re-reads them and checks the shape, a failed check rescans (at most every 60 s).
- `--armory-scan` prints every table the reader accepts, entry by entry with the item each AnnId resolves to.
- Limits: items added to a loadout after the pass only show once the loadout tables are re-read (the addresses stay, so at the
  next refresh); a character with no loadouts costs one pass per minute. It is display only - nothing in the salvage rules
  trusts it.

## Socketed gems and Kanai's Cube (research, 2026-11-04; `--cube-scan`)

- **Gems in sockets**: an item ACD record with location code **20** (`InSocket`) is a gem sitting in a piece of gear. The field that
  names the **parent item is at record +0x120** (its ACD id; all 27 gems of the test character resolved to a real item).
  TurboHUD reads +0x150 for this in its client; that is not the field in this one. `AcdItemRecord::parentAcd`.
- **The same field names the character** for everything it carries (seen live 2026-12-25): all 42 backpack, equipped and stash
  items had the player's ACD id there. The client should have no backpack or stash of other players, so the holder of those items
  is the local player (`InventoryOwner`). The record also names the
  world it is in at **+0x118** and the scene at **+0x11C** (seen live over two zone changes): the world id equals that of the
  scene records (+12) and is right at once, while for a moment the scenes of the old and the new world are both in memory.
  Before, the reader took the player actor nearest to the last position, which could change
  to another player close by. Not yet seen with a second player in the game.
- **Legendary gem rank**: attribute **1403** (the tsv's `Jewel_Rank` 1398 + 5) on the gem's own attribute group: 142 and 141 on two
  rings, 53 on an amulet. Ordinary gems have no such attribute. So "rank of the legendary gem in this item" = for each gem with
  parent == item, `Get(gem.attribGroup, 1403)`.
- **Horadric Cache labels** need no memory work: act, difficulty and torment come from the SNO name (`Code` contains `A3`, `Torment10`, ...).
- **"Already cubed" - found (2026-11-04)**: the list is in the heap as **512 dwords of item GBIDs** (not SNOs: the first scans
  looked for SNOs and found nothing), `0xFFFFFFFF` = empty slot, filled from slot 0 in the order of extraction, **followed by one
  dword with the number of items** (42 on the test character: 42 entries, then `0x2A`). TurboHUD keeps the same list at +38200 of
  its player data block. Checked live: the list held Squirt's Necklace and Bindings of the Lesser Gods (both worn by the test
  character) and 40 more classics; the user's screenshot of a cubed ancient sword's tooltip shows the filled "cubed" diamond (the tooltip draws a filled diamond in front of the legendary power
  of a cubed item, a plain one otherwise). Shape for discovery: a 512-dword window whose non-empty entries are legendary GBIDs
  (items_gbid.tsv: "unique" in the code in either case, or a set item; one entry in ten may be unknown to the table) and whose
  513th dword equals their number; the other windows of legendary GBIDs in memory (item databases) have other values mixed in. Just in front of it sits a second, shorter list (7 entries: the five Conqueror's pieces,
  The Butcher's Cleaver, Wirt's Leg; count 8) - not identified.
- **"Can be cubed"** is not in game memory: TurboHUD answers it from a list inside `Turbo.SNO.dll` (`GetKanaiItems`,
  `CanKanaiCube`), not from the process.
- **The four active cube powers - found (2026-11-04)**: four dwords of item GBIDs (0xFFFFFFFF = empty slot) **33124 bytes before the
  first entry of the list** (TurboHUD: +5080 and +38200 of its player data block, which would be 33120 - four bytes less than here).
  Order = TurboHUD's `CubeSnoItem1..4` = weapon, armor, jewelry, universal; checked by the item types of the test character's cube:
  In-geom (Sword), The Crudest Boots (Boots), Ring of Royal Grandeur (Ring), empty - all three are also in the extracted list.
  (A first reading at 33120 shifted the slots by one and looked like boots, ring, empty, empty: the types told them apart.)
  TurboHUD's block also holds the hero id (+45576), the hero name (+45584) and ten loadouts (+46856, 584 bytes each); these three
  were not checked in this client (the loadout tables the reader finds are 0x318 apart, so they are a different copy or layout).

## Kanai's Cube dialog: control paths (`--ui transmute|Kanais_Recipes_main`, 2026-11-13, cube closed)

The cube is two dialogs. UI units as in the other tables; the numbers are the closed layout, only the names matter here.
- `Root.NormalLayer.vendor_dialog_mainPage.transmute_dialog` (the cube itself; visible = open), under `.LayoutRoot`:
  `grid` (the 3 x 3-ish slot area the items go into), `transmute_button`, `recipe_button`, and the four power slots
  `Equipped{Weapon,Armor,Jewelry,Universal}Power_Control` / `Empty...Power_Control`.
- `Root.NormalLayer.Kanais_Recipes_main.LayoutRoot` (the recipe pages): `button_fill_currencies` (Fill), `PageControls.page_next`,
  `PageControls.page_previous`, `PageControls.page_number` (a text control), `statictext_title`, `button_exit`, and the
  recipe list under `Container.ScrollBox.Panel` (`recipe_title`, `IngredientList.Augment<N>.recipe_ingredients`).
- TurboHUD's own automation (LightningMOD "Kanai" plugins and s7o's TurboCube) drives exactly these with real mouse input:
  right-click the backpack item (moves it into the cube), click Fill, click Transmute, wait, then page_next + page_previous
  to reset the dialog (the result stays on screen until the page changes). Pages: 2 reforge legendary, 3 upgrade rare,
  7/8/9 convert materials. It stops on: toggle key, game not foreground, dialog hidden; an item still in the backpack after
  its transmute was rejected by the game (rare below the level limit) and is skipped.
- **Which page is shown (measured live 2026-11-13, `--ui-watch ...PageControls.page_number`)**: the text is not readable, but the
  control's **8 bytes at +0xAA0** change with the page and return to the same value on the same page: page 2 `A87E91F4EADB3E5F`,
  page 3 `148705FD23A68F7A`, page 4 `46256E26DCDA1439`, page 5 `DCF9A230 5001E1F4` (low dword first in the watch output:
  +0xAA0 `EADB3E5F` / `23A68F7A` / `DCDA1439` / `5001E1F4`). It is not a hash of the digit (the values do not follow the
  string hash), so the values of pages 7-9 are unknown: the overlay learns them (the user opens the page once and presses
  "learn"), and the runner only runs when the current value equals the learned one.
