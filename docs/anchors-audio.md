# FH4 audio anchors: LetEmRoar + AntiLag (static, dump RVA=offset)

## FMOD: statically linked, no IAT
- No fmod DLL in PE imports (import dir RVA 0x8815000; DLLs include dinput8/xinput/bink2, no FMOD).
  FMOD low-level + Studio are statically linked into the exe.
- FMOD API name strings (error/logging table): System::createSound 0x5D0E1D8,
  System::createStream 0x5D0E1F0, System::createDSPByType 0x5D0E220,
  System::playSound 0x5D0E258, System::playDSP 0x5D0E270,
  ChannelControl::addDSP 0x5D0EA88, DSP::setParameterFloat 0x5D0E630.
  Source paths e:\p4\sunrise\external\fmod\... confirm static FMOD.
- createSound wrapper candidate: function containing lea r9,"System::createSound"
  at 0x42A918B; it calls 0x42B7630 then 0x42B32A0 (internal create), logs on error
  via 0x42B1B90. This is the FMOD System::createSound implementation/wrapper area
  (~0x42A91xx). playSound equivalent not isolated; same FMOD code region 0x42xxxx.
- Route: no IAT to hook. Options: (1) call FMOD functions directly by RVA once
  System object located; (2) vtable/data hooks on game audio objects that own
  channel groups; (3) DSP insertion via ChannelControl::addDSP equivalent RVA.
  Inline patching FMOD entry points is code patching: not used.

## Backfire / pops (AntiLag, LetEmRoar)
- DB table BackfireLevels(ExhaustLevel, CamLevel, BackfireLevel), 16 rows:
  exhaust 0..3 x cam 0..3 -> backfire 0..2. SQL route can raise/lower pops
  per upgrade level with plain UPDATE via add_sql. Proven schema in decrypted gamedb.
- Query string: "SELECT BackfireLevel FROM BackfireLevels WHERE ExhaustLevel=%d AND CamLevel=%d"
  RVA 0x55015B0, lea xref 0x3048764; result column "BackfireLevel" 0x5501600 xref 0x30487C4.
  Caller reads part levels from car struct: [rdi+rcx*4+0x7C58] at 0x304872F/0x3048739
  (part level array indexed by enum), executes via CDatabase vtable +0x48 at 0x3048793.
  So exhaust/cam levels live in a per-car int array at car+0x7C58 (index scaling unproven).
- Exhaust locators: "carLocator_Exhaust_%03d" RVA 0x5500980, xref 0x3088E16
  (flame/pop position source).
- No "flame"/"anti-lag" strings in exe. Pop/flame triggering function not isolated.

## Boost / turbo data
- "TurboRPM" string RVA 0x552D518 (telemetry/parameter name cluster with Doppler etc.).
- Boost parameter strings cluster around 0x55015xx / 0x552Dxxx (audio parameter names).
- Turbo upgrade tables are SQL (List_Upgrade* turbo families, see upgrade bridge doc);
  AntiLag upgrade row = Race turbo clone + price via add_sql.
- Live boost pressure field / turbo state struct: not isolated statically.
  FH3 probe approach (record physics objects) equivalent needed, or descriptor
  search for Boost telemetry property.

## Car upgrade level reading (LetEmRoar)
- Part level array candidate car+0x7C58 (above), indexed by part enum.
- Garage fitted parts are SQL columns (Career_Garage slot columns); platform can
  read fitted exhaust/intake/turbo part ids via add_sql SELECT? Exec results are
  not read back by current add_sql; needs result-reading extension or car struct read.
- Engine sound banks: PG_*/GS_* naming from FH3 not verified in FH4 dump strings;
  bank tier table must be regenerated from FH4 audio files (method-22 decrypt route).

## Unknowns
- FMOD System object global, Studio system/event player vtables, channel group ownership.
- playSound wrapper RVA, granular synth PCM callback equivalent.
- Live boost/turbo state, pop trigger, flame emitter call.
- Car struct base identification (player car pointer chain) for +0x7C58 array.
- Whether BackfireLevels UPDATE takes effect without car reload (timing).
