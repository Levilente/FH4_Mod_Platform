# FH4 anchors: LiveryMod + LaunchControl (static, 2026-12-30)

Sources: fh4_image.bin (RVA=offset), decrypted gamedb (262 tables), decrypted UI XAML.
Routes are data/vtable/SQL/mediapc only; no code-byte patching.

## LiveryMod — SQL/data route looks sufficient

Decal/vinyl lists are database-driven, queried by the game itself:
- `0x50A5BA0` categories: `SELECT ID,name,vinyllocfield FROM Livery_Categories WHERE livtype=1 ORDER BY sortOrder`
- `0x50A5C00` vinyls: `SELECT Livery_VinylsDecals.ID,Path,Category,... FROM Livery_VinylsDecals LEFT JOIN ...`
- `0x50A5DA0` manufacturer decals: `SELECT Livery_Decals.ID,DisplayName,Filename AS Path,ID AS Category FROM Livery_Decals INNER JOIN ...`
- `0x52ECC30` / `0x52ECE08` decal ids/paths per MakeID via Livery_DecalsSortOrder
- `0x52ED038` / `0x52ED068` all vinyl/decal IDs; `0x550B740` / `0x550B780` id->path maps
- Paths: `game:\media\Livery\Vinyls\` 0x53630B8, `Decals\` 0x53630D8, `DecalsHiRes\` 0x53630F8

DB tables:
- Livery_Decals (578 rows): ID, Filename (`GAME:\Media\Livery\Decals\decalNNN.modelbin`), DisplayName (string key), AlphaSort. Max ID 10000.
- Livery_DecalsSortOrder (5984): ID, MakeID, Sequence, Livery_DecalID — manufacturer decal list per make.
- Livery_VinylsDecals (1442): ID, Category, Name, Path (`...Vinyls\A_01.modelbin`), SortOrder. Max ID 3840, 40 per category.
- Livery_Categories (46): ID, livtype (1 vinyl, 2 ?, 3 special id 1000), name key, vinyllocfield, sortOrder.
- List_LiveryMaterials (52), Livery_VinylNames (40), FixedLiveryCars (0).

Proposed port: platform add_sql inserts Livery_Decals rows (new IDs above stock, filename
pointing at mediapc decal modelbin generated from PNG like FH3 swatch tool) plus
Livery_DecalsSortOrder rows for every MakeID so they appear under manufacturer decals;
or Livery_VinylsDecals rows in a new/existing category. DisplayName plain text vs
string key unproven (literal XAML text works elsewhere). Saved-livery stability needs
stable filename->ID mapping + known-ids file like FH3. UI: A_LiveryVinylSelect.xaml
binds VinylItems/SelectedItem; A_LiveryModeSelect/Position/PaintSelect/LayerSelect exist.
Unknowns: mediapc merge for media\Livery paths, modelbin/swatchbin version acceptance,
ID range limits in save serialization, HiRes decal variant requirement, category livtype 2/3 meaning.

## LaunchControl — anchors partial

- Upgrade/tuning side is SQL (see upgrade bridge): buyable row via List_Upgrade* +
  tuning row via descriptor/settings; per-car RPM in settings.ini keyed by garage id.
- Physics/input strings in dump: Throttle (38 hits, first 0x4D76D30), Clutch (54, 0x4C03AC3),
  Handbrake (29, 0x4BFEB00), EngineRPM (0x552D498). No CurrentGear/Car::Update strings.
- FH3 mechanism (physics input step hook, throttle cut 10ms, clutch dump) needs FH4
  equivalents: player car object, RPM/speed/gear fields, throttle/clutch input fields.
  Not isolated statically yet; next step is xref analysis around EngineRPM/HUD speedo
  descriptors and input object vtables, then a logging probe mod (read-only) to confirm
  field offsets before any writes. Data writes to input fields are the intended route;
  vtable hook on physics step if a slot exists.
Unknowns: car object anchor, field offsets, physics step vtable, online gating signal.
