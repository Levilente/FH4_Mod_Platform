# FH4 logging standard (4.2.4)

Rule: the log pinpoints the fault. No "probably X" — if it stalls or
crashes, the last lines name the exact mod and stage.

## Platform (`fh4-mods/platform.log`)
- Session starts at DllMain (log truncated once, then append-only).
- Every line is timestamped `[HH:MM:SS.mmm]` and flushed immediately.
- `HEARTBEAT t=<s> stage=[<mod>] <stage> age=<ms> seq=<n>` every 2 s
  from a dedicated thread, starting before mediapc generation and mod
  loading, so even a loading-screen hang keeps logging.
- `STAGE [<mod>] <stage>` before/after every risky step: mediapc gen,
  exe check, SQL service install, SQL queueing (spacers, ride height),
  each SQL batch (`sql-batch-start`/`SQL-OK`/`sql-batch-end`), each mod
  DLL load and `mod-init-start`/`mod-init-end <dll>`, hook installs.
- Watchdog: if a non-idle stage makes no progress for >10 s, one
  `STALL: no progress >10s, last stage=[<mod>] <stage> ...` line names
  the fault. Idle stages (`... idle`, `init-end`, `platform-ok`) never
  trigger it.
- Crash filter logs exception code/address; the preceding STAGE and
  HEARTBEAT lines show what was running.

## Every mod DLL
Use `src/fh4_log.h`:
- `fh4log::init_start("<mod>", mods_dir)` first line of `FH4ModInit`
  (own `<mod>.log`, timestamped, flushed) and `fh4log::init_end()`
  last. A missing INIT-END means that mod's init hung/crashed.
- `FH4_STAGE("<mod>-<step>")` before/after each hook install, thread
  start, SQL queue and game call. It writes to the mod log AND reports
  to the platform via `FH4PlatformStage(mod, stage)`, so platform.log
  heartbeat/stall lines carry the mod's own stage.
- Long waits (polling for game objects) get a stage naming what is
  waited for; completion gets a `... idle` stage.

## Reading a fault
1. Last `STALL` or last `HEARTBEAT` stage = where it stopped.
2. That mod's own log: last `STAGE`/`INIT-START` without matching end.
3. `SQL-OK` lines prove which statements actually ran on the game
   thread; a queued batch with no `SQL-OK` never reached CDatabase.
