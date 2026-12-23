# OSF Animation

SFSE plugin - the **engine** of **OSF**, a scene framework for Starfield (NAFSF playback lineage). It hosts native playback, sync, the shared clock, anchoring, a clip/pack registry, and the **scene runtime** (graphs of nodes with cues/actions/callbacks/navigation). The engine stays
**content-neutral**: it provides policy *mechanisms* (control/camera lock, fade, equipment-strip,
voice/sound, camera hold).

The current release is **2.2.0**: motion schema 2 global nodes, scene ABI 2.0,
services ABI 1.1 (compatible with 1.0 clients), catalog schema 1 and compact provider input 1. The unpublished 1.5 baseline
was superseded. Published 1.4 content and clients have a bounded boundary adapter; see
`docs/V2_MIGRATION.md#published-14-compatibility` (asynchronous admission remains, live compatibility is unqualified). Use `docs/V2_MIGRATION.md` and `docs/internal/RELEASE_2.0.0_ACCEPTANCE.md` for the
implemented contract and candidate-specific evidence; dated design/profiling records are historical.

Keep player and mod-author guides in `docs/`. Engine design notes and release workflows belong in `docs/internal/`.

## Build

- **Native (C++/DLL):** build both DLLs + deploy with `xmake` (mode `releasedbg` — `xmake f -m releasedbg`,
  then `xmake`). This is the only thing an agent compiles.
- **Tests:** `xmake test` builds and runs the engine-free C++ suites (profiler core, shared preparation/rollback, actor-state ownership/reconciliation, persistence broker, player composition, hook teardown, world reset,
  native scene-event callbacks, browser/engine API boundary, generated GLTF/GLB/gzip import fixtures,
  synthetic AF/rig/BA2 fixtures, playback session transitions/marks, frame clock/clip specs, clip-duration cache, additive pose math, orbit camera/input routing, shared scene launcher, sound registry, scene registry — the registry pair run from
  `test/fixtures`; the scene registry suite also exercises the production catalog builder). Run it after
  native changes; exit code is the failure count. The view has its own suite:
  `npm --prefix extensions/browser/ui run verify` (typecheck + build + vitest).
- **Release suite:** `pwsh -NoProfile -File tools/test-release.ps1 -Interactive` runs the full suite including the
  disposable game scenario. `-Offline` explicitly omits the game; `-Plan` is read-only.
- **Smoke bench:** `pwsh -NoProfile -File tools/test-smoke.ps1` builds production, tests native/browser,
  and checks release archives with retained evidence. `-RunGame -Interactive` adds the sibling harness's private
  Animation scenario (71 live assertions). `-Hosts Deployed` tests the currently deployed UI/Settings
  hosts; the default uses the pinned releases. `-Plan` is read-only. Runtime instrumentation requires `--animation_smoke=y`,
  defaults off, and must never be deployed to the normal mod or packaged. The bench uses separate
  `build/smoke-native` output and restores production configuration. See `docs/internal/SMOKE_TESTING.md`.
- **Profiling:** `pwsh -NoProfile -File tools/profiling/Build-ProfilingOverride.ps1` builds the development-only
  profiler (`--profiling=y`, output `build/profile`) and deploys only its DLL/PDB to the separate MO2 mod
  `OSF Animation Profiling`, then restores production configuration. Never deploy it to the normal mod or
  package it (the `OSFAnimationProfilingBuild` marker is rejected). Production stays `--profiling=n`; every
  scripted `xmake f` passes it. Instrument only through `shared/Profiling/Profile.h` macros (no-ops in
  production). Commands: `tools/profiling/Invoke-Profiler.ps1`; results: `Show-ProfileStats.ps1`. See
  `docs/internal/PROFILING.md`.
- **UI build:** `extensions/browser/ui` uses a local Vite/Octane build. Run `npm ci`
  there before UI scripts. The retired OSF UI authoring CLI is no longer required.
- **UI / Settings SDKs:** vendored from *released* tags, never a sibling's working tree:
  `OSF UI/sdk/OSFUI.h` + `osfui.d.ts` (UI v2.0.0, native API 2.0) and
  `OSF Settings/sdk/OSFSettings{,_Diagnostics}.h` (Settings v1.3.1, native API 1.1).
  Re-vendor with `git show <tag>:sdk/<file>`.
  The UI API has no readiness callback: the view fetches its data on document init, and retained
  preferences go out via `SetState` immediately. OSF UI renders views; OSF Settings owns engine values,
  hotkeys, launchers, and issues. Browser saves its preferences separately. The engine schema ships
  under `dist/SFSE/Plugins/OSF/Settings/schemas`.
- **Release archive:** `packaging\build-archive.ps1` (build → stage FOMOD → verify → zip; see
  `docs/internal/PACKAGING.md`). Output: `packaging\out\OSF Animation v<version>.zip`.
  Packaging uses private staging, never MO2. `-SkipBuild` requires a current build receipt;
  PSC/PEX freshness and compiled native signatures must match. `-ResultPath` identifies
  the verified ZIP manifest. Ordinary `xmake` remains the build-and-deploy workflow.
- **Papyrus (`dist/Scripts/Source/*.psc` → `*.pex`): recompile after editing a `.psc`, THEN `xmake`
  to deploy the fresh `.pex`.** A stale `.pex` (source edited but not recompiled) makes any new/changed
  native fail to bind at link time — e.g. `error: Native static function X could find no matching
  static function on linked type OSF. Function will not be bound.` Compile with the CK Papyrus
  compiler (`OSFTypes.psc` sits in the import path so `OSFTypes:*` signatures resolve):
  ```powershell
  # Canonical invocation; keep it aligned with .vscode/tasks.json and the packager.
  & "C:\Program Files (x86)\Steam\steamapps\common\Starfield\Tools\Papyrus Compiler\PapyrusCompiler.exe" `
    "dist\Scripts\Source" `
    -i="dist\Scripts\Source;C:\Modding\Starfield\PapyrusSource" `
    -o="dist\Scripts" -f="C:\Modding\Starfield\PapyrusSource\Starfield_Papyrus_Flags.flg" -all
  ```
  Output lands in `dist/Scripts/*.pex`; `xmake` copies it into `MO2/mods/OSF Animation/Scripts/`.
  Never edit base/vanilla Papyrus sources under `PapyrusSource/` — it is a read-only import path.

## Architecture

Each entry: **system** (`path`) — role.

### Layer A - core playback
- **GLTFImport** (`src/Serialization/GLTFImport.*`) — fastgltf 0.9 → ozz skeleton + runtime anim;
  handles NAF gzip GLBs; process-wide import cache cleared by `ReloadPacks()`. No CLSF dep.
- **AFImport** (`src/Serialization/AFImport.*`) — Starfield engine-native `.af` + `skeleton.rig` → ozz
  skeleton + runtime anim (same output shape as GLTFImport, so it plays through Graph). Decodes the
  quantized rest-relative tracks (ported from CALUMI) and re-bases to absolute local (`local = bind ∘
  track`); lets the ozz path source `.af`/vanilla content with full clock/sync. Rig bytes come via a
  caller-supplied provider (GraphManager: loose file, else read from the game BA2 via `Util::Ba2`),
  fetched once per session. No CLSF dep; offline test: `osf-af-import-test <clip.af> <skeleton.rig|@ba2>`.
- **Ba2** (`src/Util/Ba2.*`) — minimal Starfield BA2 "GNRL" reader (header + records + name table,
  zlib); pulls one file (the human `skeleton.rig`) out of the base archives so OSF ships no vanilla
  asset. Ported from glb2af `ba2extract.py`; texture (DX10) archives skipped.
- **Clip durations** (`src/Serialization/ClipDurations.*`, `ClipDurationProbe.*`) — playback records
  decoded durations in memory only. The public services API exposes a memory snapshot and synchronous
  single-clip probing without registry traversal, workers, or cache IO. The optional Browser addon owns
  `extensions/browser/src/Serialization/ClipDurationCache.*`: scan scheduling/coalescing, pruning,
  and version-1 `OSF/clip-durations.json` persistence. It never writes cached values into the engine.
- **Graph** (`src/Animation/Graph.*`) — per-actor sampler/stamper across two hooks: `Sample()`
  (advances time/stage, keeps rig binding warm) + `StampPose()` (samples ozz pose ONCE/frame, writes
  engine flat rig buffers, NiTransform ROW layout — do NOT transpose).
- **GraphManager** (`src/Animation/GraphManager.*`) — graph map keyed on `TESObjectREFR*`; 
  owns the vtable hooks (`AnimationHooks.*`): `BGSModelNode::Update` at plugin load, `AnimationManager::Update` and
  `BSFadeNode::Update` at `kPostPostDataLoad`. The free-fly camera hooks install at plugin load. SHiFT needs exactly
  this order; do not move them. `PlaySynchronized` is the shared playback entry. `StopAll` drops all state on load (releases the persistent AI-driven flag).
  Compose-root pin + cull-sphere + BSFadeNode fade suppression live in `Hook_ModelNodeUpdate`
- **FrameClock** (`src/Animation/FrameClock.h`) — owner-token clock so subdivided updates advance 1×/ frame; defines `SyncGroup`.
- **Frame maintenance** (`src/Maintenance/FrameMaintenance.*`, `src/Util/NativeMainThreadQueue.*`) — hooks Main's normal frame-update call at `99488+0x2D6` (target `99406`, cadence and pause/resume verified in-game on 1.16.244), running after the original. Reduced loading updates bypass this call. Drains one finite FIFO command batch, then ticks camera, fade, subtitles, and graph maintenance. Worker producers use `NativeMainThreadQueue::Post`; related playback marks/end commands use `PostBatch`. Posts made during a drain wait for the next update. Anchored NPC animation-driven flags are maintained once per game frame here, with save-window suppression. Sampling and stamping remain in their animation hooks.
- **PlaybackSession** (`src/Animation/Scene.*`) — pure Layer-A: shared clock + participant graphs + anchor +
  per-stage {files, placements, timer, loops, blend}. Auto-advances on timer/loop-target.
- **Player/Camera locks** (`src/Player/PlayerInputLockService.*`, `src/Camera/CameraService.*`) —
  standalone locks (input-disable + AI-driven + third-person hold).
  Engaged **by default at scene start when the player is a participant** (the runtime calls
  `EngageDefaultPlayerInputLock`; a scene opts out with `playerInputLock:false`), and also by the explicit
  `osf.control.lock` action. Ref-counted per scene, ledger-tracked so it auto-releases on any end.
- **Papyrus** (`src/Papyrus/OSFScript.*`) — natives bound via the `GameVM::Ctor` `BindEverythingToScript` hook on every VM rebuild (initial bind deferred to `kPostDataLoad` if `OSFTypes` isn't readable yet).
- **Save-safety** (`src/Serialization/SaveSafety.*`) — `GraphManager::StopAll` drops ALL scene/graph
  state on a world-replacing load or reset (`SaveLoadEvent` begin/exit-save sink + `GameResetEvent` pre-teardown sink + `TESLoadGameEvent` backstop).
- **Shared persistence** (`src/API/OSFPersistenceAPI.h`, `src/Serialization/Persistence{Broker,Host}.*`) —
  public C ABI for per-plugin record streams in one atomic `.osf` sidecar (`OSFP` container); deterministic/bounded broker, load remap/delete forwarding, save/load/delete hooks, and internal `OSFA` client. See `docs/PERSISTENCE_API.md`.
- **Startup** (`src/main.cpp`) — logs game-version vs RE build, loads packs+scenes+sound pools, inits
  SoundService + applies `Settings`, registers the runtime with GraphManager, emits a feature report.
- **Profiler** (`shared/Profiling/*`, `src/Profiling/ProfilerHost.*`, development-only) — engine-free core:
  scope registry, per-thread aggregates (owner-cleared on reset), sequence-locked per-thread trace rings,
  per-frame OSF time from the frame hook, allocation counting via replaced global `operator new`, and
  stats JSON + gzipped Chrome-trace dumps. The host (profiling build only) owns the profiles folder,
  `command.json`/`status.json`, auto-dumps at scene end and world reset, and `[Profile]` logging.

### Layer B - scene runtime
- **SceneLauncher** (`src/Scene/SceneLauncher.*`) — shared registered-scene launch path for Papyrus,
  native API, and matchmaking: cast validation, stage selection, anchor resolution, runtime dispatch,
  and optional post-start speed. Adapters retain compatibility choices: Papyrus rejects out-of-range
  segment indices and keeps authored speed; native starts fall back to segment zero and may override speed.
  Matchmade starts use the picked cast order, segment zero and authored speed. Runtime retains role binding,
  role filters, admission, playback, and lifecycle ownership. Ad-hoc plans still use `StartFromPlan`.
- **ContentRegistry** (`src/Registry/ContentRegistry.*`) - loads the unified `*.osf.json` scene defs (nodes +
  edges + roles + loop/timer + cue/action/sound/camera tracks) + validation (`GetSceneLoadErrors`).
  Each load also publishes a **per-file import record** in the snapshot (`ContentFileStats` / `FileStats()`):
  one per discovered file *including files that contributed nothing*, carrying counts, size, parse time
  and the load problems attributed to it (`ProblemSink` pairs every problem line with its owning file, so
  attribution never depends on parsing the message text). `LoadErrors()` is unchanged. The browser's
  IMPORTS panel is the consumer, over `osf.animation.imports.get`. Also
  carries `playerInputLock` defaults (file → node); automatic equipment policy belongs to Intimacy. A multi-node
  file's top-level `roles` is read by JSON type: an ARRAY is a default cast inherited by nodes omitting
  `roles`; an OBJECT is a file-local registry of reusable role TEMPLATES that node `roles` entries
  reference by exact id — either a bare string (copy as-is) or an `{ "id", ...overrides }` object
  (JSON-merge-patch over the template: scalars replace, filters/offset/equip merge by key, arrays
  replace, null removes; `gender`/`filters.gender` aliased so one override drops the other path),
  mixed freely with inline objects. A template omitting `name` defaults it to the id; a registry is
  NOT a default cast — omitted `roles` still infers. Templates validate at file load (malformed
  rejects the file); unknown/empty/non-string `id`s or duplicate EXPLICIT names reject only the
  scene. Automatic (template-derived) names are numbered past collisions — `["m","m","f"]` →
  m, m2, f — while explicit names are kept exactly and reserved first. The `sound`
  lane also accepts a ladder-sugar OBJECT `{ role?, spec, repeat?, marks }` (shared defaults that expand
  to one entry per mark, appending each mark's tag(s) to the base `spec`). `marks` is either GROUPED —
  `{ "low":[0.1,0.3], "loud":[0.8] }` (key = tag(s) to append, value = positions; terse for repeated
  tiers) — or an ARRAY of `[at, tag…]` pairs / bare `at` / `{ at, … }` overrides (ordered, heterogeneous).
- **SoundRegistry** (`src/Registry/SoundRegistry.*`) — loads tagged sound pools from
  `Data/OSF/**/*.sounds.json` (`{ schema, pools:[{ name?, tags[], clips[] }] }`). A `sound`/`osf.voice.play`
  spec starting with `$` is a pool query (`$tag,tag,…`, all-of); the runtime resolves it to ONE clip by
  weighted-random AT FIRE TIME (`SceneRuntime::PlaySound`), so a per-loop/repeated cue re-rolls (the
  per-hit variation a single literal path can't give). A `{gender}` token in the query is substituted
  from the role actor (`male`/`female` via `Matchmaking::ActorGenderTag`; empty→the tag drops out, i.e.
  any gender), so one spec like `$seduce,{gender},moan,loud` plays the matching-gender pool. Plain specs
  stay literal. Content-neutral; reloaded by `ReloadPacks`.
- **SceneRuntime** (`src/Scene/SceneRuntime.*`) - generational handle table, lifecycle (`Fire`), navigation, timed-mark decode (`OnTimedMarks`, lane-ordered action→camera→sound→cue)
  `osf.*` action dispatch (`RunAction`), and the **per-handle undo ledger** (reverses every reversible
  mechanism in reverse order, once, idempotently, on ANY termination). Talks to Layer A only via its public surface, to Layer C via services.
  **Scene-start defaults**: input lock applies after admission (opt out `playerInputLock:false`).
  Current-format playback does not automatically strip, clear held items or select gear. Registered schema-1 scenes honor the published apparel and registered-gear policies during preparation. Explicit authored
  equipment and consumer requests are prepared before playback; H2 scopes and the ledger
  reverse only owned demands on end. Intimacy owns automatic encounter equipment policy.
  See [Equipment ownership](docs/V2_MIGRATION.md#equipment-ownership) for scene ABI 2, services ABI 1 and motion schema 2.
  Registered nodes resolve file/node defaults and per-start overrides through the shared launch path;
  ad-hoc file starts use their supplied options. Global-node transitions retain session ownership.
- **SceneEventRelay** (`src/Scene/SceneEventRelay.*`) - synchronous native API callback dispatch at
  the authored runtime mark, followed by the existing token registry + async C++->Papyrus dispatch
  of the `OSFTypes:SceneEvent` struct. Native registrations live in
  `src/API/NativeSceneEventRegistry.*` and survive world replacement.
- **Matchmaking** (`src/Matchmaking/Matchmaker.*`) — unified candidate pool over `ContentRegistry` defs;
  deterministic role-binding; `roles[].filters` gender/keyword/race with
  `"Plugin.esm|0xID"` form-refs resolved at load (RE-sensitive — needs in-game verification).

### Layer-C - services 
- **Browser addon** (`extensions/browser/src/API/BrowserSession.*`, `BrowserSessionQueue.h`) — separate optional
  `OSF Animation Browser.dll`, built without private engine implementation. It consumes scene ABI 2.0
  and engine services ABI 1.0 (`src/API/OSFEngineAPI.h`). Owns browser/wheel presentation, picking, pins,
  preferences and hotkeys; see `extensions/browser/src/API/BrowserSession.cpp`. It is an
  OSF UI consumer. Native shown/hidden callbacks own browser lifetime; copied commands and
  pointer input drain on the frame queue with a generation check. Hide/world replacement
  invalidate pending work. `UIBridge` owns game behavior; document initialization replays data.
  Engine-only installs have no UI requirement. Startup checks the OSF Settings release (1.3.1+)
  and, when Browser is loaded, OSF UI 2.1.1+ with API 2.0. Affected hosts share one native
  gameplay HUD warning and are reported to Mod Issues when available.
- **Derived clip library** (`extensions/browser/src/API/BrowserClipLibrary.*`) — Browser chooses
  inspection entries, stable IDs, emote exclusions and launch defaults. Core retains authored
  `clipLibrary` registrations and a generic provider mechanism (`src/Registry/ContentProviders.cpp`,
  public `OSFClipScene.h`). Providers rebuild on registration/reload against base content, publish
  atomically, and never replace authored IDs. Old runtime refs remain pinned. Browser also owns
  front-of-view placement policy (`BrowserPlacement.*`); core exposes world/navmesh queries.
- **Shared actor state** (`src/ActorState/{Store,Service}.*`, services ABI 1.0) — one ownership store for
  session equipment claims, selective cleanup, save suspension and world-reset revocation.
  Scene apparel/held/authored/gear groups use this store; `EquipmentService` is only its inventory
  backend. Base-form/count provenance is conservative, not exact-instance ownership. Native failure
  tests cover the production core. See `docs/ACTOR_STATE.md`; the future layer design is in `docs/internal/LAYER_CONTRACT.md`.
- **Shared preparation** (`src/Preparation/Coordinator.*`, `SceneRuntime_Preparation.cpp`, services ABI 1.0) —
  reserved starts and all scene-owned handoff/node/segment changes use plan, polled ready and optional commit/release callbacks
  on the verified frame drain. Equipment preflight, bounded polling and cancellation
  precede dependent playback; sampling hooks only request stages. Callbacks run outside locks with
  generation checks. See `docs/PREPARATION.md` for async admission, provider lifetime and readiness limits.
- **Owned audio** (`SoundService`, services ABI 1.0) — independent opaque channels, closed by the
  consumer at its scope boundary and revoked on world replacement. Media preparation is separate
  from the synchronized validity-check/post/publication commit. Channel close cannot race a late
  submission; legacy authored tails retain their scene-stop policy. The sound-registry native
  suite also runs the production audio service/worker against a deterministic backend.
- (`src/UI/FadeService.*`, `src/Equipment/EquipmentService.*`, `src/Audio/{SoundService,WwiseBackend}.*`, Player/Camera locks) -
  content-neutral *mechanisms* with NO scene knowledge. Typed engine operations use CommonLibSF
  directly; private ABI/layout access (fade posting and free-camera offsets) retains its compatibility gates. Whether a mechanism runs is driven by the scene/API alone — there is no
  user-settings feature toggle; engine settings (scene bindings and `logLevel`) live in OSF Settings's
  in-game menu (`src/API/EngineSettings.cpp` subscribes to `osf.animation.engine` for playback,
  alignment, and diagnostics). Browser owns the
  `osf.animation.browser` hotkey-only schema. Browser preferences live in the SFSE-log-parent
  `OSF/browser-preferences.json`, with defaults when the file is absent.
  Engine values load and save through OSF Settings, using schema defaults when unsaved;
  the browser hotkeys need rebinding after the ID change. The old
  `Data/OSF/settings.json` is no longer read.

## Logging

All logging goes through `REX::{TRACE,DEBUG,INFO,WARN,ERROR}` (commonlib → spdlog → the SFSE log
file). Two rules keep it cohesive:

- **Tier by audience.** The default level is build-driven — `Info` in the shipped `releasedbg` build,
  `Debug` in debug builds — so anything below `Info` is invisible to users by default.
  - `ERROR` — an operation the user/author can fix failed (bad setting value, native bind failed,
    scene/pack failed validation, referenced asset missing, hook couldn't install).
  - `WARN` — degraded but continuing (unsupported game version, optional feature disabled,
    unknown settings key).
  - `INFO` — a few lifecycle milestones only: load banner, the `FEATURE:` report, registry load
    summaries, save-load teardown, `Load complete`, and scene **start/end** (id + handle).
  - `DEBUG` — author-debugging detail: scene advance/navigate, action dispatch, matchmaking results,
    sound resolution, mechanism engage/release (lock/strip/fade/equip), solo clip play/stop.
  - `TRACE` — engine/RE internals: per-frame/per-mark, hook plumbing, RE offsets, AF/BA2/GLTF decode
    steps, anchor/placement geometry, sync/frame-lock, ledger push/pop.
- **Tag by subsystem.** Every line starts with one bracketed tag so the log greps cleanly:
  `[Boot] [Feature] [Anim] [Scene] [Registry] [Sound] [Match] [Papyrus] [API] [Audio] [Camera] [Player]
  [Input] [Hotkey] [Equip] [Weapon] [UI] [Save] [Config] [Profile]`. Don't restate the subsystem in the message text.
  (`[API]` = the native C++ inter-plugin API in `src/API/`; see `docs/API.md`.)

A dev gets the full firehose without recompiling via the in-game OSF Settings menu — OSF
Animation › Advanced - Diagnostics › Log level → Trace (handled in `src/API/EngineSettings.cpp`, persists across
launches). The crash handler (`src/Util/CrashHandler.cpp`) deliberately bypasses spdlog — never
route it through REX.

## Git workflow

- Always commit as you go: make a focused commit as each coherent, verified unit of work is completed instead of leaving changes uncommitted.
- Keep commits focused, and verify the staged diff so unrelated user changes are never included accidentally.
