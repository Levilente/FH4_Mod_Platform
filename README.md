# FH4 Mod Platform

Mod loader and documented API for Forza Horizon 4 (native PC, final
build), porting the FH3 Mod Platform (v1.5.0 / API 18) capability set
1:1. Offline / single-player only.

**Current version: 5.1.6 (API version 2, 62 documented exports).**
See [docs/api.md](docs/api.md) for the full API and
[docs/PORT-PLAN.md](docs/PORT-PLAN.md) for the parity checklist,
proof ladder and honest proven/unproven status.

## What it is

- Single drop-in `dinput8.dll` proxy in the game folder; mods are
  DLLs in `fh4-mods/` exporting `FH4ModInit(const char* mods_dir)`.
  Enable/disable and load order live in `fh4-mods/mods.ini`.
- The platform generates its mediapc XAML/stateflow itself, so the
  pause menu gets a native **Mods** tile (under Exit to desktop, left
  of Drone Mode) and a **MODS** tab, and the Mods page is its own
  registered AVUI page/scene — not a stolen HUD/Settings/Extras page.
  The Settings page stays original.
- Everything proven is API: registry, logging/stage heartbeat,
  settings rows (OnOff/Slider/Choice/Link/Hotkey), commands,
  inter-mod interfaces, hotkeys (incl. modifiers), in-memory
  CDatabase SQL (`add_sql`) and the upgrade bridge, vtable/descriptor
  hooks, command/transition binding, own-page creation, literal/
  localized strings, two-row Yes/No confirm popups, credits,
  mediapc writing, update checks, sessions, crash reports, hot
  reload and a command pipe + `fh4mod.exe` CLI.
- **No code patching.** FH4 code bytes are integrity-protected and
  patching them crashes the game; all hooks are data-level (vtable,
  descriptor, registry, stateflow, mediapc, SQL).

## Proven in game so far

- dinput8 entry + foreground/CDatabase-gated loader, exe
  identification with fail-safe, mods.ini enable/disable/load order.
- CDatabase identified; own SQL lands in the live database
  (every car in the autoshow).
- Wheel spacers (0.5 cm steps to 15 cm, front+rear) and extended
  ride height with the FH6-style bump-stop fix — now the separate
  **FH4 Fitment+** mod DLL.
- **Sell Car** in the garage car popup, above REMOVE CAR FROM
  GARAGE (which stays), with a two-row Yes/No confirmation.
- **SkipIntro** via `fh4-mods/platform.ini` (default off).
- Own INSTALLED MODS page opens with one row per mod, name +
  version and On/Off state (5.0.3).

## Honest status

5.0.4–5.1.6 (A-button submenu entry fix, All settings / Updates /
About views, setting-row/command/interface API, GitHub update
checks, sessions, command pipe, restart-required flow and several
offline-audit fixes) are built and offline-verified — exports
checked against the header, XML parsed, version strings checked —
but **not yet proven in game**. Known gaps are listed in
docs/PORT-PLAN.md; nothing there is claimed working until a log or
screenshot from the game proves it.

## Layout

- `src/platform.cpp` — the platform (dinput8 proxy + services).
- `src/fh4_platform_api.h` — the documented API header mods build on.
- `src/sellcar.cpp`, `src/fitmentplus.cpp`, `src/autoshow.cpp`,
  `src/liverymod.cpp`, `src/probe.cpp`, `src/modscommand.cpp` — mods
  built on the API (modscommand is a thin stub; the Mods page is a
  platform service).
- `docs/` — API, logging rules, and anchor research notes.
- `mediapc/` — pause-menu / Mods-page XAML and stateflow the
  platform also embeds and generates itself.
- `tools/build.py` — reproducible build + package (llvm-mingw);
  verifies exports and version strings before packaging.
