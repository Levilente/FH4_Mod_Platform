# FH3 → FH4 API parity (5.1.9)

FH3 API 18 audited in full against FH4 `fh4_platform_api.h`.
Status: ✅ equivalent · ◐ partial · ⛔ blocked (honest blocker,
not effort). 5.1.9 items are built and offline-checked, not yet
proven in game.

## Covered

- Register/log/stage, mods.ini order+enable, update checks,
  sessions, WaitForMods, ModVersion (case-insensitive 5.1.9).
- AddSql live CDatabase detour (FH3: disk copy; FH4 cannot
  un-apply until restart, no per-mod clear/rollback).
- SetFile/ClearFile mediapc ownership (FH3: any media/zip entry;
  FH4 loose mediapc only).
- Descriptor/vtable/data hooks + registry conflict log
  (FH3 hook_pointer generic form not yet; enable/disable handles
  not yet).
- Setting rows OnOff/Slider/Choice/Link/Hotkey, restart prompt
  (int-only; no description/per-row needs_restart/user yet;
  float rows pending, IniFloat landed 5.1.9).
- Hotkeys + pad buttons/chords (5.1.9 PadChord; rebind rows not
  yet; non-Xbox pad merge not yet).
- Commands with args/help/reply + mod namespace (5.1.9
  RegisterCommandEx, pipe `fh4mod-<pid>`).
- Interfaces with version/owner/withdraw (5.1.9 Ex forms).
- GameDir, WaitForGame, WaitForCode, IsReloading (5.1.9).
- SetNotice stored (5.1.9; FH3 stores, never shows — same).
- SessionLogPathEx folder/keep path (5.1.9; prune is caller's).
- OpenUrl http/https (5.1.9, link-row helper).
- RegisterUpgrade new slots (5.1.9, docs/upgrade-bridge.md;
  exceeds FH3 caps: 512 slots, 2–64 stages, more areas).
- AddTuningRow selectable page (5.1.9; nine FH4 tabs, unknown
  page rejects loudly, no ENGINE tab, no fallback).
- Own Mods page + views (exceeds FH3 add_page, which is a no-op
  in FH3), Sell Car, SkipIntro, HUD unit rows speed/power/torque
  with Default + unit-system table patch (5.1.9).
- Crash report txt with stage/mods/hooks/fault module
  (no minidump/add_dump_memory yet).
- SaveSnapshot copies mod config (FH3 copies game saves —
  different thing, same name; real save copy pending save path).
- Read game file: not yet (zip-entry read needs parser).
- Float ini helpers (5.1.9; FH3 has none, pattern only).

## Blocked

- `hook_function`, `hook_call`, `patch_bytes`,
  `hook_instruction`: code-byte patching crashes FH4 (Arxan
  integrity). Permanent non-parity; vtable/descriptor/data/SQL/
  mediapc routes are the substitute.
- `add_string_key` / existing-text replacement: no FH4
  string-table insertion anchor proven. Literal text covers
  upgrade/tuning display today.
- `playing_online` truth: no in-game online-flag anchor;
  `AssumeOnline` ini is the declared stand-in, log names it.
- `upgrade_stage_for_car` / `upgrade_garage_for_car` /
  loaner-AI distinction: no car-identity/build anchor yet.
  ActiveGarage is inferred from purchase/fit SQL.
- `upgrade_preview_stage` / `upgrade_shop_serial`: shop cursor
  anchor unlocated; PreviewStage returns -1 honestly.
- `add_shader_hook`: FH3 mechanism is Azimuth-specific; FH4 is
  native PC with no equivalent interception point known.
- Title entries: FH3 no-op; no FH4 title anchor, low value.

## Next feasible (ranked)

1. Generic hook_pointer + enable/disable handles with chaining.
2. Float setting rows (step/decimals/display_scale/description/
   per-row needs_restart).
3. Hotkey rebind rows; non-Xbox pad merge.
4. Minidump + add_dump_memory.
5. Real game-save snapshot (pin save path first).
6. read_game_file zip entries; clear_sql attribution pre-drain.
