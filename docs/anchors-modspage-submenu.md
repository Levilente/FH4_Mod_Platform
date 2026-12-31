# FH4 options pages — anchors for Mods list + per-mod settings submenu

Static analysis only, 2026-12-30. Dump `~/workspace/fh4-dump/fh4_image.bin` (memory image, RVA = file offset, image base `0x7FF6D9950000`, SizeOfImage `0x9B10E00`, PE timestamp `0x655E0821`, Steam final lineage). UI source: `~/workspace/fh4-ui/ui` + `~/workspace/fh4-ui/stateflow`. Nothing here was runtime-proven in this pass except where marked proven from earlier platform work.

Goal this serves: the Installed mods list lives on the repurposed HUD options page; pressing A on a mod row opens a per-mod settings page (another options page); Back returns to the list.

## Headline conclusions

1. **The HUD page has no outgoing transitions except `back`.** HUD, audio and assist options are leaf pages. There is no stateflow path from the HUD page to audio/video/input/assist/accessibility/game options. The only options-page submenu precedents in the whole flow are Input → Advanced Controller Options and Video/PC-Video → Accessibility. A per-mod submenu therefore needs a new exit added to `show_hud_options` in `ui_screens.xml` plus new node wiring in `pause.xml`, following the input/advanced pattern.
2. **Back is page vtable slot 164 (`+0x520`)**, shared `0x1C5D820` on almost every options page. It fires the `back` transition struct at `0x7F0AF98`. The input-action handler that routes the B/Cancel action into it is slot 182 (`+0x5B0`, `0x1C5F810`), which checks action id `0xF423F` (999999), pressed flag `== 1`, and a page flag at `+0x334`, then calls slot 164.
3. **There is no page-level Accept virtual on options pages, and SpinnerControl ignores A.** The spinner only reacts to Left/Right (or Up/Down in vertical mode), mouse wheel, and its Prev/Next buttons, all funneling into `ChangeSelection` at `0x3AEA190`. Pressing A on a focused spinner does nothing natively, so A-opens-submenu has to be intercepted at page level (slot 182 input-action hook is the concrete candidate; the Accept action id is unknown statically and needs one logging run) or by using a Command-bound control for mod rows instead of a spinner.
4. **Selection does not live on the HUD page object.** It lives in the XAML-created `OptionsList` CommonListBox (the focused element, `VirtualizingSelectorSelectedItem`). The HUD page is exactly `0x400` bytes and has no room for an OptionsList pointer field — other pages store it at `+0x400`, HUD does not. Reading the selected mod row from native code means FindName `"OptionsList"` (`0x3BEA230`) plus a property read on the list, or tracking focus through descriptor hooks. The CommonListBox internal selection offset and its SelectedIndex/SelectedItem descriptor RVAs are unknown (core AVUI descriptor storage is heap-mutated in the dump).

## Stateflow graph

Files: `~/workspace/fh4-ui/stateflow/pause.xml`, `~/workspace/fh4-ui/stateflow/ui_screens.xml`. The platform already writes mediapc overrides of both files (proven route for the Mods tile), so editing these is the established mechanism; adding brand-new exits/nodes is not yet proven.

### `pause.xml`, `private_state id="my_profile_flow"` (lines 1718–1850)

Entries: `enter -> my_profile.enter`, `enter_online_options -> hud_options` (the online-options entry goes straight to the HUD page).

Node `my_profile` = `ui_screens.show_my_profile` is the PauseOptionsMenu tile page. Its exits: `back -> .exit`, `assists -> assists`, `hud -> hud_options`, `video -> _transitiontags_clear -> video_options.enter`, `audio -> audio_options`, `team_credits`, `name_select`, `character_select -> my_profile.enter`, `quick_chat_select`, `stats`, `language_select`, `video_pc -> _show_video_pc_options.enter`, `input -> _show_input_options.enter`, `accessibility -> _accessibility_settings_flow#2` with `flow_source_string="PauseOptionsMenu"`, returning to `my_profile.enterback`.

Child nodes and where their Back goes:

| node | state | back target | other exits |
|---|---|---|---|
| `assists` | `ui_screens.show_assist_options` | `my_profile.enterback` | — |
| `hud_options` | `ui_screens.show_hud_options` | `did_enter_for_online_options` (`global.check_bool {IsEntry enter_online_options}`): true → `.exit`, false → `my_profile.enterback` | — |
| `video_options` | `ui_screens.show_video_options` (entries `enter`, `enterback`) | `_transitiontags_screenblur#1 -> my_profile.enterback` | `accessibility -> _accessibility_settings_flow` (`PauseMenuTiled_VideoOptions`) → `video_options.enterback` |
| `audio_options` | `ui_screens.show_audio_options` | `my_profile.enterback` | — |
| `_show_video_pc_options` | `ui_screens.show_video_pc_options` (entries `enter`, `enterback`) | `my_profile.enterback` | `apply_settings_and_show_option -> _wait_for_settings_applied#1 -> _show_video_pc_options.enter`, `apply_settings_and_go_back -> _wait_for_settings_applied -> my_profile.enterback`, `accessibility -> _accessibility_settings_flow#1` (`PauseMenuTiled_PCVideoOptions`) → `_show_video_pc_options.enterback` |
| `_show_input_options` | `ui_screens.show_input_options` (entries `enter`, `enterback`) | `my_profile.enterback` | `advanced_controller_options -> _show_advanced_controller_options` |
| `_show_advanced_controller_options` | `ui_screens.show_advanced_controller_options` | `_show_input_options.enter` | `controller_options -> _show_input_options.enterback` |

Note that `hud_options` has no `enterback` entry, unlike video/input. If the submenu returns into `hud_options`, either plain re-entry must be acceptable (selection probably resets to the first row) or an `enterback` entry has to be added to `show_hud_options` and used as the return target. Which one preserves selection is unknown and needs a test.

### `ui_screens.xml` page states

- `show_hud_options` (line 384): entry `.`, exit `back` only; behavior `UIPageHudOptions`, transition `back -> .back`; `OnParentTransition -> .back`.
- `show_audio_options` (line 312): behavior `UIPageAudioOptions`, only `back`.
- `show_assist_options`: behavior `UIPageAssistOptions`, only `back`. There is also `show_assist_options_prerace` / `UIPageAssistOptionsPreRace`.
- `show_video_options`: entries `enter`/`enterback`, exits `back`, `accessibility`; behavior `UIPageVideoOptions isBack="{IsEntry enterback}"`.
- `show_video_pc_options`: entries `enter`/`enterback`, exits `back`, `apply_settings_and_show_option`, `apply_settings_and_go_back`, `accessibility`; behavior `UIPagePCVideoOptions isBack=...`; internal `enter_bench_mark_mode -> reboot_for_benchmarkmode` and `reboot -> reboot_for_setting_change` (global.reboot nodes).
- `show_input_options`: entries `enter`/`enterback`, exits `back`, `advanced_controller_options`; behavior `UIPageInputOptions`.
- `show_advanced_controller_options` (line 264): exits `back`, `controller_options`; behavior `UIPageAdvancedControllerOptions`.
- `accessibility_settings_flow` (line 325): params `flow_source_string`, `is_prerace=false`; inner private state `show_accessibility_options`, behavior `UIPageAccessibilityOptions`, exit `back`, then `global.try_reload_ui_for_colorblind_mode_flow` (`not_required`/`reloaded` → `.exit`).
- `show_my_profile` (line 224): behavior `UIPagePauseOptionsMenu isBack="{IsEntry enterback}"`, transitions `assists`, `audio`, `video`, `video_pc`, `input`, `hud`, `team_credits`, `character_select`, `name_select`, `quick_chat_select`, `language_select`, `accessibility`, `stats`, `back`.
- There is **no `show_game_options` state**. `A_GameOptions.xaml` is a tiled menu (Assists/Controls/Hud/Accessibility/Audio/QuickChatSelect/Video/Infographic tiles), not a spinner options page, and no stateflow state references it as an options page. "Game options" maps to the PauseOptionsMenu / MyProfile tile page, not to a leaf page.

### Behavior registration stubs

Registration pattern: a stub calls a getter returning a static entry, then `0x3FC82E0` (registry), `lea rdx, "UIPageX"`, `r8 = entry`, tail-jump `0x3FC87C0` (register). The static entry is a runtime-mutated map node (stride `0x28`: ptr, name ptr, heap ptr, dword 4) whose heap object is not in the dump, so page classes were identified via RTTI instead. Getter init helper `0x3FC5A80(entry, 4)` only zeroes the entry and stores 4 at `+0x18`.

| behavior | name string | stub | getter | static entry |
|---|---|---|---|---|
| `UIPageHudOptions` | `0x52BFE88` | `0x1ED550` | `0x267AA10` | `0x7F6EC58` |
| `UIPageAudioOptions` | `0x52A8968` | `0x1EBE40` | `0x2674310` | — |
| `UIPageAssistOptions` | `0x52B48F8` (also `0x52BCAF8`) | `0x1EBD80` | `0x2674110` | — |
| `UIPageAccessibilityOptions` | `0x52A45A8` | `0x1EBD20` | `0x2674010` | — |
| `UIPageVideoOptions` | `0x529B5C8` | `0x1EBB10` | `0x2676E10` | — |
| `UIPagePCVideoOptions` | `0x5298288` | `0x1EA370` | `0x267D190` | — |
| `UIPageInputOptions` | `0x52B4038` | `0x1ED610` | `0x267AC10` | — |
| `UIPageAdvancedControllerOptions` | `0x52AC748` | `0x1EBD50` | `0x2674090` | — |
| `UIPagePauseOptionsMenu` | `0x52B4068` | `0x1EA310` | `0x267D090` | — |

## XAML files

All in `~/workspace/fh4-ui/ui/Scenes/Anthem/`. The platform writes embedded copies of `A_PauseMenu.xaml`, `A_PauseOptions.xaml`, `A_HUDOptions.xaml`, `stateflow/pause.xml` and `stateflow/ui_screens.xml` into `mediapc` (see `mediapc_thread` in `src/platform.cpp`; copies under `~/workspace/fh4-ui/pkg/mediapc/...`). In the repurposed HUD XAML, excess rows are `Visibility="Collapsed"`, never deleted — deleting rows the page code expects crashed build 1.0.0, collapsing has precedent and is treated as safe.

- `A_HUDOptions.xaml`, `x:Class="ForzaUI.A_HudOptions"`, `DataContext="{Binding DataSource, RelativeSource={RelativeSource Self}}"`, `FocusManager.FocusedElement="{Binding ElementName=OptionsList}"`. `CommonListBox x:Name="OptionsList"` (824×663, `FocusOnPageFocusGained.VirtualizingSelectorSelectedItem="True"`); the description panel binds to `SelectedItem` of OptionsList (`Tag.Description`). Rows are `SpinnerControl` with `SelectedIndex="{Binding <Prop>}"` and `ItemsSource="{Binding <Prop>Options/OnOffOptions}"`, plus 5 `Slider` rows (DriftHead ×3, HUDSafeFrame H/V). First row `x:Name="FirstItem"` (CameraAngle). Telemetry address/port spinners are named `TelemetryDataOutAddressControl` / `TelemetryDataOutPortControl` with literal `SelectedIndex="0"`. Bottom bar: A=Accept, B=Cancel, Y=ResetDefault.
- `A_AudioOptions.xaml`, `ForzaUI.A_AudioOptions`, `OptionsList` + `FirstItem`; spinners AudioPreset, XboxMusic, XboxMusicShuffle, GPSVoice, RadioDJ, Horns, VoiceChatMode, StreamerMode; sliders MasterGameVolume, RadioVolume, GrooveVolume, SFXVolume, VOVolume, CarVolume, TireVolume.
- `A_AssistOptions.xaml`, `ForzaUI.Scenes.Anthem.A_AssistOptions`, `OptionsList`; spinners AIDiff, MetaDiff, Braking, Steering, TractionControl, StabilityControl, Shifting, SuggestedLine, DamageFuelWear, Rewind.
- `A_AccessibilityOptions.xaml`, `ForzaUI.Scenes.Anthem.A_AccessibilityOptions`, `OptionsList`; spinners ColorblindMode, Subtitles, MinorNotifications, ActivityInviteNotifications, ScreenReaderPlatformOverride, VoiceChatTTSPlatformOverride, VoiceChatSTTPlatformOverride; sliders SubtitlesTextSize, SubtitlesBackgroundOpacity.
- `A_VideoOptions.xaml`, `ForzaUI.A_VideoOptions`, `OptionsList` + `FirstItem`; spinner Scorpio60HzMode; sliders Gamma, HDRWhitePoint, HDRBrightness.
- `A_PCVideoOptions.xaml`, `ForzaUI.A_PCVideoOptions`; data-driven, `PART_GroupList` ItemsSelector + `PART_OptionsList` CommonListBox, bindings `BasicOptions.Options`, `AdvancedOptions.CurrentOptions.Options`, item `Name`/`Command`/`SliderValue`. Not fixed spinner rows.
- `A_InputOptions.xaml`, `ForzaUI.A_InputOptions`; data-driven, `PART_GroupList` + `PART_OptionsList`, bindings Categories/Profiles/Options/Selection, `SelectedItem.DataSource.*`, RemapInput. Not fixed spinner rows.
- `A_AdvancedControllerOptions.xaml`, `ForzaUI.A_AdvancedControllerOptions`, `DataContext="{Binding RelativeSource={RelativeSource Self}}"`; two CommonListBoxes `AdvancedOptions_Controller` and `AdvancedOptions_Wheel`, both `DataContext="{Binding AdvancedControllerOptionsDataSource, RelativeSource={RelativeSource AncestorType=Page}}"`. Spinner rows RumbleSetting, InvertGearUpDown, InvertHandbrakeClutch, InvertCameraLookBack, InvertAnnaTelemetry, InvertHornPhotoMode, InvertVerticalCamera, MouseFreeLook (named on the wheel-list copy), ForceFeedbackInvert; sliders for deadzones (`SteeringAxisDeadzone.DeadzoneInside/Outside` etc.), SteeringLinearity, RumbleScale, wheel FFB scales. Help panel has X=Basic.
- `A_GameOptions.xaml`, `ForzaUI.A_GameOptions`; tiled menu only (`PART_Button_Accessibility/Assists/Audio/Controls/Hud/Infographic/QuickChatSelect/Video`), no spinner rows.
- `A_PauseOptions.xaml`, `ForzaUI.A_PauseOptions`; tiles `PART_Button_Accessibility/Assists/Audio/CharacterSelect/Controls/HeadToHeadChallengeMeToggle/Hud/Infographic/LanguageSelect/NameSelect/QuickChatSelect/TeamCredits/Video`; bindings CanLocalPlayerAcceptHeadToHeadChallenges, HeadToHeadChallengeMeToggleCommand, IsPC.

## Page classes, vtables, object layout

RTTI primary vtables (COL offset 0). All options pages share the AVUI base; primary vtable length is about 196 slots (`0x620` bytes) for Hud/Audio/Assist/Accessibility/Video/Advanced. Input and PauseOptionsMenu are shorter (no +960 subobject).

| page | RTTI TD name | primary vtable | page AVUI type (slot 3) |
|---|---|---|---|
| HudOptions | `0x7AFA6C8` | `0x508C950` | `0x7F0BB30` |
| AudioOptions | `0x7AD7658` | `0x4FF34D0` | `0x7EEE3F0` |
| AssistOptions | `0x7AD75D8` | `0x4FEE678` | `0x7EEDE50` |
| AccessibilityOptions | `0x7AD7518` | `0x4FEB7C8` | `0x7EED5A0` |
| VideoOptions | `0x7B44ED8` | `0x5195290` | `0x7F478E0` |
| PCVideoOptions | `0x7B10660` | `0x50E2DC0` | `0x7F1C600` |
| InputOptions | `0x7AFA788` | `0x508F930` | `0x7F0C010` |
| AdvancedControllerOptions | `0x7AD75A8` | `0x4FECFC0` | `0x7EED7C0` |
| PauseOptionsMenu | `0x7B10638` | `0x50E1088` | `0x7F1C420` |
| SpinnerControl | `0x7DC2BF0` | `0x5BAA048` | `0x8073260` |
| CommonListBox | `0x7DC3DF0` | `0x5BBAD88` | `0x8079370` |

HudOptions subobject vtables sit at object offsets +128 `0x508CF78`, +136 `0x508D198`, +216 `0x508D1D0`, +224 `0x508D1E8`, +232 `0x508D200`, +240 `0x508D218`, +328 `0x508D230`, +768 `0x508D248`, +960 `0x508D268`. SpinnerControl has subobjects at +128/+136/+216/+224/+232/+240 only; CommonListBox adds +328/+448.

DataSource RTTI names: `HudOptionsDataSource` TD `0x7AFB370` (vtable `0x508C390`), `AudioOptionsDataSource` `0x7AD8150`, `AssistOptionsDataSource` `0x7AD7BC0`, `VideoOptionsDataSource` `0x7B450A8`, `AdvancedControllerOptionsDataSource` `0x7AD7B10`. No `AccessibilityOptionsDataSource`, PCVideo DataSource or Input DataSource RTTI name was found. `PauseMenuTiled` TD is `0x7B10610`; no `GameOptions` RTTI page class exists.

### Page vtable slots that matter

Diffed across all nine pages; every slot not listed is identical base AVUI.

- Slot 0 (`+0x00`) destructor: Hud `0x1C5D050`, Audio `0x1A9EDA0`, Assist `0x1A9E970`, Access `0x1A9E6D0`, Video `0x1FEAA40`, PCVideo `0x1D60D90`, Input `0x1C5D210`, Advanced `0x1A9E7F0`, PauseOpt `0x1D60FD0`, Spinner `0x3AE5400`, ListBox `0x3B0EBC0`.
- Slot 3 (`+0x18`) GetType: returns the page AVUI type object (table above). Hud `0x1C60A20` → `0x7F0BB30`; Audio `0x1AA5F70`; Assist `0x1AA5F00`; Access `0x1AA5EB0`; Video `0x1FED300`; PCVideo `0x1D69500`; Input `0x1C60A70`; Advanced `0x1AA5ED0`; PauseOpt `0x1D69540`; Spinner `0x3AE8050` → `0x8073260`; ListBox `0x3B13250` → `0x8079370`.
- Slot 5 (`+0x28`): pages `0x176CF90` except PCVideo `0x1DBDD20`; Spinner/ListBox `0x17BAFB0`.
- Slot 6 (`+0x30`): Hud `0x1C6A210` (calls `0x3B96740` with type `0x7F0BB30`; the adjacent thunk at `0x1C6A21F` uses DataSource owner `0x7F0BA90`), Audio `0x1AACEF0`, Assist `0x1AACE80`, Access `0x1AACE20`, Video `0x1FEF7E0`, PCVideo `0x1D7BE00`, Input `0x1C6A260`, Advanced `0x1AACE40`, PauseOpt `0x1D7BE40`, Spinner `0x3AE9CE0`, ListBox `0x3B14600`.
- Slot 148 (`+0x4A0`) focus-first-item: Hud `0x1C6D0A0` is a bare `ret` (no-op; the XAML FocusManager does it); Audio/Access/Video `0x1AF9430` (FindName `"FirstItem"`, string `0x5000CC8`, focuses it); Assist `0x1AB0230` and Advanced `0x1AB0220` (find a named element depending on MetaDiff state: `"DrivatarDifficulty"` / `"Braking"` / `"MetaDifficulty"`); PCVideo/Input/PauseOpt `0x1759970` (base no-op-ish).
- Slot 162 (`+0x510`): default `0x175A9E0` is a bare `ret`; Input `0x1C70200`, Video `0x1FF2E00`, PCVideo `0x1D83B90` override it. It takes an event-arg pointer and checks `[args+0x268]` plus page fields — likely a preview-key or focus event, exact semantics unknown. Hud inherits the ret stub, so vtable-copy hooking slot 162 on the HUD instance is possible, but whether A ever reaches it is unproven.
- **Slot 164 (`+0x520`) Back handler**: Hud/Audio/Video/PCVideo/Input/Advanced/PauseOpt share `0x1C5D820`; Assist `0x1AA2CD0` and Access `0x1AA2CB0` are thunks that check `[rcx+0x210]` then jump to `0x1C5D810`/`0x1C5D820`. Behavior of `0x1C5D820`: if `[page+0x280] != 0`, call `0x3AD9570(page, &back_name_string)` where the back transition struct is `0x7F0AF98` and its name string at `0x7F0AFA8` is `"back"`; otherwise call `back_struct.vtbl[2](&back_struct, page)` via the global at `0x7F0AF98`. Returns true (`al=1`). So `page+0x280` is the transition-delegate/context pointer and `page+0x288` its refcounted companion.
- **Slot 182 (`+0x5B0`) input-action handler** `0x1C5F810`, shared by all options pages and PauseOptionsMenu: signature `(page, action_id edx, pressed r8d)`. It calls `0x3ACD6F0` first (input-blocked check), then requires `action_id == 0xF423F`, `pressed == 1` and `[page+0x334] & 1`, then calls slot 164 (`[rax+0x520]`) and, on success, plays the back sound via `0x3AB2D00` + `0x34C5A0` with the global at `0x7395998`. This is the only action-id compare of its kind in the image (`cmp esi, 0xF423F` occurs exactly once), so there is no sibling Accept branch at page level. Hooking slot 182 on the HUD page instance and logging action ids is the way to learn the Accept id; nearby ids `0xF423B`/`0xF423C` and key codes `0x17`–`0x1A` are handled in AVUI code at `0x3AD521F` (slot 181 region), which suggests the `0xF423x` range is a synthetic button/action enum.
- Slot 176 (`+0x580`) initialize/loaded: Hud `0x1C6E1C0` (reads XAML resources `A_Double_HUDSafeFrameHorizontalMax` / `...VerticalMax`, writes floats to DataSource `+0xD0/+0xD4`, computes normalized values at DS `+0x70/+0x74`, raises property-changed via `0x1AB39A0`); Audio `0x1AB1750`, Assist `0x1AB0960`, Access `0x1AB0620`, Video `0x1FF1930`, PCVideo `0x1D80150`, Input `0x1C6E4B0`, Advanced `0x1AB0910`, PauseOpt `0x1D81E80`. Audio/Access/Input versions FindName `"OptionsList"`/`"PART_OptionsList"` and store the element at `page+0x400` (Input also stores `PART_GroupList` at `+0x3F8`); Assist stores OptionsList at `+0x3F0` and the DrivatarDifficulty element at `+0x3F8`, with its DataSource at `+0x400`. All of them call the shared base `0x1C6D1B0` first.
- Slot 177 (`+0x588`): Hud `0x1C71AD0` (calls `0x1C718F0`, tail-jumps `0x1C7C140`); Audio `0x1AB4FD0`; Assist/Access/Video `0x1C718F0`; PCVideo `0x1D87390`; Input `0x1C71AF0`; Advanced `0x1AB48A0`; PauseOpt `0x1D87B70`. Semantics not identified.
- Slot 178 (`+0x590`): Hud/Advanced `0x1AFE500` (calls base `0x1C71250`, iterates the vector at `page+0x3D0..+0x3D8` with owner `page+0x3C0`, calls `0x1943DC0` per element — likely unregister/cleanup of page-registered items); Audio `0x1AB4550`, Assist `0x1AB4060`, Access `0x1AB4040`, Video `0x1FF3AA0`, PCVideo `0x1D85DE0`, Input `0x1C716D0`, PauseOpt `0x1F8D3D0`.
- Slots 185–189 (`+0x5C8..+0x5E8`) are shared options-base functions (`0x1C5F8A0`, `0x1C794F0`, `0x1C79150`, `0x1C79610`, `0x1C79D10`) dealing with `Storefront`/`InGameMarketplace` checks, not buttons. Slots 192–195 (`+0x600..+0x618`) vary per page (Hud: `0x1B034D0`, `0x1AF75A0`, `0x1AF2640`, `0x1B09FA0`); slot 192 calls `0x1B03450` then tail-jumps slot 164, slots 193/194 iterate the `+0x3D0` vector. Exact semantics unknown.
- Slot 184 (`+0x5C0`) `0x1C78F40` is a predicate: input system ready (`0x3AB2D00` vtbl `+0x1C0` and `+0x148`), `[page+0x218] == 0`, `[page+0x27C] == 0`, `[page+0x340] != 0`. Slot 190 (`+0x5F0`) `0x1C5F800` returns `[page+0x210] != 0`. Slot 191 (`+0x5F8`) `0x1C60A80` returns 8.

No page-specific Accept slot exists. Accept on options pages is handled by the focused control and AVUI routed input, not by a page virtual — that is the central design problem for A-opens-submenu.

### HUD page object layout

- Size `0x400`. Factory `0x1C4FC90` allocates `0x400` and inlines the ctor; ctor proper `0x1C57500`, base ctor `0x1AD8C60`.
- Subobject vtables written at `+0x00` (primary), `+0x80`, `+0x88`, `+0xD8`, `+0xE0`, `+0xE8`, `+0xF0`, `+0x148`, `+0x300`, `+0x3C0`.
- `+0x210` pointer checked by Assist/Access/Advanced code and slot 190; exact meaning unknown (possibly a child-page or dialog pointer).
- `+0x280` transition delegate/context pointer (checked by Back slot 164 and all transition firing code), `+0x288` refcounted companion.
- `+0x334` byte flag gating the Back action in slot 182; `+0x340` byte used by slot 184.
- `+0x3C0` subobject owning the vector at `+0x3D0` (begin) / `+0x3D8` (end) cleaned up by slots 178/193/194.
- `+0x3F0` **DataSource pointer** (HudOptionsDataSource, size `0xD8`, ctor `0x1C57640`; the page ctor allocates it and calls SetDataSource `0x1AE25B0(page, &ds)`).
- `+0x3F8` read by a helper at `0x1C6A270` which compares a dword field against 2 — possibly an IsPC/platform check, unconfirmed.
- `+0x408` pointer dereferenced in slot 193's neighbor code (`0x1B034F0` region); semantics unknown. Note this is past the `0x400` HUD allocation, so it belongs to larger page classes.
- DataSource object: `+0x00` vtable `0x508C390`, `+0x28` sub-vtable `0x508C3F8`, `+0x60/+0x68/+0x70` zeroed collections, `+0x78..+0xC8` option-list objects (each `0x50` bytes), `+0xB0/+0xB8` collection objects holding HelpButtons command objects, `+0xD0` float 0.65 (`0x3F266666`), `+0xD4` float 0.25 (`0x3E800000`) safe-frame maxima. The DS ctor ends with `0x1C69300(ds)`.
- **Selection field: none on the page.** Selection lives in the `OptionsList` CommonListBox. HUD has no `+0x400` OptionsList field (the allocation ends at `0x400`); Audio/Access/Input store theirs at `+0x400`, Assist at `+0x3F0`. To reach the list from native code: FindName helper `0x3BEA230(page, &name_string, &out)`, name string ctor `0x3C25520(&str, "OptionsList", -1)`, destroy `0x3C26DE0`, element type-check `0x3B41120(elem, type)` with the ListBox type from `0x3B21830`. `"OptionsList"` string is at `0x4EABB88` (xrefs `0x1626C09`, `0x1AB0655`, `0x1AB0990`, `0x1AB180E` — all in other pages' code, none in HUD). `"FirstItem"` string `0x5000CC8`, `"LayoutRoot"` `0x4FEDB38`.
- HUD page type object `0x7F0BB30` has no own properties; base chain `0x7F01580` (AspectCorrection, TargetHeight, TargetWidth) → `0x7EFC620` → `0x7EF3180` (RadioTracks, StationName, Title) → `0x7E9D9D0`. Deep base chains for core types walked oddly (Map properties under the ItemsControl base), so treat them cautiously.

Input page fields observed: `+0x3C8` bool, `+0x3F8` PART_GroupList element, `+0x400` PART_OptionsList element, `+0x420` byte, `+0x428` pointer.

## SpinnerControl Accept / input behavior

- Ctor `0x3AE41F0`, base ctor `0x3C6B3B0`; fields `+0x180`, `+0x188` pointers zeroed (`+0x188` is the ItemsSource collection pointer used by the change logic), `+0x190` byte.
- The ctor subscribes two delegate handlers via `0x3C961C0(this, eventDesc+0x20, delegate)`: delegate vtable `0x5BAAAE0`, invoke slot [2] `0x3AEE7C0` = `ChangeSelection(this, -1, wrap=1)` (Prev button); delegate vtable `0x5BAAB18`, invoke `0x3AEE7E0` = `ChangeSelection(this, +1, wrap=1)` (Next button). Event descriptors `0x8073C60` (getter `0x3AE7000`) and `0x8073D08` (getter `0x3AE6DF0`) are heap-mutated; their names are not recoverable statically. The related command property names `PrevSelectCommand` (`0x5BAA778`) and `NextSelectCommand` (`0x5BAA790`) exist as strings.
- Slot 57 (`+0x1C8`) OnKeyDown `0x3AEA860`: reads key code `[args+0x5C]`, repeat flag `[args+0x59]`; direction mode from a bool property (getter thunk `0x3AE6EA0`): mode 1 keys `0x17` → delta −1, `0x19` → delta +1; otherwise keys `0x18` → −1, `0x1A` → +1 (Left/Right vs Up/Down pairs). Calls `ChangeSelection(this, delta, !repeat)` and sets `[args+0x2A] = 1` handled. **No Accept/A key handling exists in SpinnerControl.**
- Slot 76 (`+0x260`) mouse wheel `0x3AEA910`: if the enabled bool (thunk `0x3AE6D40`) is set, delta is the sign of `[args+0x50]`, `ChangeSelection(this, ±1, 1)`, handled = 1.
- Slot 111 (`+0x378`) `0x3AEA500` jumps to `0x3AEDE00`: refreshes PrevEnabled/NextEnabled visual states from SelectedIndex (property getter thunk `0x3AE7210`, value dword at boxed+0x20) and item count (`[items]` vtbl+0xB8).
- `ChangeSelection` = `0x3AEA190(this, delta, wrap)`: reads SelectedIndex, clamps at the ends, wraps modulo when both the wrap argument and the wrap-enabled property (thunk `0x3AE7370`) are true, writes the new index back through the property system. That write is what reaches the bound DataSource descriptor setter — the hook point the platform already uses for mod toggle rows.
- Property get helper `0x3C7D260(obj, &out, desc+0x20)` returns a boxed value; the value dword is at boxed+0x20. Property-changed raise is `0x1AB39A0(obj, desc)`.

Design consequence: A on a spinner row is a native no-op, and intercepting at the descriptor setter cannot catch it because A does not change SelectedIndex. The interception has to happen at page input level (slot 182) or the row control has to change to something Command-bound (the tile/button pattern from PauseOptionsMenu).

## Transition structs and firing pattern

Transition struct size `0x38`: `+0x00` vtable (.rdata, first slot is a code pointer), `+0x08` runtime id (0 until interned/visited; dump values are runtime state, e.g. hud `0x82`, assists `3`, accessibility `0`), `+0x10` std::string name (SSO), `+0x30` dword zeroed at init.

PauseOptionsMenu transition structs (stride `0x38`, array near `0x73B2590`): assists `0x73B2590`, audio `0x73B25C8`, video `0x73B2600`, video_pc `0x73B2638`, input `0x73B2670`, hud `0x73B26A8`, team_credits `0x73B26E0`, name_select `0x73B2718`, character_select `0x73B2750` (heap name), stats `0x73B2788` (heap name), language_select `0x73B27C0`, accessibility `0x73B27F8`, apply_settings_and_go_back `0x73B2830`, apply_settings_and_show_option `0x73B2868`, reboot `0x73B28A0`, accessibility second copy `0x73B2910`. Static-init sites: assists `0x15A98A`, audio `0x15AB8A`, video `0x15F18A`, video_pc `0x15D88A`, input `0x15C48A`, hud `0x15C38A`, accessibility `0x15A68A`. Tile wiring code in the PauseOptionsMenu page loads these into r8 at `0x1D81F06` (assists), `0x1D81F32` (audio), `0x1D81F48` (hud), `0x1D81FB6` (accessibility), `0x1D81FFD` (input), `0x1D82013` (video), `0x1D8201A` (video_pc).

Other structs: advanced_controller_options `0x73AF8E8` (name string `0x5074B50`, init `0x150BB0`), fired from InputOptions code around `0x1C802DE`; controller_options `0x73AB420` (name string `0x4FE4B08`, init `0x13DA50`), fired from AdvancedControllerOptions code around `0x1AB4907` and `0x1ABE884`; back `0x7F0AF98`, name at `0x7F0AFA8`. Earlier platform anchors: extras_list transition global `0x73B21C0`, delegate maker `0x1D48780` (out, page, PMF) with handler `(page, param)`, fallback tab-select call `0x1F94E40(page, "PART_GROUP_Mods", 0)`.

Firing pattern at every site:

```c
if (page->field_280)
    FireTransition_0x3AD9570(page, &trans->name_string); // name at struct+0x10
else
    trans->vtbl[2](trans, page);
```

The Advanced page variant at `0x1AB48EB` first checks `[page+0x210] != 0` and tail-calls slot 164 (Back) instead of firing controller_options. The Input page firing code clears `[obj+0x268]` before firing.

Implication: firing a transition from a delegate handler or vtable hook requires the transition to exist in the stateflow behavior table — the name must match an exit declared on the `show_hud_options` behavior in `ui_screens.xml` and a node exit in `pause.xml`. Whether a brand-new transition name can be interned at runtime by constructing a struct like the static ones, or only names declared in the XML work, is unknown.

## Descriptor system (AVUI property descriptors)

Layout verified on game DataSource descriptors (size `0x80`, stride `0x80`):

- `+0x00` pointer to self+0x20 (normal case)
- `+0x08` prev descriptor in the owner chain (chain walked from owner `+0x40` head via `+0x08`)
- `+0x10` id (e.g. `0x800033CF`)
- `+0x18` 0
- `+0x20` type pointer `0x4C48AC0` (.rdata)
- `+0x28` flags = 1
- `+0x30`, `+0x38` 0
- `+0x40` **getter** (.text)
- `+0x48` **setter** (.text, or 0 for read-only Options lists)
- `+0x50` 0
- `+0x58` **name** cstring (.rdata)
- `+0x60` value-type object (.data): `0x80BCD70` int/enum (spinner SelectedIndex), `0x80BC1E0` float (slider), `0x80B8B70` bool, `0x8081A60` collection (Options lists), `0x80B9170` for ItemsSource, others for string/object
- `+0x68` **owner type** object (.data)
- `+0x70` 0
- `+0x78` id−1-ish (`0x800033CE` when `+0x10` is `0x800033CF`)

Owner type object: `+0x00` vtable `0x5BDCA48`, `+0x08` small int, `+0x38` base type pointer, `+0x40` property-list head descriptor. All options DataSource owners share vtable `0x5BDCA48`. Setter value convention from earlier platform work: the value dword sits at boxed+0x20. The platform hook API already in `src/platform.cpp` covers this: `FH4PlatformHookVtable(obj, slot, fn)` heap-copies an object's vtable and replaces one slot; `FH4PlatformHookDescriptor(rva, is_setter, fn)` replaces the descriptor getter at `+0x40` or setter at `+0x48` and returns the original (proven for Mods toggle rows). Descriptors are shared with the real Settings HUD page, so any getter/setter swaps for the Mods page must be swapped in and out around the Mods visit.

Chain anomalies to handle when walking: the first-registered descriptor of some owners (Subtitles `0x7EEE580`, RumbleSetting `0x7EB17B0`) has shifted head fields — the prev pointer points at descriptor+8 instead of the descriptor base — but `+0x40` getter, `+0x48` setter, `+0x58` name and `+0x68` owner still hold relative to the true base. Some chains also have a non-property node prepended at the head (e.g. IsPC owner `0x7F0AF00` head `0x7F0C8E0`); its `+0x08` prev link still walks correctly.

Core AVUI types (SpinnerControl type `0x8073260`, CommonListBox type `0x8079370`, ItemsControl owner `0x80AE810`) have heap-mutated descriptor storage; their property chains do not walk with the game-descriptor method. The one core descriptor isolated: `ItemsSource` at `0x80B5410`, owner `0x80AE810`, getter `0x3CE4280`, setter `0x3D10CD0`, name string `0x5BAA7F0`. No core `SelectedIndex` descriptor with that exact name string exists in the dump (the string at `0x5BAB048` is `SelectedIndexChangedEventArgs`); the two `SelectedIndex` descriptors found belong to game viewmodels (`0x7F1CE10` owner `0x7F1B590` get `0x1D73020` set `0x1D988E0`; `0x7F29D40` owner `0x7F27E40` get `0x1DFD900`, no setter — both are PCVideo option-group viewmodels, not the ListBox). SpinnerControl's own SelectedIndex/Label descriptor RVAs remain unknown; the getter thunk `0x3AE7210` is the static handle.

## Descriptor owners and rows per page

Tables below are generated by walking each owner chain head-to-tail and printed in registration order. `—` in the setter column means read-only (Options lists, state flags). Only the HUD table's setters were individually spot-checked against disassembly; the rest come from the same verified layout.

### HUD DataSource owner type `0x7f0ba90` (45 props, head 0x7f0f170, base 0x7f00e10)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f0db70` | CameraAngle | `0x1c62b70` | `0x1c759a0` |
| `0x7f0dbf0` | Map | `0x1c651c0` | `0x1c77580` |
| `0x7f0dc70` | Anna | `0x1c628a0` | `0x1c75750` |
| `0x7f0dcf0` | QuickChat | `0x1c66060` | `0x1c77dd0` |
| `0x7f0dd70` | Timers | `0x1c67980` | `0x1c78a60` |
| `0x7f0ddf0` | WrongWay | `0x1c67ca0` | `0x1c78d90` |
| `0x7f0de70` | NamesOverCars | `0x1c65340` | `0x1c77860` |
| `0x7f0def0` | Speedometer | `0x1c66e30` | `0x1c784b0` |
| `0x7f0df70` | Units | `0x1c67b10` | `0x1c78c20` |
| `0x7f0dff0` | Ghosts | `0x1c639f0` | `0x1c765a0` |
| `0x7f0e070` | RaceFeats | `0x1c66120` | `0x1c77f40` |
| `0x7f0e0f0` | EnableDrivatarLiveries | `0x1c63870` | `0x1c762c0` |
| `0x7f0e170` | EnablePlayerLiveries | `0x1c63930` | `0x1c76430` |
| `0x7f0e1f0` | MinorNotifications | `0x1c65280` | `0x1c776f0` |
| `0x7f0e270` | ActivityInviteNotifications | `0x1c627e0` | `0x1c755e0` |
| `0x7f0e2f0` | CrossPlay | `0x1c63310` | `0x1c75b90` |
| `0x7f0e370` | ShowLeaderboardTimesForAllPlatforms | `0x1c66be0` | `0x1c78340` |
| `0x7f0e3f0` | HUDSafeFrameHorizontal | `0x1c63ab0` | `0x1c76710` |
| `0x7f0e470` | HUDSafeFrameVertical | `0x1c63c60` | `0x1c76910` |
| `0x7f0e4f0` | OnlineFreeroamRewindMode | `0x1c65630` | `0x1c77ab0` |
| `0x7f0e570` | LensEffects | `0x1c64fa0` | `0x1c77330` |
| `0x7f0e5f0` | TelemetryDataOut | `0x1c67480` | `0x1c787f0` |
| `0x7f0e670` | DriftHeadMotion | `0x1c634a0` | `0x1c75d00` |
| `0x7f0e6f0` | DriftHeadMotionStrength | `0x1c637b0` | `0x1c76150` |
| `0x7f0e770` | DriftHeadMotionLookSpeed | `0x1c63560` | `0x1c75e70` |
| `0x7f0e7f0` | DriftHeadMotionRange | `0x1c636f0` | `0x1c75fe0` |
| `0x7f0e870` | HorizonPromoCarLabel | `0x1c63f20` | `0x1c76cd0` |
| `0x7f0e8f0` | HideInactiveMouseOnHUD | `0x1c63dc0` | `0x1c76af0` |
| `0x7f0e970` | TelemetryDataOutAddress | `0x1c672b0` | `0x1c78790` |
| `0x7f0e9f0` | TelemetryDataOutPort | `0x1c67540` | `0x1c78960` |
| `0x7f0ea70` | PartyPrivacy | `0x1c657c0` | `0x1c77c20` |
| `0x7f0eaf0` | OnOffOptions | `0x1c65560` | — |
| `0x7f0eb70` | CameraAngleOptions | `0x1c62ce0` | — |
| `0x7f0ebf0` | SpeedometerOptions | `0x1c66ef0` | — |
| `0x7f0ec70` | UnitsOptions | `0x1c67bd0` | — |
| `0x7f0ecf0` | PartyPrivacyOptions | `0x1c65930` | — |
| `0x7f0ed70` | CrossPlayOptions | `0x1c633d0` | — |
| `0x7f0edf0` | OnlineFreeroamRewindModeOptions | `0x1c656f0` | — |
| `0x7f0ee70` | TelemetryDataOutAddressOptions | `0x1c673b0` | — |
| `0x7f0eef0` | TelemetryDataOutPortOptions | `0x1c67640` | — |
| `0x7f0ef70` | DriftHeadMotionOptions | `0x1c63620` | — |
| `0x7f0eff0` | HorizonPromoCarLabelOptions | `0x1c63fe0` | — |
| `0x7f0f070` | HUDSafeFrameMargin | `0x1c63b70` | `0x1c76880` |
| `0x7f0f0f0` | NormalizedHUDSafeFrameHorizontal | `0x1c65400` | `0x1c779d0` |
| `0x7f0f170` | NormalizedHUDSafeFrameVertical | `0x1c654b0` | `0x1c77a40` |

### Audio DataSource owner type `0x7eee350` (24 props, head 0x7ef1810, base 0x7ee7990)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7ef0c90` | AudioPreset | `0x1aa6b80` | `0x1ab9840` |
| `0x7ef0d10` | MasterGameVolume | `0x1aa8650` | `0x1aba1c0` |
| `0x7ef0d90` | RadioVolume | `0x1aa91d0` | `0x1aba610` |
| `0x7ef0e10` | GrooveVolume | `0x1aa8160` | `0x1aba040` |
| `0x7ef0e90` | SFXVolume | `0x1aa94c0` | `0x1aba730` |
| `0x7ef0f10` | VOVolume | `0x1aaafe0` | `0x1abb690` |
| `0x7ef0f90` | CarVolume | `0x1aa71d0` | `0x1ab9a70` |
| `0x7ef1010` | TireVolume | `0x1aaac30` | `0x1abb510` |
| `0x7ef1090` | PlaybackSystem | `0x1aa8e30` | `0x1aba4f0` |
| `0x7ef1110` | GPSVoice | `0x1aa80a0` | `0x1ab9fe0` |
| `0x7ef1190` | RadioDJ | `0x1aa9110` | `0x1aba5b0` |
| `0x7ef1210` | Horns | `0x1aa82d0` | `0x1aba0a0` |
| `0x7ef1290` | VoiceChatMode | `0x1aab0a0` | `0x1abb6f0` |
| `0x7ef1310` | StreamerMode | `0x1aaa4a0` | `0x1abad30` |
| `0x7ef1390` | AudioPresetOptions | `0x1aa6c40` | — |
| `0x7ef1410` | XboxMusic | `0x1aab390` | `0x1abbb40` |
| `0x7ef1490` | XboxMusicShuffle | `0x1aab500` | `0x1abbb90` |
| `0x7ef1510` | PlaylistsSet | `0x1aa8fa0` | `0x1aba550` |
| `0x7ef1590` | XboxMusicOptions | `0x1aab450` | — |
| `0x7ef1610` | PlaybackSystemOptions | `0x1aa8ef0` | — |
| `0x7ef1690` | OnOffOptions | `0x1aa8c20` | — |
| `0x7ef1710` | OnOffSoloOptions | `0x1aa8cd0` | — |
| `0x7ef1790` | IsXboxMusicEnabled | `0x1aa85b0` | — |
| `0x7ef1810` | VoiceChatModeOptions | `0x1aab160` | — |

### Assist DataSource owner type `0x7eedef0` (21 props, head 0x7ef0830, base 0x7eb2cb0)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eefe30` | MetaDiff | `0x1aa87d0` | `0x1aba330` |
| `0x7eefeb0` | Braking | `0x1aa6da0` | `0x1ab99b0` |
| `0x7eeff30` | Steering | `0x1aa9dd0` | `0x1abab10` |
| `0x7eeffb0` | TotalBonus | `0x1aaadc0` | `0x1abb5c0` |
| `0x7ef0030` | SuggestedLine | `0x1aaaa10` | `0x1abb4b0` |
| `0x7ef00b0` | TractionControl | `0x1aaae70` | `0x1abb630` |
| `0x7ef0130` | StabilityControl | `0x1aa9ae0` | `0x1abaa60` |
| `0x7ef01b0` | Shifting | `0x1aa97e0` | `0x1aba9a0` |
| `0x7ef0230` | DamageFuelWear | `0x1aa7720` | `0x1ab9ce0` |
| `0x7ef02b0` | Rewind | `0x1aa9290` | `0x1aba670` |
| `0x7ef0330` | AIDiff | `0x1aa64f0` | `0x1ab94a0` |
| `0x7ef03b0` | MetaDiffOptions | `0x1aa8890` | — |
| `0x7ef0430` | SuggestedLineOptions | `0x1aaaad0` | — |
| `0x7ef04b0` | BrakingOptions | `0x1aa6e60` | — |
| `0x7ef0530` | SteeringOptions | `0x1aa9f50` | — |
| `0x7ef05b0` | TractionControlOptions | `0x1aaaf30` | — |
| `0x7ef0630` | StabilityControlOptions | `0x1aa9ba0` | — |
| `0x7ef06b0` | ShiftingOptions | `0x1aa98a0` | — |
| `0x7ef0730` | DamageFuelWearOptions | `0x1aa77e0` | — |
| `0x7ef07b0` | RewindOptions | `0x1aa9350` | — |
| `0x7ef0830` | AIDiffOptions | `0x1aa65b0` | — |

### Accessibility DataSource owner type `0x7eed660` (21 props, head 0x7eeef80, base 0x7ecf190)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eee580` | Subtitles | `0x1aaa6f0` | `0x1abb010` |
| `0x7eee600` | SubtitlesTextSize | `0x1aaa950` | `0x1abb340` |
| `0x7eee680` | SubtitlesBackgroundOpacity | `0x1aaa630` | `0x1abaea0` |
| `0x7eee700` | SubtitlesHighlightKeywords | `0x1aaa7b0` | `0x1abb180` |
| `0x7eee780` | ColorblindMode | `0x1aa74e0` | `0x1ab9b70` |
| `0x7eee800` | MinorNotifications | `0x1aa8a00` | `0x1aba380` |
| `0x7eee880` | ActivityInviteNotifications | `0x1aa6870` | `0x1ab9610` |
| `0x7eee900` | ScreenReaderPlatformOverride | `0x1aa9580` | `0x1aba790` |
| `0x7eee980` | VoiceChatTTSPlatformOverride | `0x1aab2d0` | `0x1abb9d0` |
| `0x7eeea00` | VoiceChatSTTPlatformOverride | `0x1aab210` | `0x1abb860` |
| `0x7eeea80` | SubtitlesHighlightKeywordsItem | `0x1aaa870` | `0x1abb2f0` |
| `0x7eeeb00` | OnOffOptions | `0x1aa8ac0` | — |
| `0x7eeeb80` | ColorblindModeOptions | `0x1aa75a0` | — |
| `0x7eeec00` | AccessibilityOverrideOptions | `0x1aa6710` | — |
| `0x7eeec80` | MaxSubtitlesTextSize | `0x1aa8710` | — |
| `0x7eeed00` | MinSubtitlesTextSize | `0x1aa8940` | — |
| `0x7eeed80` | CanOverrideScreenReader | `0x1aa7060` | — |
| `0x7eeee00` | PreviewSubtitlesCommand | `0x1aa9040` | — |
| `0x7eeee80` | CanPreviewSubtitles | `0x1aa7130` | `0x1ab9a00` |
| `0x7eeef00` | CanHighlightKeywords | `0x1aa6fc0` | — |
| `0x7eeef80` | IsAssistOptionsEnabled | `0x1aa8460` | `0x1aba150` |

### Video DataSource owner type `0x7f47980` (11 props, head 0x7f487b0, base 0x7f04730)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f482b0` | Gamma | `0x1fee220` | `0x1ff55c0` |
| `0x7f48330` | Scorpio60HzMode | `0x1feed00` | `0x1ff5cb0` |
| `0x7f483b0` | HDRWhitePoint | `0x1fee450` | `0x1ff5910` |
| `0x7f48430` | HDRBrightness | `0x1fee2e0` | `0x1ff5730` |
| `0x7f484b0` | HDRLogoBrightness | `0x1fee3a0` | `0x1ff58a0` |
| `0x7f48530` | OnOffOptions | `0x1feec50` | — |
| `0x7f485b0` | Scorpio60HzModeOptions | `0x1feedc0` | — |
| `0x7f48630` | IsIE | `0x1feea20` | — |
| `0x7f486b0` | IsHDR | `0x1fee980` | — |
| `0x7f48730` | IsHDRAvailable | `0x1fee8e0` | — |
| `0x7f487b0` | ShowScorpio60HzMode | `0x1feeff0` | — |

### AdvancedController DataSource (wheel/steering) owner type `0x7eed900` (18 props, head 0x7eefba0, base 0x7ecb730)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eef320` | SteeringAxisDeadzone | `0x1aa9d20` | — |
| `0x7eef3a0` | ThrottleDeadzone | `0x1aaab80` | — |
| `0x7eef420` | BrakeDeadzone | `0x1aa6cf0` | — |
| `0x7eef4a0` | ClutchDeadzone | `0x1aa7290` | — |
| `0x7eef520` | HandbrakeDeadzone | `0x1aa8220` | — |
| `0x7eef5a0` | RumbleScale | `0x1aa9400` | `0x1aba6d0` |
| `0x7eef620` | SteeringLinearity | `0x1aa9e90` | `0x1abab60` |
| `0x7eef6a0` | ForceFeedbackScale | `0x1aa7dc0` | `0x1ab9f20` |
| `0x7eef720` | ForceFeedbackUndersteerFactor | `0x1aa7f00` | `0x1ab9f80` |
| `0x7eef7a0` | ForceFeedbackLinearityFactor | `0x1aa7c00` | `0x1ab9ec0` |
| `0x7eef820` | CanChangeSteeringWheelRotationAngle | `0x1aa6f10` | — |
| `0x7eef8a0` | SteeringWheelRotationAngle | `0x1aaa280` | `0x1abac80` |
| `0x7eef920` | SteeringWheelDamperScale | `0x1aaa140` | `0x1abac20` |
| `0x7eef9a0` | SteeringWheelCenterSpringScale | `0x1aaa000` | `0x1ababc0` |
| `0x7eefa20` | ForceFeedbackInvert | `0x1aa7ac0` | `0x1ab9e70` |
| `0x7eefaa0` | SteeringWheelSteeringSensitivity | `0x1aaa360` | `0x1abacd0` |
| `0x7eefb20` | OnOffOptions | `0x1aa8b70` | — |
| `0x7eefba0` | ANNATelemetryTTSOptions | `0x1aa6660` | — |

### AdvancedController (rumble/invert) owner type `0x7eaed60` (9 props, head 0x7eb1bb0, base 0x7ea7080)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eb17b0` | RumbleSetting | `0x1880bd0` | `0x188a0a0` |
| `0x7eb1830` | InvertGearUpDown | `0x187e9b0` | `0x18899d0` |
| `0x7eb18b0` | InvertHandbrakeClutch | `0x187eb10` | `0x1889a20` |
| `0x7eb1930` | InvertCameraLookBack | `0x187e8f0` | `0x1889980` |
| `0x7eb19b0` | InvertAnnaTelemetry | `0x187e830` | `0x1889930` |
| `0x7eb1a30` | InvertHornPhotoMode | `0x187ebd0` | `0x1889a70` |
| `0x7eb1ab0` | InvertVerticalCamera | `0x187ec90` | `0x1889ac0` |
| `0x7eb1b30` | OnOffOptions | `0x1880300` | — |
| `0x7eb1bb0` | ANNATelemetryTTSOptions | `0x187d330` | — |

### AdvancedController page owner type `0x7eed7c0` (4 props, head 0x7eefda0, base 0x7e9a1a0)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eefc20` | AdvancedControllerOptionsDataSource | `0x1aa6930` | — |
| `0x7eefca0` | ControllerOptionsDataSource | `0x1aa7650` | — |
| `0x7eefd20` | IsProfileDefault | `0x1aa8500` | — |
| `0x7eefda0` | InvertHandbrakeLabel | `0x1aa8390` | `0x1aba100` |

### PCVideo page owner type `0x7f1c600` (4 props, head 0x7f23440, base 0x7ec46f0)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f232c0` | ShouldShowSelectButton | `0x1d73310` | — |
| `0x7f23340` | UseDynamicOptimization | `0x1d74810` | — |
| `0x7f233c0` | BasicOptions | `0x1d6b9c0` | — |
| `0x7f23440` | AdvancedOptions | `0x1d6b530` | — |

### Input page type owner type `0x7f0c010` (10 props, head 0x7f0fa70, base 0x7f049b0)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f0f5f0` | Categories | `0x1c62db0` | — |
| `0x7f0f670` | ShouldShowRemapButton | `0x1c66a80` | — |
| `0x7f0f6f0` | ShouldShowResetToDefaultButton | `0x1c66b30` | — |
| `0x7f0f770` | ShouldShowClearProfileButton | `0x1c669d0` | — |
| `0x7f0f7f0` | ChangesMadeInThisTab | `0x1c62e80` | — |
| `0x7f0f870` | TestPackageMessage | `0x1c678b0` | — |
| `0x7f0f8f0` | ProfileSpinnerPreviewPrevSel | `0x1c65f90` | — |
| `0x7f0f970` | ProfileSpinnerPreviewNextSel | `0x1c65ec0` | — |
| `0x7f0f9f0` | ProfileSpinnerKeyboardFocusGained | `0x1c65d20` | — |
| `0x7f0fa70` | ProfileSpinnerKeyboardFocusLost | `0x1c65df0` | — |

### PauseOptionsMenu page type owner type `0x7f1c420` (3 props, head 0x7f22ec0, base 0x7ec50f0)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f22dc0` | CanLocalPlayerAcceptHeadToHeadChallenges | `0x1d6bce0` | `0x1d97060` |
| `0x7f22e40` | HeadToHeadChallengeMeToggleCommand | `0x1d6f160` | — |
| `0x7f22ec0` | IsSteamEnabled | `0x1d6fa40` | `0x1d97d80` |

### HUD page type owner type `0x7f0bb30` (0 props, head None, base 0x7f01580)

| descriptor | property | getter | setter |
|---|---|---|---|

### Audio page type owner type `0x7eee3f0` (0 props, head None, base 0x7eb3ed0)

| descriptor | property | getter | setter |
|---|---|---|---|

### Assist page type owner type `0x7eede50` (0 props, head None, base 0x7ee88d0)

| descriptor | property | getter | setter |
|---|---|---|---|

### Accessibility page type owner type `0x7eed5a0` (2 props, head 0x7eef1a0, base 0x7e8b000)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7eef120` | AllowBack | `0x1aa6a00` | `0x1ab9780` |
| `0x7eef1a0` | ForceBackgroundBlur | `0x1aa7a10` | `0x1ab9e00` |

### Video page type owner type `0x7f478e0` (4 props, head 0x7f489b0, base 0x7f2c980)

| descriptor | property | getter | setter |
|---|---|---|---|
| `0x7f48830` | ShowLanguageSelect | `0x1feef40` | `0x1ff5e70` |
| `0x7f488b0` | SelectedItem | `0x1feee70` | `0x1ff5e20` |
| `0x7f48930` | AccessibilityCommand | `0x1fedd40` | `0x1ff5480` |
| `0x7f489b0` | AcceptCommand | `0x1fedc70` | `0x1ff5430` |

### Pages without fixed row descriptors

- **PC Video** is data-driven: rows come from `BasicOptions.Options` / `AdvancedOptions.CurrentOptions.Options` collections, not fixed descriptors. Page owner `0x7F1C600` (table above): BasicOptions `0x7F233C0` get `0x1D6B9C0`, AdvancedOptions `0x7F23440` get `0x1D6B530`, UseDynamicOptimization `0x7F23340` get `0x1D74810`, ShouldShowSelectButton `0x7F232C0` get `0x1D73310`. ChangesMadeInThisTab descriptor `0x7F0F7F0`, owner `0x7F0C010` (the Input page type — shared options-page state).
- **Input** is data-driven the same way (Categories/Profiles/Options/Selection collections). Profiles descriptor `0x7EBE260`, owner `0x7EBB550`, get `0x18F67E0`; Selection candidate `0x7EBE700`, owner `0x7EBBCF0`; Options has many candidate descriptors (e.g. `0x7EBE380`, owner `0x7EBB690`) and Categories has 14 candidates — the correct owners were not isolated. Input page type `0x7F0C010` table above.
- **Advanced Controller** has two DataSource owners: the wheel/steering owner `0x7EED900` and the rumble/invert owner `0x7EAED60` (tables above), reached from the page through `AdvancedControllerOptionsDataSource` descriptor `0x7EEFC20` (owner `0x7EED7C0`, get `0x1AA6930`) and `ControllerOptionsDataSource` `0x7EEFCA0` (get `0x1AA7650`). `MouseFreeLook` is bound in the XAML but no descriptor or exact name string exists in the dump (checked ASCII and wide) — unknown how that row binds.
- **PauseOptionsMenu / game options**: page type `0x7F1C420` (table above); the pause owner type from earlier work is `0x7F1C2E0` with QuickChatCommand descriptor base `0x7F209F0` (getter `+0x40`, name `+0x58`, next `+0x08`). Tile commands are delegate-bound in page code (wiring sites listed under transition structs), not row descriptors.
- **HUD base type** `0x7F00E10` props: EventViewModel `0x7F02D70` get `0x1BD2C10`; TotalEventCount `0x7F02DF0` get `0x1BD5020`; ShowRankData `0x7F02E70` get `0x1BD4570` set `0x1BE0470`.
- **IsPC** lives on a shared UI state owner `0x7F0AF00` (base `0x7EF2620`): IsPC `0x7F0C560` get `0x1C64910` set `0x1C76FF0`, alongside IsInitialized, IsControllerActiveInput, SceneEnum, ActiveTrack, ShowUICommand, IsUIVisible, IsInWhitespace, InPreRaceFlow, IsInPauseFlow, InSplash, AreTokensEnabled, IsE3Sled, IsE3BCD, IsE3 `0x7F0C160` get `0x1C64460`.

## Proposed design for A-opens-per-mod-page

1. **Stateflow**: in the mediapc `ui_screens.xml`, add a new exit (e.g. `mod_settings`) plus matching behavior transition to `show_hud_options`, and an `enterback` entry. In mediapc `pause.xml` `my_profile_flow`, wire `hud_options` exit `mod_settings` to a new node holding another options page state, whose `back` exit targets `hud_options.enterback`. This copies the `_show_input_options -> _show_advanced_controller_options` shape exactly, including the return-to-`enterback` convention.
2. **Which page hosts the submenu**: reusing `show_hud_options` itself means the descriptor/XAML swap must flip to the per-mod set before re-entry and flip back on Back, and the two stacked HUD pages share descriptors — workable only with careful swap-in/out around the transition, same discipline the Mods page already needs against the real Settings HUD page. Using a different leaf page (audio is the cleanest: fixed spinner rows, `OptionsList` + `FirstItem`, slot 148 focuses FirstItem, DataSource owner `0x7EEE350` with 24 props) gives a distinct XAML file and descriptor owner set to repurpose, at the cost of that page's real function while the Mods flow is open — the same trade-off already accepted for HUD. Audio's slot 176 also stores OptionsList at `page+0x400`, which helps selection reads. Assist and accessibility are alternatives; accessibility's flow wrapper (`accessibility_settings_flow` + colorblind reload node) makes it the worst host. Video has only 11 props and HDR gating; PCVideo/Input are data-driven and much harder to repurpose; Advanced has two lists and two DataSources.
3. **Catching A**: hook slot 182 (`+0x5B0`) on the HUD page instance via `FH4PlatformHookVtable` (heap vtable copy, no code patching — Arxan-safe). First build only logs `(action_id, pressed)` so the Accept id is learned from one run; then, on Accept-press while the Mods list is showing, record which mod row is selected and fire the new transition with the standard pattern (`0x3AD9570(page, &name)` when `page+0x280 != 0`). Back needs no work: slot 164 already fires `back`, and the stateflow wiring returns to the list.
4. **Knowing the selected row**: three candidates, in order of preference. (a) Track focus through the descriptor getter/setter hooks the platform already installs on mod rows — the row whose getter the description panel last pulled, or whose setter last fired, is a proxy, but focus without a toggle may not touch either. (b) FindName `"OptionsList"` via `0x3BEA230` at Accept time and read the list's SelectedIndex/SelectedItem through the AVUI property system (`0x3C7D260`) — blocked on finding the core descriptor, which is heap-mutated in the dump and may only be findable at runtime by walking the list object's type. (c) Read the focused element from the AVUI focus system and map the SpinnerControl back to its bound property. Which of these actually works is the main runtime unknown after the Accept action id.
5. **Per-mod rows** then bind to the host page's descriptors exactly like the current Mods toggles bind to HUD descriptors: collapse excess rows in the host XAML, swap getter/setter pairs in/out around the visit, never delete rows.

## Unknowns

1. The Accept action id delivered to slot 182, and whether slot 182 receives Accept at all (it is proven only for the Back action `0xF423F`). Slot 162's event semantics are likewise unproven; Hud inherits its ret stub.
2. Which routed event or command pressing A generates on a focused SpinnerControl/ListBox item, if any.
3. CommonListBox internal selection field offset and SelectedIndex/SelectedItem descriptor RVAs (core AVUI heap-mutated storage). How to read the currently selected mod row from native code is not solved statically.
4. SpinnerControl SelectedIndex/Label descriptor RVAs (exact name strings not present as descriptors; getter thunk `0x3AE7210` is the handle).
5. Whether a brand-new transition name can be interned at runtime by constructing a `0x38` struct like the static ones, or only names declared in the stateflow XML work; and whether mediapc stateflow overrides can add a new exit to `show_hud_options` plus a new node in `my_profile_flow` without breaking the flow. Stateflow override itself is proven for the Mods tile route; adding exits/nodes is not.
6. Whether re-entering `hud_options` for the submenu (or returning via a new `enterback` entry) preserves selection and descriptor swaps cleanly.
7. `MouseFreeLook` descriptor (XAML binding exists, nothing found in the dump).
8. Correct descriptor owners for Input Categories/Options rows (data-driven page, multiple candidates).
9. Exact semantics of page slots 177, 178, 192–195 and page fields `+0x210`, `+0x334`, `+0x340`, `+0x3F8`, `+0x408`.
10. Event descriptor names for the Spinner Prev/Next delegates (heap-mutated); `PrevSelectCommand`/`NextSelectCommand` strings are the only static trace.

## 4.8.0 OWN Mods page (Tier B implemented, runtime unproven)

Audit verdict: new behavior/XAML/stateflow alone insufficient; scene chosen
by enum id in behavior B-factory, id->type map 0x1777F60/0x1773F20.
Implemented in platform register_own_mods_page (early mediapc thread):
own AVUI type ModsOptions (copy HUD type 0x7F0BB30, name+0x90, factory
+0x70 own wrapper around HUD factory 0x1C4FC90 with heap vtable slot3
returning own type, register 0x3B64EB0), scene id 1000 inserted,
behavior UIPageModsOptions (entry init 0x3FC5A80 kind4 id 0x80000FFF,
register 0x3FC87C0/0x3FC82E0, type obj 0x4004030, A obj HUD vtbl
0x52BBA58 attach 0x3FFCB50, B obj own vtbl copy HUD 0x52A23F8 slot1 own
factory scene 1000 attach 0x3FFC030), transitions mods_page under tiled
type 0x7F1C2E0 and back under own type via static-init sequence
0x177BED0/0x1A94580/0x17706B0/0x1A955F0. Own scene A_ModsOptions.xaml
(x:Class ForzaUI.A_ModsOptions), state show_mods_options, pause exit
mods_page -> mods_options node, back -> pause_menu.enterback.
A_HUDOptions.xaml override deleted; descriptors restored on close.
EXTRAS UNAVAILABLE cause: cloned extras_list struct runtime id +0x08.
Unknowns: scene manager id>453, mediapc new XAML enumeration, registration
timing vs stateflow parse, type/behavior registration post-init safety.

## 4.8.1 Mods tile crash -> 4.8.2 fix

Log stopped at `raise_all: no DataSource captured yet`, before any
transition log: crash inside find_mods_transition. Cause: transition
name at struct+0x10 is MSVC std::string (SSO inline, len+0x20,
cap+0x28; dump: hud struct 0x73B26A8 inline "hud", len 3 cap 15),
4.8.1 strcmp'd inline bytes as char*. 4.8.2 parses SSO/heap string
properly, guards registry/head/vector/struct/name with IsBadReadPtr,
logs walk/vec/candidates. Registration timing from 4.8.1 log: gate
open 5125ms, own type/scene/behavior/transitions registered before
mods loaded; stateflow files written earlier same startup.

## 4.8.4 won't start -> 4.8.5 safe early registration
4.8.4 platform.log stopped after mediapc-gen-end, no own-early line:
calling registry getter 0x3FC82E0 early races its MSVC thread-safe
static (guard 0x80D2E30, object 0x80D2E20) with main thread.
4.8.5: no game calls while waiting; poll guard==-1 && head nonzero,
then register directly on static object via 0x3FC87C0, entry init
replicated with memset. Log each step; 24s timeout = skip vanilla.

## 4.8.6 invisible -> 4.8.7 fix
Log: early behavior registered 01:55:59, A/B gate 01:56:03, transition
executed 01:56:45, own behavior/page factory never ran. Root cause
(dump audit): stateflow parse constructs behavior instance at parse
(0x4127970 -> 0x4121DF0 -> create 0x2401160/0x2401280); first gate is
is-a walk of entry+0 base list, ours was null (vanilla HUD entry+0 ->
{0, GameStateBehavior entry 0x7E806E8, type_obj}), so behavior dropped
permanently. A/B gated attach was second sufficient cause if parse fell
in window. 4.8.7: base node set, A/B attached immediately in early
registration, entry id 0 (0x80000FFF collided), factory wrap uses own
entry, gate only waits HUD type init for own type/scene/transitions.

## 4.8.7 startup crash -> 4.8.8 fix (full audit)
Two proven bugs: (1) B factory wrap object vtable was 0x530BB90 (garbage
slots), vanilla HUD wrap 0x2668990 sets 0x52B7A90; factory runs at
stateflow parse, vt[2] call crashed startup. (2) register_transition
insert 0x17706B0 takes FIVE args, 5th stack arg is the new tree node
(vanilla 0x15D750 mov [rsp+0x20],rax); omitting it linked stack garbage
(the tiled node, log node_key=tiled type) into the transition registry
tree, corrupting it; back pushed into tiled vector. 4.8.8: both fixed,
node_key guard before push, crash filter installed at DllMain with RVA,
B factory ENTER log. Everything else verified vs dump: entry/base_node,
A/B attach, type copy/register, scene map, transition vt, stateflow, XAML.
