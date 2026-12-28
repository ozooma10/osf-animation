# Changelog

All notable changes to OSF Animation are documented here.

## [2.2.3] - 2026-12-28

### Fixed
- **Third-person camera at ship bunks.** When a scene skips orbit aboard a ship in space, you can now turn and zoom in tight quarters. OSF temporarily disables third-person camera collision and restores your previous setting when the scene ends, including if you end it in free camera. Landed ships still use normal orbit.
- **Dark cabins in free camera.** Cabin lights stay on when you enter OSF free camera on foot aboard a ship in space. This covers the free-camera hotkey and scenes that request `freefly`. Piloting and the game's `tfc` command are unchanged.

### Requirements
- **OSF Settings 1.3.1+** is still supported. Install [OSF Settings 1.4.1 or newer](https://github.com/ozooma10/osf-settings/releases/tag/v1.4.1) for the separate fix that keeps regular mod hotkeys working while movement is locked.
- The optional **OSF Animation Browser** requires **OSF UI 2.1.1+** and the matching **OSF Animation 2.2.3** engine.

## [2.2.2] - 2026-12-24

### Requirements
- Requires **OSF Settings 1.3.1+**.
- The optional **OSF Animation Browser** component requires **OSF UI 2.1.1+** and matching **OSF Animation 2.2.2**.

### Fixed
- **Leftover free camera in existing saves:** The game stores its camera history in the save, so saves made on 2.2.0 or earlier, or during a scene, kept the scene's free camera. That could send the view off to another place, for example after leaving a ship ladder, until another scene used the scene camera. Loading a save now removes those leftovers.

## [2.2.1] - 2026-12-23

### Requirements
- Requires **OSF Settings 1.3.1+**.
- The optional **OSF Animation Browser** component requires **OSF UI 2.1.1+** and matching **OSF Animation 2.2.1**.

### Fixed
- **Space advances scenes again:** 2.2.0's Jump suppression also swallowed any scene control bound to the same key, so the default Advance key did nothing while a scene locked player movement. The press now reaches the scene control and still does not make the player jump.
- **Scene hotkeys now go through OSF Settings:** 2.0.0 to 2.2.0 looked for a function OSF Settings never released, so scene keys silently used Animation's own input handling. They now use OSF Settings' contextual hotkeys: a scene key belongs to the scene only while the scene grants that control, and the controller buttons assigned to scene actions in OSF Settings work. The log states whether the hotkeys connected.
- **Camera handback after scenes started from dialogue, a seat, or bleedout:** The scene orbit left its free camera waiting in the game's camera history. When that conversation, seat, or bleedout camera closed, the game returned to the abandoned free camera instead of the player's view. Scene end now puts the camera history back as it was and leaves a dialogue camera whose conversation has already ended.

## [2.2.0] - 2026-12-22

### Requirements
- Requires **OSF Settings 1.3.1+**.
- The optional **OSF Animation Browser** component requires **OSF UI 2.1.1+** and matching **OSF Animation 2.2.0**.

### Added
- **Shared player compose callbacks & OSF Locomotion handoff:** Added [player compose callbacks](docs/API.md#player-compose-callbacks) (`OSF_RegisterComposeV1`) before and after native composition, including when no OSF clip is playing. Added `OSF_AttachLocomotionV1` so **OSF Locomotion 1.0+** shares Animation's `BGSModelNode::Update` hook and runs stage-200 pose layers and final compose callbacks in order after scene blending, root pinning, and contact edits.
- **Standalone actor speech (`OSFVoice` & Engine Services 1.1):** Added [standalone actor speech](docs/API.md#standalone-actor-speech) on `OSFVoice` — `PlayFile` for a fresh loose file or [`PlayFromSharedMemory`](docs/VOICE_FROM_MEMORY.md) for a complete WAV, MP3, FLAC, or raw PCM16 clip. Speech follows the actor and temporary audio is released after the Wwise end callback. `OSFVoice.GetPlaybackState` and `GetDuration` track each line; `StopByHandle` targets a single turn and `StopForActor` stops standalone speech on that actor, with named states `FINISHED()`, `INTERRUPTED()`, and `CANCELLED()` ([AISS example](docs/examples/aiss-voice/README.md)). Engine services **1.1** exposes all six native speech functions while keeping existing services **1.0** clients supported. Native callers of earlier 2.2.0 previews should rebuild with the current `OSFEngineAPI.h` and request 1.1; Papyrus preview callers should recompile against `OSFVoice.psc`.
- **Dual-hand clearance in anchored scenes:** Added independent `handClearance` support for both hands so sliding hands clear clothing while preserving authored wrist and finger poses, keeping planted `handContact` behavior intact.

### Fixed
- **Jump input suppression during movement-locked scenes:** Consumes mapped `Jump` presses (and matching repeats/releases by device, even across unlock) while scene controls lock player movement, leaving menu input and presses that began before the lock untouched.
- **Audio error handling:** Discards partial audio on decoder errors for loose files as well as memory buffers, and distinguishes Wwise emitter failures from actor loss before voice playback.
- **Packaging & verification:** Keeps Settings schemas and Browser engine-version dependencies in sync with the build version and verifies Browser symbols against the build receipt when packaging or deploying.

## [2.1.0] - 2026-12-11

### Requirements
- Requires **OSF Settings 1.3.1+**.
- The optional **OSF Animation Browser** component requires **OSF UI 2.1.1+** and matching **OSF Animation 2.1.0**.

### Added
- **Unified FOMOD release archive:** `OSF Animation Browser` (with Photo Mode poses plus optional vanilla/creature library and wheel emotes) is now packaged inside the single `OSF Animation` FOMOD installer instead of a separate archive. Remove any previous standalone Browser mod when upgrading.
- **Scene schema additions (motion schema 2, backward-compatible):**
  - `props.<id>.source.equippedArmor.excludeKeyword` (string or array) to exclude dual-keyword overlay items when resolving equipped armor props, plus preference for items with third-person worn models and world models.
  - `roles[].equip` candidate lists (ordered fallback forms) and optional role `equip` entries, with improved diagnostics for unresolved required role equips.
  - Per-clip `preserveBones` overrides (avoiding redundant mask rebuilds across stage switches when unchanged).
  - Per-base `anchor.base` offsets (`{"form":"Plugin.esm|0xHEX","offset":{...},"optional":true}`) and `"optional": true` anchor/base plugin entries so furniture from unloaded plugins is skipped cleanly without load errors.

### Fixed
- **New Universe (Unity) and New Game world resets:** Handle `GameResetEvent` to tear down live world state, scenes, and persistence caches before world reset; re-register `OSF.*` Papyrus natives on every `GameVM` reconstruction (`BindEverythingToScript`); update CommonLibSF for packed `TESFormRefCount` deltas so retired-world forms release cleanly.
- **SFSE plugin compatibility:** Removed hardcoded game-version pins, role-emitter prologue checks, and the requested-save `CALL5` target gate so hooks chain cleanly alongside other SFSE plugins.
- **Anchor & import fixes:** Fixed legacy stage anchor launching, tightened anchor parsing/offset validation/form lookup types, fixed optional-skip and `declaredNodes` import accounting, and used a synthetic anchor resolver in offline `--inspect` mode.
- Simplified fade-removal queueing in `Hook_AnimGraphUpdate` and switched condition evaluation to CommonLibSF's `ConditionCheckParams` / `TESConditionItem::next`.

## [2.0.0] - 2026-12-07

This release includes the work previously planned as 1.5.0, which was superseded before
publication. The previous published release is 1.4.0. See [installing or upgrading](README.md#installing-or-upgrading-to-200),
[content/API migration](docs/V2_MIGRATION.md), [scene camera controls](docs/SCENE_CAMERA.md), and
[release acceptance](docs/internal/RELEASE_2.0.0_ACCEPTANCE.md).

### Published 1.4 compatibility

- Added a [bounded compatibility layer](docs/V2_MIGRATION.md#published-14-compatibility): schema-1 import,
  original scene launch IDs and stage mappings, local Papyrus callback node names,
  legacy SceneOptions members, and a frozen native scene ABI-1.2 adapter (including
  its older request/prefix support). All paths use the current runtime.
- A schema-1 role `equip` naming a plugin that is not installed is skipped with a log
  warning, as in 1.4, instead of refusing the scene during preparation.
- Registered schema-1 scenes now automatically equip eligible gear participants already carry.
  This replaces the global checkbox. Per-actor gear overrides still apply.
- Starts and transitions retain asynchronous preparation. Existing compiled mods
  still require in-game qualification. Unpublished 1.5 APIs and old settings/alignment
  persistence are outside this layer. The breaking changes below describe canonical 2.0.

### Upgrade requirements and breaking changes

- Install **OSF Animation 2.0.0** via its FOMOD installer: the core engine is always installed, and
  the separate-DLL **OSF Animation Browser** component (with Photo Mode poses plus optional vanilla/creature
  library and wheel emotes) is an optional install step in the same archive. Replace old payloads (and remove
  any previous standalone Browser mod) rather than merging incompatible files; preserve custom content, saves and user data.
- **OSF Settings 1.3.0+** owns engine settings, hotkeys, launchers and Mod Issues.
  A native HUD warning names missing or outdated hosts once per launch, including when Settings itself is unavailable.
  The optional Browser additionally requires **OSF UI 2.1.0+**. Engine playback and native/Papyrus
  consumers do not require Browser or UI. Rebind the two Browser hotkeys after leaving the combined
  settings provider; old combined settings are not imported.
- **Motion schema 2:** each registry entry is one globally named node with one clip timeline.
  File defaults resolve onto each node, and edges can connect nodes across files and packs.
  The running scene handle retains cast, preparation and cleanup ownership across transitions.
  Schema 2 also moves equipment policy out of Animation (below). Published schema-1 files
  import through the 1.4 layer.
- The nested scene/node address, `entry`, `linearStages`, node `use` splice and synthetic `#s`
  addresses are retired. A single-node `id` plus `clip`/`stages` shorthand remains. Prop-template
  `use` remains supported. Stage indices address actual playback segments inside a node.
- **Scene ABI 2.0, engine services ABI 1.0, catalog schema 1 and compact provider input schema 1**
  are the new baselines; engine services and the catalog are published for the first time. Development
  native consumers built against the interim numbers must rebuild; update Papyrus and authored content
  together. The persistence C ABI is unchanged, and Animation remains its host. Browser, Intimacy, Seduce
  and workspace examples have been migrated; downstream consumer acceptance remains separate.
- **Equipment is neutral by default.** Current-format scenes and ad-hoc playback no longer
  strip apparel, clear held items or select gear. Literal authored equipment and explicit
  `osf.equipment` actions remain. OSF Intimacy owns the gear registry, apparel providers and encounter
  preparation policy for current-format scenes. Registered schema-1 scenes retain their published
  `stripActors` defaults, per-start `StripMode` overrides, gear registrations and per-actor gear
  overrides. The Browser's `launch.strip` preference is retired.
  See [equipment migration](docs/V2_MIGRATION.md#equipment-ownership).
- Use `playerInputLock`, `hideApparel`, `placement`, `sceneControls` and `attachmentNode`.
  Retired policy/placement/prop aliases produce migration diagnostics. Runtime C++ playback
  aliases `Stage`/`StageData` are replaced by `Segment`/`SegmentData`.
- Manual progression is caller policy for every node: `SetSceneAutoAdvance(false)` suppresses
  automatic boundaries while animation and cues continue. The `allowManualHold` content grant
  is removed. Events carry global node identity; bit 64 is `EVENT_NODE_TRANSITION`.
- Alignment storage uses **formatVersion 2**, keyed by global node/role. Old files are preserved
  and diagnosed but refused by the reader and blocked from saving until migrated. Review pins
  and saved content choices whose IDs changed.
- Validation rejects invalid default/track/template values and non-integer or out-of-range loop
  counts. `loops` and `loops.default` must be JSON integers in `[0, 2147483647]`.

### Added

- **Overhauled scene orbit camera:** lockstep FreeFly-driven orbit with critically damped smoothing
  (`Snappy`, `Cinematic`, `Silky`), wall/ceiling collision with asymmetric pull-in and smart entry
  side, Hold-RMB screen-space framing and bone-locked focus shifting (with mouse/keyboard and gamepad
  D-pad parity), seamless MMB / R3 free-fly handoff and exit glides (available even when
  `sceneControlsMode` revokes playback controls), seamless third-person and first-person scene exit
  handback, and OSF Settings camera options (`Orbit sensitivity`, `Camera smoothing`, and
  under Advanced `Wall and ceiling collision` and `Seamless scene exit`). Vertical orbit look follows
  Starfield's own invert setting.
  See [scene camera](docs/SCENE_CAMERA.md).
- **Live alignment:** select a participant, nudge position/heading, reset or save offsets.
  Deltas apply over authored placement across revisits; the HUD marks unsaved changes.
- **Same-cast transitions and role swaps:** query or exact-node requests retain the handle,
  speed/pause, anchor and owned mechanisms. Authored edges and caller requests share admission
  and preparation. Optional cover is a per-boundary requirement, with a bounded deadline and
  destination-pose reveal gate. Refusal before mutation can preserve an untouched manual source.
- **Shared actor-state ownership and preparation:** equipment/preservation/hide claims, selective
  release, save suspension, resource reservations, readiness, cancellation and rollback are public
  services. Starts return reserved handles; successful lifecycle events follow committed admission.
  Ownership confirms inventory state, not exact item-instance provenance or mesh readiness.
  Services 1.0 gives each preparer its own scene-owned equipment lane, typed per-request results and
  a version-3 preparer context. See [preparation](docs/PREPARATION.md).
- **Pair contact alignment:** a stage can name one contact between two roles. Animation keeps the
  reference role at its authored placement and moves the other within `maxDistance`, during a declared
  window. Targets can be a constant offset, sampled phases, or derived from both clips through shared
  `contactLandmarks`; standing feet can stay planted, and a declared segment can aim at the reference.
- **Partial-body masks:** upper body, arms, hands or lower body can animate while other bones remain
  engine-driven. Feathered seams work with additive poses, `poseWeight` and `preserveBones`.
  Additive playback itself was already available in 1.4.
- **Scene-owned render props**, reusable file-level prop templates, held final/normalized poses,
  frame-positioned tracks via `atFrame`, role-addressed cues, and optional held-item preservation.
- **First-person skeleton and prop support:** roles can set `skeleton: "firstPerson"` to drive the
  player's first-person viewmodel skeleton (with partial-body masks, `OSF_RegisterClipPoseV1` pose
  callbacks, and first-person depth-layer scene props). Native `OSFStartOptions::blendIn` also
  applies to initial registered-scene starts.
- **Global-backed loops:** `{ "global": "Plugin.esm|0xID", "default": N }`, captured per node
  admission with fallback and overflow-safe loop scaling.
- **Native synchronous scene callbacks**, termination causes, version requirements, per-actor
  role constraints and query-based launch/replacement. A compiled Papyrus query/alignment/handoff
  example accompanies the API.
- **Owned audio channels** with cancellation and world-reset revocation. Explicit `emitter: "role"`
  sounds use an OSF-owned Wwise object that follows the actor; the default remains listener-relative.
  Unavailable role emitters skip the cue instead of falling back to centered audio. Actor unload
  retires its emitter/voices; ordinary scene completion can retain moving sound tails.
- **Browser import diagnostics:** inspect every discovered file, including empty/rejected files,
  search problems and repair hints, reload, compare results, and copy a report.
- **Development-only profiler** for scopes, lock waits, allocations, per-frame cost and trace dumps.
  Its separate override build is excluded from normal deployment and release packages.
- **Repeatable release validation:** 16 native suites, Browser verification, private Papyrus/import
  fixtures, archive verification, five repeated installer combinations and an optional 71-case
  disposable game suite. Exact results and acceptance limits live in each retained report.

### Changed

- Browser is independently linked under `extensions/browser` and owns browsing, wheel/pins,
  picking, preferences, derived inspection entries, duration scanning/cache and launch placement.
  Core retains authored registrations, playback, runtime and reusable services.
- Catalog refresh uses a coalescing Browser worker with stale-publication rejection. Catalog JSON
  streams from owned values, Browser decodes directly into typed snapshots, and derived providers
  use compact pinned base data. This removes the measured catalog callback hitch; it does not
  promise stall-free reloads or an FPS increase.
- Browser uses the local Vite/Octane build and native UI visibility callbacks. Bounded chunked
  transfers support large catalogs. Hidden/replaced presentations invalidate queued work.
- The Keybindings page in OSF Settings lists all scene hotkeys, including the twelve alignment controls.
  Each binding is active while the scene grants its capability. The alternate speed keys (top-row `=` / `-`)
  and free-camera toggle (middle mouse / R3) can also be rebound or cleared.
- Browser preferences are edited inside Browser and saved separately in `SFSE/OSF/browser-preferences.json`.
  It reopens on its last tab, unavailable entries sit behind the reveal button, and launch speed
  starts at 1x unless overridden for that launch. Stay open is the default after launch; existing
  saved close behavior remains. Old `openTo` and `unavailableScenes` preferences are ignored.
- Frame maintenance drains a finite FIFO batch on the normal game update, then advances pending
  scene preparation once. Sampling/stamping stay in animation hooks; related marks and end commands
  remain ordered. A task that throws is logged and skipped instead of stopping the batch.
- Preparation, transition-cover and held-fade deadlines share one frame clock, advanced once per
  frame. A pause, focus loss or long hitch counts at most 100 ms.
- Uncached destination clips decode on a worker before a start or transition begins, so preparation
  no longer stalls the frame on a cold clip. After two seconds the remainder loads inline as before.

### Fixed

- Anchors stay fixed across transitions, and explicitly anchored participants restore by actor
  identity even after role swaps. Session speed and pause survive node changes.
- Saving during playback suspends scene-owned equipment/input state for serialization, then
  reapplies live demands. World replacement revokes active state; sidecars follow save-path settings.
- A save no longer cancels or times out a pending start or transition, even when it spans many
  frames: preparation pauses and its deadlines stand still for the save. A save window whose end
  event never arrives is closed after 30 seconds of running frames.
- The source of a transition holds its pose while the destination prepares, so its timed cues are
  not dropped and it cannot finish mid-transition.
- Role-positioned sounds are no longer cut 60 seconds after their last cue. Emitters now retire
  when their actor unloads, or the least recently used one when all 256 are in use.
- A content reload during clip warm-up no longer leaves clips decoded from the old files in the cache.
- Camera handback waits for queued holds, restores captured third-person zoom, and recovers stale
  scene camera state. A historical intermittent first-person restoration failure remains unexplained;
  later clean-input repetitions passed only on their recorded binary.
- Override rotations no longer snap at the half-turn boundary. Masked/additive playback keeps its
  base across rig rebuilds; transitions retain the outgoing pose and one-shot stops hold the final pose.
- The model-update hook forwards the output-transform argument. Props use the authored rotation
  convention; expected alternative equipped-armor lookup misses stay quiet.
- Deferred wheel requests cannot reopen canceled UI. Authored clip-library entries are visible
  without author-detail mode. Worker lifetimes, path handling and diagnostic redaction are hardened.

### Removed

- Studio Link's live preview inbox and Suit Protocol bridge.
- Unreleased actor-overlay routes/debugger and Browser scene-inspection previews. Ordinary scenes,
  masks/additive playback, props and held poses remain available.
- Embedded Tracy support and the retired UI authoring CLI.

## [1.4.0] - 2026-07-30

### Added
- **Reference-relative additive pose playback for scene roles.** A role may set `"poseMode": "additive"` and an optional clamped `poseWeight` to layer an authored local-space gesture over Starfield's fresh locomotion/stance pose; omitted mode remains the existing absolute override behavior. Blend-in/out scales the layer, `preserveBones` remains an exact hard exclusion, stage changes refresh the skeleton rest reference, engine scale stays live, and repeated compose calls use an immutable post-engine base so deltas cannot accumulate. This is independent of scene anchoring and `inPlace`. See [`docs/SCENE_SCHEMA.md`](docs/SCENE_SCHEMA.md).
- **The OSF Animation settings card is now organized into pages.** On an OSF UI new enough to render them, settings split into **General** (hotkeys), **Browser** (behavior, library, display), **Scenes** (launch defaults, scene gear), and **Advanced** (diagnostics) tabs instead of one long column. Older OSF UI versions keep showing the same settings as a flat list.
- OSF UI's consented bug reporter now recognizes OSF Animation as its report target when the Animation browser was active: the disclosure names this project, a bounded and locally redacted tail of `OSF Animation.log` is attached after consent, and the public issue is routed to the OSF Animation repository. The browser and settings schema now target OSF UI 1.5.0, the first release carrying that integration, so older hosts show the existing update warning instead of silently missing the reporting path.
- **The Animation Browser now presents one unified catalog of playables.** Individual library stages are direct animation rows instead of being buried inside playable “sets”; authored self-ending flourishes appear as Actions rather than a separate Emotes section; Scenes remain orchestrated playables; and pack/folder/set names are non-playable collection headers. Type facets, direct Play and Quick Access controls, a wider console, and a compact solo context bar make the catalog substantially denser. Launching a library row now pins playback to exactly that animation instead of continuing through the parent set.
- **The scene browser can now stay open when playback starts.** A new Interface > **Auto-Minimize** setting controls whether a successful browser launch collapses to the compact live controls; it defaults on to preserve the existing behavior.
- **Actors and furniture can now be selected by clicking them in the world.** Press PICK in Crew or Location, then click the visible object; a small drag still orbits the camera, and Escape cancels selection. SCAN remains available for crowded scenes and invisible AI markers.
- **World selection shows pick markers.** While actor PICK is armed, a bobbing diamond reticle floats over the head of whichever actor the cursor is on. Furniture PICK marks every pickable furniture nearby with a muted reticle, and the one the cursor is on lights up in accent. Both use the same acceptance geometry as the click itself — if a marker is hot, the click will select that target.
- **Problems now show up in OSF UI's System Health page** instead of only in the log. A scene or sound pack that could not be read gets a card naming the file and the first few reasons, so a broken pack stops being an invisible "why is this animation missing?" — one card per file, however many scenes it lost. Also reported: running on a Starfield version this build was not tested against, wheel pin customization that cannot be saved to disk, and screen fades disabling themselves after a game patch. Cards clear themselves when the condition goes away — fix a pack, run `OSF.ReloadScenes`, and its card moves to **Resolved this session** — and they ride along in System Health's **Copy diagnostic report**. Needs an OSF UI new enough to carry native ABI 1.7 (the release after 1.4.0); on anything older nothing changes and the log keeps every line, exactly as before.
- **OSF Studio**, a local-first web authoring workspace for OSF content. It imports and edits `*.osf.json` files with form and raw-JSON views, validation, undo/redo, browser-local drafts, and JSON export; previews GLB/GLTF and Starfield `.af` animation with orbit, scrubbing, animation selection, and skeleton-only rendering; and can create FK animation projects from `skeleton.rig`, key local bone rotations on a frame timeline, and export validated GLBs into its local clip library. Scene editing covers identity, policy, roles, placement, stages, timing, and clips, while graph scenes are preserved for JSON editing.
- **Curated clip libraries for content packs.** An `*.osf.json` file can now declare `clipLibrary` entries—with friendly names, tags, optional GLB animation ids, and slash-delimited folders—alongside scenes or by themselves. Each registered GLB/AF becomes a one-actor, in-place item under **Animations** without requiring a dummy scene; explicit metadata wins when the same clip is also referenced by a scene, missing clips are hidden and reported, and duplicate registrations are diagnosed. A file-level `folder` also organizes automatically exposed scene clips. See [`docs/SCENE_SCHEMA.md`](docs/SCENE_SCHEMA.md).
- **Scene location selection in the animation browser.** Free-space scenes can launch at Cast A, the player, a selected cast member, about ten feet in front of the player, or a picked furniture/marker reference. Actor and furniture choices use their rendered world transform so attached ship/interior references resolve where they visibly are; front placement follows the current camera/player view; in-place scenes offer only their meaningful location; and duplicate choices are removed. Furniture-authored scenes still require a compatible furniture target.
- The name labels the browser tags selected cast members with in the world can now be turned off, from the browser's own Settings or OSF UI's OSF Animation card (Interface > **Actor name labels**, on by default). With them off the browser also stops asking the game where those actors are on screen.
- Trace logging now includes rate-limited scene heartbeats and launch-correlation details—runtime handle, playback id, cast, stage/time, clock owner, and sample/stamp ages—to distinguish a stopped animation update from a pose that stopped reaching the rendered skeleton.

### Fixed
- Saves that captured Starfield's persistent player AI-driven flag now repair it after the loaded world is active. The v1.2.0 persistence integration had moved cleanup entirely before normal named loads, allowing one affected save to remain non-controllable even after OSF was removed and reinstalled.
- Animation Browser collection headers can now be collapsed even when they contain the selected animation. Selection still opens its collection by default, but an explicit user collapse wins until that header is opened again.
- **The Animation Browser now opens on a useful pose instead of whichever emote arrived first.** Automatic selection waits for both catalog lanes and ranks photomode poses first, followed by other poses, animations, scenes, and actions; explicit user selections still stay put. Export-style names are also cleaned for display across Browse, the scene brief, Quick Access, launch notices, and live controls (`ArmsCrossed_Pose` → `Arms Crossed`, `LooseAnim_FormalApplause01` → `Formal Applause 01`) without changing scene ids or authored playback data.
- **World picking now behaves like sight.** A target that renders too small on screen to aim at (roughly beyond 50–60 m for an actor) gets no marker and can't be clicked — SCAN remains the tool for anything beyond sight. Distant targets no longer carry oversized invisible hit regions: the click acceptance shrinks with the target's on-screen size, so selecting someone far away takes deliberate aim instead of happening by accident "through" nearer geometry. When two targets overlap on screen, the front-most one (the one you actually see) wins the hover and the click. Markers are also no longer rationed by distance to the *player*: candidates are ranked front-most-first from the *camera*, and the crowd cap was doubled, so orbiting away from the player no longer leaves visible actors unselectable.
- **World picking no longer drifts away from the visible world.** Clicking an actor or furniture now selects exactly the target whose marker is lit under the cursor: the click resolves against the same marker geometry the browser renders, instead of running a second projection pass at click time that could disagree with what was on screen. The projection behind the markers also validates itself every poll — while the browser's orbit camera is live, the renderer camera is cross-checked against the pose OSF itself drives (switching to the correct camera when the renderer-storage slot goes stale), and a camera whose projection matrix disagrees with its own transform is rejected for that beat (markers briefly disappear and a warning is logged, rather than markers lying about where targets are). If picking still misbehaves, `OSF Animation.log` now says which camera check failed.
- **World actor selection no longer refuses some actors.** The click (and hover marker) acceptance region was first derived from the engine's culling sphere, then from the actor root node — both of which can drift away from the visible body (cull inflation from weapons and animation; root drift on actors OSF had animated). The hit region now spans two rendered bones (head to hips, feet extrapolated along the body axis), which are by definition where the body renders, covering standing and prone poses alike. A missed click logs the nearest candidate at debug level for diagnosis.
- **World actor picking stays armed between clicks.** Each pick used to disarm the mode — a miss or a successful add meant re-pressing PICK for the next actor, which read as the feature breaking. Actor pick now stays armed across hits and misses (click a cast member again to remove them; Esc or CANCEL finishes), while a furniture pick still completes on its single anchor. Adding a crew member also no longer folds the CREW panel shut, and the small ×/chip controls got comfortably larger hit targets.
- **Scene participants now return to their original position and heading after explicitly anchored scenes.** Furniture-launched and other world-anchor starts used to leave actors standing at the scene placement after playback ended. OSF snapshots each participant before an explicit anchor moves them and restores that transform on teardown, while guarding against a replacement scene or solo animation taking ownership in the meantime. Ordinary actor-relative scenes keep their existing end position.
- **Participants no longer keep held items through scene playback.** Scene start temporarily unequips slates, tools, drawn weapons, and other equipped non-apparel from every participant, then restores them on every scene-end path. This is independent of `stripActors`, so animation-library playback is covered too; worn apparel, scene gear, and furniture-owned props are unaffected.
- **Heads no longer remain distorted after a scene ends.** Face, eye, and morph nodes remain engine-driven throughout playback, and teardown now hands `C_Head` back to Starfield immediately instead of continuing to blend it while facial animation and equipment geometry resume. The rest of the body retains the normal smooth fade-out.
- **`scene_orbit` no longer engages aboard a ship in space.** The guard that already protected browser-drag orbit now also covers default and authored scene camera tracks, leaving the engine-owned ship camera active instead of driving an absolute world-space orbit against a moving/rebasing ship interior. Scene orbit remains available on landed ships.
- GLB animations exported without Starfield's `COM` bone no longer lift or stretch the actor. Poser-style files that place `C_Hips` and `C_Spine` directly under an unbound armature helper carry each body's roughly one-metre rest height in those tracks; OSF now removes that duplicated rest component while preserving the animation's actual pose offsets. Conventional COM-based GLBs are unchanged.

## [1.3.0] - 2026-07-24

### Added
- **Reusable role templates.** A multi-scene file's file-level `roles` key may now be an **object** — a file-local registry mapping an id to a reusable role template — instead of an array default cast. A scene instantiates a template inside its own `roles` array either as a bare id **string** or as an `{ "id": ..., ...overrides }` object, freely mixed with inline roles; both expand to ordinary roles at load, so matchmaking, `StartSceneRoles`, and track `"role"` refs are unchanged. Overrides merge JSON-merge-patch style (scalars replace, `filters`/`offset`/`equip` merge by key, arrays replace wholesale, `null` drops an inherited field), and repeated templates are auto-numbered into distinct runtime names (`["m", "m", "f"]` → `m`, `m2`, `f`) with explicit names reserved first. An array `roles` still means a default cast, and a scene that omits `roles` still falls back to clip-count inference — a registry is never an implicit cast. See [`docs/SCENE_SCHEMA.md`](docs/SCENE_SCHEMA.md).
- **`preserveBones` on a role** — an array of exact, case-insensitive rig bone names that stay engine-driven for that role. OSF omits only those bone slots while continuing to animate independently bound child bones, so a baked full-pose clip carrying an unwanted helper/root transform can be corrected without making the role gender-specific.
- **M/F indicators on actors in the scene browser.** Nearby scan rows, crew chips, and the `ROLES` map now carry the actor's sex tag next to the name, so a scene with gendered role slots can be cast without guessing. Creatures and any actor with no actorbase sex show no badge.
- Scene-browser start overrides (`STRIP`, `LOCK PLAYER`, `CAMERA`) are now **segmented pickers** instead of native dropdowns — Ultralight rendered the `<select>` popup layer underneath the surrounding brief controls, making the open list unreadable. `SPEED` now spans the full grid width.

### Fixed
- The scene browser no longer wedges at **Engine Offline** after a manual web-view reload. Readiness was gated solely on OSF UI's one-shot `runtime.ready` handshake, which a reloaded view has already missed; the view now also becomes ready on OSF Animation's own answer to the catalog/version request it sends on every mount.

## [1.2.0] - 2026-07-22

### Added
- **Cross-plugin persistence (cosave) API.** OSF now writes a small `.osf` sidecar next to each save and reloads it on load, so mod-added scene state survives save/load. Third-party SFSE plugins can register a client over the new native `OSFPersistenceAPI` (ABI 1.0, disk magic `OSFP`, format 1) to persist their own records through OSF's broker — versioned/CRC-checked records, atomic writes (a failed save preserves the previous sidecar), and FormID remap/delete resolution across load-order changes. See [`docs/PERSISTENCE_API.md`](docs/PERSISTENCE_API.md).
- Native free-camera access on controller: **R3** now mirrors middle mouse to toggle the engine `tfc` camera during a player scene. The input hook passes the pad through to native TFC even while the browser is visible, and toggling back restores the scene orbit/vanity posture underneath it.
- Clip-level debugging in the browser's **Animations** list: every distinct installed clip referenced by a non-library scene is auto-published as a one-actor entry (grouped by the scene file's `pack`, or its `*.osf.json` filename). Playing one runs just that raw clip in place — no strip, player lock, fade, role offset, or scene tracks. Generated vanilla/library scenes and emotes are excluded (they already populate Animations). See [`docs/SCENE_SCHEMA.md`](docs/SCENE_SCHEMA.md).
- **Custom-only** filter for the Animations library that hides vanilla-derived clips (id under `vanilla/` or tagged `vanilla`), so custom content isn't buried.

### Changed
- Player scenes with no explicit camera use `scene_orbit`, now as a native-assisted hybrid: OSF first enters Starfield's `tfc` path to retain its close-camera actor-mesh rendering behavior, then drives the camera transform itself for automatic cast framing, orbit, pan, height, and zoom controls. Explicit `"camera": "freefly"` still leaves movement entirely to the native TFC driver.
- Gamepad orbit-camera layout refined: the **left stick** now flies the orbit center **horizontally** (like WASD), **RT/LT** move it up/down, and **RB/LB** zoom in/out. (In 1.1.0 the triggers zoomed and there was no vertical control.)
- The scene browser view was rewritten from the legacy monolithic script onto a reducer/controller/selectors architecture with a mockable bridge and unit tests. No user-facing behavior change intended.
- Tested against OSF UI **1.3.0** — the status line's `UPDATE` badge now appears only on hosts older than 1.3.0 (was 1.2.0).

### Fixed
- Deferred scene callbacks (auto-end and timed marks) are now keyed by a stable `PlaybackId` instead of by participant identity, so a mark or end queued for one scene can no longer be delivered to a **replacement scene that reuses the same cast** after a rapid restart. A live scene also pins the exact registry definition it started with across a pack reload.
- Queued camera/control tasks are now gated across world loads so a task queued before a save-load can't fire against the freshly loaded world.

## [1.1.0] - 2026-07-21

### Added
- **Scene gear** — user-side scene equipment. Register any ARMO as gear in a slot (e.g. `belt`) via a `*.osfgear.json` anywhere under `Data/OSF/` (shippable by gear mods) or hand-edit `Documents\My Games\Starfield\SFSE\OSF\scene-gear.json`; a registered item **carried by a scene participant** is auto-equipped for the scene's duration (ledger-reversed on every end path, no inventory residue) — and if already worn, it's exempted from the default unequip instead, so pre-equipping it "just works". At most one item per slot per actor: a per-actor `overrides` entry in `scene-gear.json` picks between multiples (or `"none"` suppresses a slot), else a worn item wins, else stable order. A scene's authored role `equip` beats user gear for the slot it occupies. Global toggle: settings → Scene gear → **Auto-equip scene gear** (default on). Cast-manager UI for picking/registering gear lands in a follow-up.
- Gamepad camera control for the orbit camera: the **right stick** orbits (like mouse drag), the **left stick** flies the orbit center (like WASD), and the **triggers** zoom (RT in / LT out, like the wheel). Works in scene orbits and the browse orbit alike — the DLL polls XInput directly, so it keeps working while the browser overlay owns game input.
- Gamepad UI navigation while the scene browser is open: the **D-pad** moves focus (hold to repeat), **A** activates, **B** cancels the wheel / closes the browser — and the sticks stay on the camera. The view takes OSF UI's `osfui.gamepadRaw` grant (protocol 1.0) so the runtime's default mapping no longer routes the sticks into UI nav/scroll, and re-creates the D-pad/A/B half itself from raw `ui.gamepad` events.
- Scene browser: scenes are now organized into **collapsible per-pack groups**, so a big install (e.g. a compat pack spanning dozens of scene files) folds to a few headers instead of one endless list. Grouping keys on a new optional file-level `pack` field in `*.osf.json` (the content-pack display name — set the same string in every file of a pack to merge them into one group; see `docs/SCENE_SCHEMA.md`), falling back to the scene file's name. Groups auto-expand while searching, while the list is short, or around the selected scene; pack names are searchable. Catalog/library bridge payloads gain `pack` and `sourceFile` fields (additive).
- The scene browser's status line now also shows the installed OSF UI host version. If it predates the release this build was tested against (1.2.0), an amber `UPDATE` badge appears linking the [OSF UI Nexus page](https://www.nexusmods.com/starfield/mods/17711) — clicking it in-game opens the page in your system browser (OSF UI's `osfui.openModPage` command: the URL is hardcoded in OSF UI, nothing crosses the bridge), and the SFSE log gains a matching warning.

### Changed
- The status line is now compact (`OSF 1.1.0 · UI 1.2.0`) so it can't push the header layout down; the full identity moved to its tooltip. The plugin version no longer renders a trailing unused build field (`1.0.0.0`).

### Fixed
- Scene-browser camera handling aboard ships. Opening the browser from the **pilot seat** no longer force-switches to the on-foot third-person camera (a stranded "staring at your own hull / void" view that nothing restored — the cockpit registers as first person to the engine, so the browser's can't-see-yourself kick fired on seated pilots too; it now skips them). Closing the browser (or any scene camera ending) now returns a pilot to the **cockpit or whichever ship view they had**: camera baselines are captured as the exact engine state and engine-owned states are handed back directly, because the on-foot first/third-person re-entries silently bail for a seated pilot. The post-load leaked-camera recovery restores the cockpit for pilots the same way.
- The browse orbit no longer engages while **aboard a ship in space** (dragging the world area simply does nothing there; landed ships orbit as before). The orbit drives the camera in absolute world coordinates captured once at engage, and space cells re-base/move under the ship interior — the result was the camera violently spinning around the hull.

## [1.0.0] - 2026-07-20

### Added
- Global hotkeys, configured in OSF UI's in-game settings menu (OSF Animation card → Hotkeys): open scene browser and open emote wheel. Rebindable in-game with conflict badges; the wheel defaults to `B` (free in vanilla, the emote-wheel convention key), the browser stays unbound (F10 — the OSF UI console toggle — already opens it). Delivered by OSF UI's HotkeyService (bridge ABI 1.4), so keys never fire while the console is open or a text field is focused.
- Settings moved into OSF UI's settings menu (schema registered at runtime over the native bridge): log level, stage-transition debug popups, and first-run hint. Values persist in `Documents\My Games\Starfield\OSFUI\settings\osf.json`. **`Data/OSF/settings.json` is no longer read** (a one-time log warning fires if one is present); with OSF UI absent or too old, defaults apply and hotkeys are unavailable.
- Emote wheel: the `openWheel` hotkey opens the browser view in a radial mode listing solo scenes tagged under a prefix (default `player.emote.*`, so the immersion pack's emotes appear out of the box; `openWheel:<prefix>` overrides). Picking plays the emote on the player — or on the crosshair NPC captured at open time (dead / in-combat / non-human targets fall back to a player-only wheel) — then closes. Cancel with Esc, right-click, or the center hub. Adds the generic `osf.requestClose` bridge command (the view asks the host to hide it).
- Immersion content pack (`Data/OSF/immersion/`, pure JSON over vanilla `.af` clips): self-terminating `player.emote.*` scenes (wave, what's up, hands on hips, arms crossed, data slate) for the emote wheel. Documents the well-known tag contract in `docs/SCENE_SCHEMA.md`.
- Browse orbit: dragging the world area of the scene browser now always steers an orbit camera. With no scene camera live (no scene running, or a `camera:"none"` scene like an emote), the first drag engages an orbit around the player's scene cast (or the player); closing the browser restores the previous view. Previously the drag only worked while a `scene_orbit` scene was playing — with the browser open, OSF UI freezes all game input, so the camera was otherwise immovable.

- Badge icon in OSF UI's Mods surface: the rail entry and Home cards now show the OSF playback-curve mark (`views/osf/osf-icon.svg`, schema `icon` field — a tiny-size cut of the branding emblem, bolded to stay legible at ~30px) instead of the "OA" initials monogram. Needs an OSF UI new enough to know the field; older versions ignore it and keep the initials.

- Emote-wheel pinning: a `◇ PIN TO WHEEL` toggle in the scene browser's brief puts any solo authored scene on the emote wheel (pinned rows show a ◆ marker). With pins present the wheel shows exactly them, in pin order; with none it falls back to the `player.emote.*` tag pool as before. The list persists DLL-side in `Documents\My Games\Starfield\OSF\wheel-pins.json` (account-global; pins whose pack is uninstalled are kept dormant and revive on reinstall). New bridge command `osf.animation.wheel.pin {sceneId, pinned}`, answered by a catalog re-push with per-scene `pinned` order.

### Removed
- SAF backwards-compatibility shim (the opt-in `SAF.pex`/`SAFScript.pex` FOMOD component from 0.2.0) and its supporting internals: the non-public `OSFCompat` natives, the Activate-key redirect in the input hook, and the FOMOD "Compatibility" install step. SAF-targeting content should use the real SAF, or be ported to the OSF API.

### Changed
- Emote-wheel ring geometry is now count-adaptive: near-circular for a handful of emotes (the shipped pack's ~5 no longer stretch into a flat oval), widening toward the old 12-slice ellipse as the ring fills.
- Vanilla library packs now exclude **partial-coverage layer clips** (real tracked bones < 85% of the rig, measured from the `.af` index atlas — e.g. cover-lean or `*_idlepartialbody_*` layers with 5-25 of 82 bones): played standalone they T-pose every untracked bone. ~1,700 of ~14k clips dropped from the browsable catalog; regenerate with `generate_vanilla_packs.py --include-partial` to re-add them tagged `"partial"`.

## [0.2.0] - 2026-06-30

### Added
- SAF backwards-compatibility shim (opt-in FOMOD component): `SAF.pex` / `SAFScript.pex` that expose SAF API and route to OSF's natives, so SAF-targeting content runs on OSF. 

## [0.1.0] - 2026-06-27

First alpha.

### Added
- Native GLTF/GLB animation playback with synced multi-actor scenes and a shared frame clock.
- Starfield engine-native `.af` + `skeleton.rig` import path (ozz-backed, plays through the same graph as GLB content).
- Data-driven scene runtime: node graphs with cues, actions, callbacks, and navigation (`*.osf.json`), discovered from `Data/OSF/**`.
- player-control / camera lock, full-screen fade, equipment hide/restore, engine-native Wwise loose-file audio (no private-device fallback), subtitles, and HUD messages.
- Papyrus API (`OSF.*`) plus the `OSFTest` console smoke-test harness.
