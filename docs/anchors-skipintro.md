# SkipIntro / SkipMainMenu anchors

Static audit only, 2026-12-31. Dump `~/workspace/fh4-dump/fh4_image.bin`
(memory image, RVA = file offset, image base in dump `0x7FF6D9950000`,
SizeOfImage `0x9B10E00`). Nothing here is runtime-proven yet. Code-byte
patching crashes (Arxan); every route below is a data / vtable /
descriptor write or a call into unmodified game code.

## 1. Startup sequence (legal / spinner / bk2)

### The builder is a registered callback in a writable global

- Registration site `0x2B6DA81` in boot function `0x2B6D952` calls the
  setter `0x281F3B0`, which is literally
  `mov [rip+...], rcx; ret` — it stores the builder function pointer
  into the **.data global at RVA `0x7F7D570`**. In the dump that global
  already holds `base + 0x2B6D350`, i.e. the dump was taken after
  registration.
- Which builder gets registered depends on a config global
  (`0x26FC490()` object): if `[obj+0x3490] != 0` or `[obj+0x2FCA] != 0`
  registration is skipped entirely; else if `[obj+0x6D08] != 0` the
  alternate builder `0x2B6D1C0` is registered, otherwise the normal
  builder `0x2B6D350`.
- The only reader of the global is app-init method `0x2813C70`
  (Application vtable `0x52F5EC0`, slot `0x1F0`): at `0x2813DC9` it
  loads the callback and, if non-null, passes it to
  `[[app+0x30] vtable + 0x438]`. `[app+0x30]` is the display/renderer
  object (class `Frame11`, vtable `0x5595CD8`, size `0x12D0`, created
  by factory `0x3575680` / ctor `0x356F8D0`).
- Frame11 slot `0x438` = `0x3577EC0` **PlayStartupSequence(builder)**:
  it builds a stack inline-vector (elem size `0x110`, capacity 8,
  init `0x2C76ACC`), calls `builder(vec, edx, r8d, r9d, stack_arg)`
  once, synchronously, then hands the vector to the sequence player
  via slot `0x448` (`0x357B9F0` → `WaitRenderer` slot `0x38`
  `0x3712B30` SetSequence, which copies the vector into
  `WaitRenderer + 0x20` and sets dirty byte `+0x8B0`), then slot
  `0x450` (`0x3574010` → WaitRenderer slot `0x40` `0x3711460`, start).
  WaitRenderer lives at `Frame11 + 0x1F0` (alloc `0x930`, vtable
  `0x55962C8`, created in Frame11 slot `0x430` `0x357FFC0`).
- The render/update function `0x3712B9F` materialises one heap node
  (`0x30` bytes) per entry into the render target's node vector
  (`[WaitRenderer+0x8E0] + 0x78`): node `+0x00` element ptr,
  `+0x08` start (double), `+0x10` duration (double), `+0x18` dword
  (entry `+0x38`), `+0x20` double (entry `+0x40`), `+0x28` byte
  (entry `+0x49`). So after SetSequence, durations live in those
  heap nodes — but there is no global anchor to the
  Application/Frame11/WaitRenderer chain, so late mutation would need
  a heap scan. Not recommended; see the trampoline route below.

### Entry structure

The builder receives `rcx` = inline-vector object. Header is `0x80`
bytes; entries start at `vec + 0x80`, stride `0x110`; **count is the
dword at `vec + 0x880`, flags dword at `vec + 0x884`** (`0x01010100`
normal builder, `0x00000100` alternate; the four flag bytes are copied
to render-target `+0x70..0x73` in `0x3712B9F`).

Entry layout (offsets from entry base):

| Offset | Type | Meaning |
|---|---|---|
| `+0x00` | vec4 | unknown (copied to element setter; builder leaves it) |
| `+0x10` | vec4 float | rect (x, y, w, h from builder args) |
| `+0x20` | dword | type: 1 = image, 2 = video, 3 = text/texture, 4 = other |
| `+0x28` | double | **start time (s)** |
| `+0x30` | double | **duration (s)**; `-1.0` = indefinite (spinner in alt/E3 path) |
| `+0x38` | dword | 0 (copied to node `+0x18`) |
| `+0x40` | qword/double | copied to node `+0x20`; bk2 entry sets 0 |
| `+0x48` | byte | 0 |
| `+0x49` | byte | copied to node `+0x28` |
| `+0x4A` | byte | 1 (render calls element vtable `+0x10` if set) |
| `+0x50` | std::string (0x20) | **path** (image png / bk2), assigned via `0x2C7EE0` |
| `+0x88` | dword | colour, from global `0x7479CA4` (`0xFF000000`) |
| `+0x8C` | float | spinner only: `53.0` |

Normal builder `0x2B6D350` branches:

- If `0x1756500([0x7E90708])` is true (demo/E3-style): 2 entries —
  `LoadingScreens\1.png` (string ptr global `0x73D74E0` →
  `0x53603D8`) start 0, duration **11.0**; spinner
  (`LoadingSpinner_Lg.png`, `0x73D74E8` → `0x5360420`) start 0,
  duration **-1.0**. No video.
- Otherwise: entry 0 legal disclaimer (path via string-table lookup
  `0x37DFF80` on key `0x5360338`
  `game:\media\UI\Textures\Localized\EN\Legal_Disclaimer.png`),
  start 0, duration **6.0**; entry 1 spinner, start 0, duration
  **6.0**. Then, only if the UI language string
  (`0x37D93E0` on string-table global `0x8003128`) equals `zh-CN`
  (literal at `0x5362E48`): two extra entries at start 12.0,
  duration 6.0 (health warning `0x5360380` + spinner). Finally the
  video entry, type 2, path literal `0x5362E58`
  `game:\media\UI\videos\T10_MS_Combined.bk2` (length `0x29` passed
  to the string assign at `0x2B6D809`), start = previous
  start+duration (12.0, or 24.0 for zh-CN), duration **21.0**
  (immediate `0x4035000000000000` stored at `0x2B6D821` into
  `entry + 0x30`). Count stored at `vec + 0x880` is 3 (or 5 zh-CN).

Alternate builder `0x2B6D1C0`: 2 entries, `1.png` + spinner, both
start 0, duration -1.0, count 2, flags `0x100`.

So durations and paths are **plain data in the vector the builder
fills**, and the path is a normal `std::string` copy — nothing points
back at the `.rdata` literal after the builder returns. Replacing the
bk2 path pointer in `.rdata` is neither needed nor possible (the
literal is referenced by `lea` at `0x2B6D802`, not through a pointer
table; the png paths do go through pointer globals
`0x73D74D0..0x73D74E8`, which are also data, but mutating the built
entries is strictly cleaner).

### Safest SkipIntro route: callback trampoline via the global

No code patching, no mediapc video replacement, no heap scan:

1. In the DllMain early thread (before the foreground gate), verify
   exe identity from the PE header at the module base
   (SizeOfImage `0x9B10E00`, timestamp `0x655E0821`), then spin-poll
   the qword at `base + 0x7F7D570` with `YieldProcessor` /
   `SwitchToThread`.
2. Registration writes it once, early in boot (`0x2B6DA81`, before
   the Application object is even allocated at `0x2B6DAC7`). The
   consumer reads it much later, in app init `0x2813DC9`, after
   display setup, Application ctor and renderer init. That gap is
   the race window and it is wide; a tight poll from a thread that
   starts at DLL_PROCESS_ATTACH (dinput8 is an import, so we load
   before the entry point runs) should win it essentially always.
   Writing before registration is useless — registration overwrites
   unconditionally — so the poll must wait for the value to become
   `base + 0x2B6D350` or `base + 0x2B6D1C0`, then CAS it to our
   trampoline (in platform DLL code; Arxan only objects to patched
   game code bytes, and this is a `.data` write of the same class as
   the proven descriptor/vtable writes).
3. Trampoline signature matches the builder:
   `(vec, edx, r8d, r9d, stack_arg)`. It calls the original builder
   with identical args, then mutates the filled vector in place
   before returning — SetSequence has not copied it yet:
   - for each of `count = [vec+0x880]` entries: `start = 0`,
     `duration = 0.01` (epsilon, not 0: `-1` is the indefinite
     sentinel and 0 is unproven; 0.01 ends on the first update tick
     either way);
   - optionally also drop the type-2 video entry by compacting the
     array and decrementing count, so the bk2 element is never
     created at all. The dropped entry's `std::string` then leaks
     (vector dtor destroys only `count` entries) — one small
     one-time leak, or move-assign properly if that bothers us.
     Keeping the entry with epsilon duration still creates the video
     element and may briefly open the bk2; dropping it is cleaner.
   - Do **not** set count = 0 as the primary route: whether
     WaitRenderer/the splash flow still signals completion with zero
     nodes is unproven. Epsilon durations keep every completion path
     exercised exactly as vanilla, just instantly.
4. Log from the trampoline: original builder RVA, count, and each
   entry's type/start/duration/path before and after mutation. Log
   from the poll thread: when registration was observed, when the
   CAS landed, and a miss warning if the trampoline has not fired
   within ~30 s (consumer won the race or registration was skipped
   by the config flags — in that case intro is already vanilla or
   already absent; fall back to doing nothing, not to a heap scan).

Timing summary: DllMain thread starts before game entry point;
registration happens in early boot; consumption happens in app init;
the sequence itself (legal 6 s + spinner 6 s overlapping + bk2 21 s
from t=12) plays while the game loads. With epsilon durations the
whole timeline collapses to the first frame; actual time-to-menu is
then bounded by real loading, which the spinner entry was masking —
expect the press-start screen to appear as soon as loading finishes,
possibly after a black/empty interval if loading outlasts the
sequence. That is the same behaviour as the alt builder's indefinite
spinner, minus the spinner; if a black screen is unacceptable, keep
only the spinner entry at duration -1 and epsilon everything else —
but then what ends the sequence is unproven, so test epsilon-all
first.

## 2. Press-start / main menu / Continue

### What the flow actually is

The title screen is the AVUI page class `Splash`
(RTTI `0x7B37B68`, primary vtable `0x5168B88`, behaviour name
`UIPageSplash` string `0x52A5C80`, registered at `0x1EB630`). It is
not a stateflow state in `ui_screens.xml` (only `show_splash_e3`
exists there); the page runs its own visual-state machine on
`LayoutRoot` via GoToState `0x3AD14D0`, mirrored in the dword at
**`page + 0x410`**:

| Value | Visual state | Set by |
|---|---|---|
| 1 | `LoadingState` (`0x5169478`) — press-start screen, `PressStartRightText` descriptor `0x7F3E030`, getter `0x1F46680` → `[page+0x3D0]` | `0x1F5DC70` |
| 2 | `PopupShowingState` (`0x5169488`) | `0x1F421A0` (also sets `[page+0x42D]=1`) |
| 3 | `TransitionToLoadingState` (`0x51694A0`) | Continue paths below |
| 4 | `TransitionToLoadingWithPopupShowingState` (`0x51694C0`) | `0x1F5F650` |
| 5 | `MainMenuState` (`0x51694F0`) | menu build `0x1F47FA0`, and `0x1F5F13A` |

Press-start acceptance leads (after sign-in/profile checks; popup
state 2 is the failure branch, `0x1F421A0` → `0x1F5B270` /
`0x1F5B320` / menu build) to **menu build `0x1F47FA0`**: sets state
5, builds a 5-item collection at `page + 0x3E0` (item objects,
vtable `0x4F7AE38`, index at `item + 0x48`, label from string table
`Main` hashes `0x3AE8D650, 0x70ADAE18, 0x17823502, 0x04930900,
0x11BB8D6A` for indices 0..4), finds `PART_List`, and registers the
selection delegate (vtable `0x5170700`, invoke `0x1F5EFA0` →
`0x1F50C10`) plus a HelpButtons delegate (vtable `0x5170738`).

**Continue is menu index 0.** Item activation `0x1F50C10(page)`
reads the selected item's index and switches: 0 = Continue,
1 = `0x1F5C610(page, 0)`, 2 = settings popup path, 3 =
`0x1F50A20(page)`, 4 = quit confirm (unless `[cfg+0x2768]` set).
Continue with `[page+0x42C] == 0` goes straight to state 3 /
`TransitionToLoadingState`; with `[page+0x42C] != 0` it runs profile
checks and ends in `0x1F5C420(page)` or `0x1F5DD80(page, 1)`
(obfuscated). The confirmed-continue core is **`0x1F47ED0(page)`**:
if `[cfg+0x2768] == 0`, sets `[cfg+0x3490] = 1`, calls the load
trigger `0x1F53920` (profile/session setup through globals
`0x7F85460` / `0x80DAA78`), then state 3 +
`TransitionToLoadingState`. After that, boot stateflow
(`boot.xml` → `free_roam_start`) owns landing in freeroam/garage;
that landing is profile-dependent and not a flag on the Splash page.
`garage.garage_screen_from_in_game_ui` (`garage.xml`) is the in-game
UI garage entry used from `destination_hub.xml`, **not** the boot
landing state — do not try to force it at boot.

There is **no auto-continue data flag** anywhere in this flow:
writing `[page+0x410]` alone changes neither the visual state nor
any logic, and no config/profile bool gates the press-start wait
(the config bytes above gate popups/quit/demo, not the wait).

Page vtable slots of interest: 176 (`+0x580`) `0x1F4EA20` init
(Arxan-obfuscated entry), 177 (`+0x588`) `0x1F52990`, 178 (`+0x590`)
`0x1F523A0`, 182 (`+0x5B0`) shared input-action handler
`0x1C5F810` (Back only, action `0xF423F`), 183 (`+0x5B8`)
`0x1F4E3B0`, 190 (`+0x5F0`) `0x1F42190` returns 1.

### Safest SkipMainMenu route: gated SendInput Enter ×2

1. Wait until the game window is foreground and the intro timeline
   is done (with SkipIntro active: a fixed settle delay after the
   trampoline fired, or better, Splash-page detection below).
2. `SendInput` Enter down/up — press-start accepts keyboard accept;
   this runs the game's own sign-in/profile path, including popups
   if something is actually wrong. SendInput reaches RawInput/
   DirectInput consumers; FH4 keyboard accept on the title screen is
   the thing to verify in the first logging run.
3. Wait for the menu (state 5 if detected, else a conservative fixed
   delay), then `SendInput` Enter again — Continue is index 0 and
   the default selection, so this activates Continue through the
   exact vanilla path `0x1F50C10` → state 3 → load.
4. Guard rails: only while our process is foreground; abort the
   sequence permanently on any real user keypress
   (`GetAsyncKeyState` poll) so we never fight the user; send each
   Enter at most a small bounded number of times; log every send
   with timestamps. Main risk is a popup (sign-in, HDR,
   accessibility, update) consuming an Enter — bounded retries with
   delays handle the common case, and worst case the user is left on
   a popup/menu exactly as vanilla, never in a broken state.

Detection upgrade (second step, after a logging run): capture the
Splash page pointer by hooking the `PressStartRightText` descriptor
getter `0x1F46680` (descriptor `0x7F3E030`, getter field `+0x20`) or
vtable slot 177 via the proven heap-vtable-copy hook, then poll
`[page+0x410]` from the platform thread to time the two Enters
exactly (send #1 when state == 1 and stable, send #2 when
state == 5). Calling `0x1F50C10(page)` directly from a game-thread
hook when state == 5 is the deterministic alternative to Enter #2,
but it depends on slot-177 semantics/frequency (unproven) and on
the selected index really being 0; SendInput needs neither and
keeps every vanilla check in the loop. Do not call
`0x1F47FA0`/`0x1F47ED0` directly to skip press-start: that bypasses
the sign-in/profile checks whose popup branch exists for a reason.

## Logging points for the first test build

- Early thread: exe identity check result; poll start; registration
  observed (value + tick); CAS success/failure; trampoline fired
  (tick) or 30 s miss warning.
- Trampoline: builder RVA, count, per-entry type/start/duration/path
  before and after mutation; video entry dropped or epsilon'd.
- SkipMainMenu: foreground acquired; each Enter sent (tick, which
  step); user-input abort if triggered; if page detection is in,
  every `[page+0x410]` transition with tick.
- One run with both skips off (logging only) to baseline timings:
  registration→consumer gap, trampoline→press-start, state 1→5→3.

## 4.6.0 runtime result + 4.6.1 state-driven fix (2026-12-31)

SkipIntro proven in game (trampoline fired, bk2 dropped, epsilon
durations). SkipMainMenu 4.6.0 landed on main menu: platform.log
showed step1 Enter at 00:54:32.930 followed by profile execs (so
press-start accepted), step2 Enter at 00:54:38.938 only 6s later
while sign-in/menu build was still running, so Continue never got it.
Fixed-delay timing is the bug, not SendInput.

4.6.1 implements the detection upgrade above: hook
PressStartRightText descriptor getter (desc RVA 0x7F3E030, getter
field +0x20, orig 0x1F46680, signature (out,desc,page), dump-verified
descriptor layout +0x20 getter / +0x28 setter / +0x38 name
"PressStartRightText" / +0x48 owner), capture Splash page (vtable
0x5168B88 check), poll page+0x410 every 250ms, log every transition.
Enter (held 150ms) when state==1 stable 1s (max 3 tries, 4s apart)
and when state==5 stable 1.5s (max 4 tries, 5s apart); state 3/4 =
done; state 2 popup = wait, no Enter into popup; user input (non-
Enter keys) aborts; 90s no-capture fallback = timed Enter x2, 12s gap.
platform.ini is no longer shipped in the zip, so extracting cannot
reset the user's SkipIntro/SkipMainMenu values.

## 4.6.2 update
SkipMainMenu removed entirely at Levente request (state-driven Enter route did not work in game). SkipIntro kept, proven in 4.6.0 log. Platform strips stale SkipMainMenu key from platform.ini on startup.
