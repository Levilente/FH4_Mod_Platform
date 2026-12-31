# FH4 anchors: Sell Car in car-action popup (static, dump RVA=offset, base 0x7FF6D9950000)

Goal: SELL CAR row above REMOVE CAR FROM GARAGE, Yes/No confirmation,
price = 50% base + 30% upgrades. Data/vtable/descriptor writes only;
no game code-byte patching (Arxan). All RVAs below from
`~/workspace/fh4-dump/fh4_image.bin` (.pdata function bounds, RIP-relative
xrefs, direct-call scan) + `~/workspace/fh4-ui` XAML. Nothing runtime-proven yet.

## Popup construction (proven statically)

- Builder: `0x1BBF430(page /*rcx*/, record /*rdx*/)` — no direct callers
  (virtual/delegate entry). `record` is a DB-row object: column access via
  its vtable, `+0xA0 getInt(name)`, `+0xA8 getBool(name)`, `+0xB8 getString(name)`.
- It creates the options-list object via `0x1699600(&out)` (0x50-byte object,
  vtables `0x4EEA0F0/+0x28:0x4EEA170/+0x30:0x4EEA1D0/+0x38:0x4EEA1E8/+0x40:0x4EEA208`),
  then appends one item per option, in display order.
- Each item: alloc 0x58 (`0x3B2B1F0` allocator), ctor
  `0x1877460(item, optionId /*edx*/, &labelShared /*r8*/, enabled /*r9b=1*/)`.
  Item layout: `+0x00 vtable 0x4F7BA60`, `+0x48 int optionId`,
  `+0x50 label (shared string object)`.
- Label: localized string via `0x37D3A50(&out, "CarFlow" /*0x4EEAF88*/, keyHash /*r8d*/)`
  — keys are 32-bit hashes, not names; literal text must come from elsewhere
  (see Route). `0x1894C60()` = string-object factory used before item ctor.
- Append call: `listObj->vtable[+0x48](listObj, propId, item)` where
  `propId = *(int*)(*(void**)(listObj+0x48) + 0x28)` (descriptor-driven
  collection add; same shape as other AVUI property setters).
- Options added (order = display order; id = dispatch enum):
  | id | label keyHash | gate | identity |
  |----|---------------|------|----------|
  | 0 | 0xD603515E | garageId != currentCarId, `[page+0x198]!=0x42` | GET IN CAR (case 0 logs "Get In Car Selected") |
  | 1 | 0x9400EE30 | `[page+0x198]==0x42` | unknown (garage-slot variant of 0?) |
  | 6 / 7 | 0x12039F0C / 0x13A1A80D | `0x1891520(record)` isFavorite ? 7 : 6 | ADD TO / REMOVE FROM FAVORITES |
  | 5 | 0xD5CC85AD | always | unknown (VIEW CAR?) |
  | 3 | 0x90B654D5 | always | unknown (VIEW HISTORY?) |
  | 2 | 0x0F6F51B6 | `CanRemove 0x1BB77B0(record)` | REMOVE CAR FROM GARAGE |
  | 8 | 0x6EAC97E9 | `[page+0x198]==0x51` | auction-related |
  Title: keyHash 0x9D92CB27 ("CarFlow"), car name via `0x37D4910`, popup shown via
  `0x1C79CF0->0x1A1DD20(page, &title, &name, &listObj+0x30)`, then
  `0x1DE2440(popup, 6)` (help buttons) and selection callback registered with
  `0x1DE2350(popup, 2, &closure, 1)`.
- XAML side is generic: `A_PopupGridMenuOptions.xaml` binds `Title` +
  `Options` (GridListBox); `A_MessageBox.xaml` binds `Title`/`Message`/`Options`.
  No XAML change needed for an extra row.

## Selection dispatch / delegate handlers

- Selection closure (stack-built in builder, copied into popup by `0x1DE2350`):
  `{+0x00 vtable 0x5045C00, +0x08 page, +0x10 popup, +0x18 record}` —
  a std::function-style closure; invoke is vtable slot 2.
- Invoke `0x1BC3EB0(closure)`: gets selected item from popup
  (`0x1E30330([closure+0x10])`, type-check `0x188CFE0/0x3B41120`), reads
  `item+0x48` optionId, calls dispatch `0x1BBB950(page, optionId, record)`.
- Dispatch `0x1BBB950`: `garageId = record->getInt("Id")`, switch optionId 0..9
  (jump table `0x1BBC5C4`); id > 9 = no-op. Cases: 0 get-in-car
  (`0x1BBB9BF`), 1 `0x1BBBCC7`, 2 remove-confirm `0x1BBC097`, 3 `0x1BBC3D3`,
  4 `0x1BBC27C`, 5 `0x1BBC428`, 6/7 favorite `0x1BC2370(page,record,garageId,1/0)`,
  8 auction `0x1BBC192`, 9 view-car `0x1BBC57D` (`0x1C6E8D0(page, ModelId, 1, 0, 1)`).
  **Id 10+ is free** if intercepted before this dispatch.
- `CanRemove 0x1BB77B0(record)`: `getInt("Id") != currentCarId` AND
  `!getBool("IsBarnFind")` AND `!getBool("IsMidnightCar")` AND
  `!getBool("DoNotAllowRemovalFromGarage")` (string `0x5040370`).
  Current car id: `0x278D480(careerSingleton())`, singleton getter `0x1C60730()`.
  Sell must reuse this gate exactly (never sell current/barn/midnight/locked).

## Confirmation popup (Yes/No) mechanism

- Remove case `0x1BBC097`: title = CarFlow keyHash 0x476BDD57, message =
  CarFlow keyHash 0x0F6F51B6 (same as REMOVE label), then
  `popup = 0x1C79D00->0x1A1DDC0(page, &titleShared, &msgShared, 1)`
  (generic MessageBox with Yes/No options; `r9d=1` variant flag, other
  callers pass 0).
- Yes callback: closure `{vtable 0x5045CE0, +0x08 page, +0x10 record,
  +0x18 garageId}` registered via `0x1DE2350(popup, 0, &closure, 1)`
  (edx 0 = confirm/Yes slot; builder used edx 2 for option-selected).
  No callback = nothing registered (popup just closes).
- Closure vtable `0x5045CE0` slots: `[0]=0x1BC3630, [1]=0x1BC4B10,
  [2]=0x1BC41B0 invoke, [3]=0x1BC4EE0, [4]=0x1BC3B50, [5]=0x1BC4770`.
  Invoke thunk `0x1BC41B0: add rcx,8; jmp 0x1BB4EC0` — so the remove
  handler's `this` is closure+8.

## Remove-car path

- `0x1BB4EC0(this)` where `this = {+0x00 page, +0x08 record, +0x10 garageId}`.
  No direct callers, no lea xrefs — only reachable via the closure vtable above.
  1. `0x2799860(careerSingleton(), garageId)` — actual removal (below).
  2. Telemetry log "Popup Sell Car" (`0x50402B0`) via `0x2747E60` — note the
     vanilla remove already telemeters as sell; our sell will double-log unless
     we accept it (harmless, offline).
  3. Refresh: `idx = 0x1B8F970(page)`, `0x3AECB60([page+0x3E8], 0x1B8F9C0(page))`
     reload collection, `0x1BA3890(page, 1)`, tail-jmp
     `0x1BA09E0(page, max(idx-1,0))` reselect.
- Core `0x2799860(career, garageId)`: `0x278B230` (pre-remove hook/event) +
  `0x27987B0(career, garageId)` which SQL-deletes via CDatabase exec
  (vtable +0x48 on global `0x7F7CB80`): `DELETE FROM %s WHERE Id=%u;`
  (`0x52E5390`, garage table) and
  `DELETE FROM %sCareer_PurchasedParts WHERE GarageId=%u;` (`0x52E53B0`),
  after reading `Thumbnail, LiveryFileName` for file cleanup.
  **Reuse this whole path for sell** — do not SQL-delete ourselves.

## Price inputs (BaseCost / PartsValue)

- Record columns (garage query strings): `Garage.PartsValue + Data_Car.BaseCost
  AS CarValue` (`0x4FABF00` area) and a variant selecting `Garage.BaseCost`
  (`0x4FAEDD2` area). So `record->getInt("CarValue")` (vtable +0xA0, proven
  at `0x1B8DC1C` / sort key `0x1BA2887`) = base + parts.
  Whether the popup record also carries separate `BaseCost`/`PartsValue`
  columns is **unproven** — first probe must log
  `getInt("BaseCost")`, `getInt("PartsValue")`, `getInt("CarValue")`,
  `getInt("ModelId")` for a known car. If split columns are absent:
  PartsValue = CarValue − BaseCost, with BaseCost from `Data_Car` by ModelId
  (SQL route needs result readback, which platform add_sql lacks — prefer
  record columns; fallback: descriptor `CarCreditCost` string `0x4F78EE0`,
  xrefs `0x188E39C`/`0x1B7534C`, unexamined).
- PartsValue maintenance (for reference): `PartsValue=(SELECT
  COALESCE(SUM(PricePaid),0) FROM %sCareer_PurchasedParts WHERE GarageId=%u)`
  (`0x52D954E`) — upgrades at PricePaid, matching the 30% rule input.
- `SellValueScale` string `0x5508DE0`: config-registration only. In
  `0x30DCE50` (config schema builder) it registers float field
  `config+0x284` under group "CarValueScales" (`0x5508DC0`), siblings
  TradeValueScale `+0x280`, RestockingValueScale `+0x288`,
  RewardCarsValue `+0x28C` (int), RewardPartValue `+0x290` (int).
  No reader of +0x284 isolated; vanilla FH4 has no garage sell, so the scale
  is likely dead/auction-only. **Do not use it** — price rule is ours:
  `price = floor(0.50*BaseCost + 0.30*PartsValue)`.

## Credit grant

- Getter: `0x2733F40(obj)`; setter (absolute, clamped 999,999,999):
  `0x274A220(obj, newTotal, &reasonStdString)`. Setter writes the obfuscated
  profile key, updates `Main/TotalCredits`, fires `CreditsChanged`
  (`0x7E59BC0`). `obj` = profile/career sub-object: `0x1C606B0()` singleton,
  or `[career+0x18]` at call sites.
- Proven grant pattern (`0x272CBC6`): `274A220(obj, 2733F40(obj)+amount, &reason)`.
  Deduct wrapper `0x2798FB0(career, amount, reason)` does the inverse with
  balance check. Reason is a plain std::string (e.g. "DrivatarBonus" nearby) —
  use e.g. "SellCar".
- `PlayerCredits` AVUI descriptor RVA `0x7EFBD60` (getter `+0x40` =
  `0x1B468F0`, reads `[obj+0x3D0]`; setter `+0x48` = null, read-only) —
  display only, not the grant route.

## Proposed route (data/vtable only)

1. **Insert row**: vtable-hook the options-list object. Its class vtable is
   `0x4EEA0F0` (from ctor `0x1699600`); the append slot is `+0x48`.
   Either (a) replace that one qword in the image vtable (descriptor-write
   precedent), or (b) platform `HookVtable` on first sight of such an object.
   In the hook: if `item->optionId == 2` (REMOVE being appended), first
   append our item (id **10**, label "SELL CAR" — build label shared-string
   the same way builder does, or clone REMOVE item's label object and swap
   text; literal-string construction unproven, see Unknowns), then call
   original append for REMOVE. This puts SELL directly above REMOVE and
   inherits the CanRemove gate for free. Guard: only in car popup — check
   that a previously appended item had id 0/6/7/3/5 in this list, or compare
   caller/list identity; other popups using this list class must not get a row.
2. **Intercept selection**: replace invoke slot 2 of closure vtable
   `0x5045C00` (`0x1BC3EB0`) with ours (single qword data write).
   Replicate its prologue (selected item via `0x1E30330([closure+0x10])`,
   id at `item+0x48`); if id != 10, tail-call original invoke.
   If id == 10: `page=[closure+8]`, `record=[closure+0x18]`,
   price from record columns (above), show confirmation exactly like remove:
   `0x1C79D00(page, &title, &msgWithPrice, 1)` + register Yes closure via
   `0x1DE2350(popup, 0, &closure, 1)` with our own closure vtable
   (copy of `0x5045CE0`, slot 2 = our Yes handler; closure body
   `{page, record, garageId, price}`).
   Message text with price: formatting a literal string into the shared-string
   object is the main unknown (below); fallback title/message = reuse REMOVE
   keyHashes and put price only in our label row ("SELL CAR — 12,500 CR"
   style, FH3-like) if literal message construction fails.
3. **Yes handler**: grant credits first
   (`274A220(obj, 2733F40(obj)+price, &"SellCar")`, obj via `0x1C606B0()`),
   then call vanilla `0x1BB4EC0(&{page, record, garageId})` for removal +
   list refresh + reselect. Order matters: if removal throws/crashes, player
   keeps car and credits (dupe risk on retry is acceptable offline; reverse
   order risks losing car without payment).
4. No stateflow/XAML/SQL changes. No code bytes touched: two qword writes
   (list vtable +0x48, closure vtable slot 2) + calling game functions by RVA
   via `FH4PlatformCall`, same as delegate/transition makers already proven.

## Unknowns / first probe (read-only, one run)

- Record column split: log getInt BaseCost/PartsValue/CarValue/ModelId/Id
  in builder-context (via list-append hook seeing REMOVE item + capturing
  record from selection closure) for a car with known base + upgrades.
- Literal label/message string construction: how to make the shared-string
  object `0x1877460` expects from plain text (builder gets it from loc
  `0x37D3A50` + `0x1894C60`). Probe: clone REMOVE item, inspect label object
  vtable/layout; check if a plain std::string-backed variant exists
  (ctor branch `r9b=0` at `0x18774DF` uses `0x3AACCF0` — possibly literal path).
- List-object identity: confirm `0x4EEA0F0` vtable +0x48 is only the popup
  options append (count callers / log optionIds seen in other popups);
  confirm item id sequence 0,6/7,5,3,2(,8) signature matches car popup only.
- `0x1DE2350` edx semantics (0=Yes, 2=option-selected) and closure lifetime:
  popup copies closure (std::function), but our Yes closure body must stay
  alive until invoked — allocate it, don't stack-build like vanilla.
- Whether writing image vtable qwords (`0x4EEA0F0+0x48`, `0x5045C00+0x10`)
  trips integrity (descriptor fn-ptr writes are proven; vtable qwords are
  the same data class but unproven). Fallback: per-object HookVtable copy.
- Credit obj identity: `0x1C606B0()` vs `[career+0x18]` — log both, compare
  getter result against HUD credits before granting.
- Ids 1/3/5/8 exact labels (not needed for sell; only for signature guard).

## 4.4.9 correction: credits object chain (runtime + dump)
- `[career+0x18]` is NULL at runtime (4.4.8 Yes did nothing). Grant
  `0x272CB10`/`0x272CE..` use `[this+0x18]` where `this` is a subobject,
  not career.
- Correct: career=`0x1C60730()`, credits obj=`[career+0x48]`. Deduct
  wrapper `0x2798FB0(career,amt,reason)`: getter `0x278D090(career)`
  (reads via `[career+0x48]+0x60`), setter `0x274A220([career+0x48],total,reason)`.
  Second site `0x27807ED` identical. Sell Yes uses getter wrapper +
  setter on `[career+0x48]`; sold flag set only after credits+remove,
  reset on abort.
