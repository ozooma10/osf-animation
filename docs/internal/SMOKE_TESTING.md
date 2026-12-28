# Automated release testing

Run from the repository with PowerShell 7.2 or newer:

```powershell
pwsh -NoProfile -File tools/test-release.ps1 -Plan
pwsh -NoProfile -File tools/test-release.ps1 -Interactive
# Explicitly omit in-game checks (not a complete release run):
pwsh -NoProfile -File tools/test-release.ps1 -Offline -Jobs 1
# Use currently deployed host DLLs instead of the pinned releases:
pwsh -NoProfile -File tools/test-release.ps1 -Interactive -Hosts Deployed
# Isolate Settings values with a hash-verified private Settings test host:
pwsh -NoProfile -File tools/test-release.ps1 -Interactive -Hosts Isolated -AnimationSettingsCandidate <candidate-root>
```

The release command includes the game by default and requires explicit `-Interactive`
permission for keyboard, mouse and focus control. `-Plan` stays read-only and
`-Offline` requires no interactive permission. It shares the smoke bench's
implementation, evidence validation, lock and exit codes. VS Code exposes it as
**Release: Full automated suite** and **Release: Offline checks**.
The existing smoke commands remain available:

```powershell
pwsh -NoProfile -File tools/test-smoke.ps1 -Plan
pwsh -NoProfile -File tools/test-smoke.ps1
pwsh -NoProfile -File tools/test-smoke.ps1 -RunGame -Interactive
# Test the UI / Settings DLLs currently deployed in MO2:
pwsh -NoProfile -File tools/test-smoke.ps1 -RunGame -Interactive -Hosts Deployed
```

The same commands are available as **Smoke: Offline** and **Smoke: Offline + Game** in
VS Code. This follows the OSF Settings bench pattern: one entrypoint, independent
failure reporting, retained evidence, and an explicit distinction between offline
tests and in-game acceptance. It is an on-demand bench, not a scheduled job.

## Prerequisites

- XMake, the C++23/MSVC toolchain and the repository dependencies/submodules.
- Node/npm compatible with `extensions/browser/ui/package.json`. The bench runs `npm ci`
  before the browser scripts.
- Compiled `dist/Scripts/OSF{,Types,Advanced}.pex` for packaging. Compile them with the
  canonical command in `AGENTS.md` after Papyrus edits. Packaging rejects older PEX
  files and mismatched compiled native signatures. The CK compiler is also required
  for the private `OSFAnimationSmoke.pex` fixture; the live suite calls shipped OSF
  natives and receives `OSFTypes:SceneEvent` structs through that compiled script.
- For `-RunGame`: the sibling **OSF Test Harness** with `Test-AnimationRelease.ps1`,
  prebuilt input/native helpers, installed Starfield/SFSE/dependencies, and its
  configured disposable seed save. Use `-Harness <directory>` if it is elsewhere.
  The harness owns the local game session and checks process identity, its native
  handshake, desktop/foreground state, and private save/profile ownership. An
  unrelated running game or missing fixture blocks the run. The disposable seed
  needs a loaded human player, movement enabled, no active scene, and at
  least one worn vanilla armor item. A temporary second actor is created and
  deleted. The suite also quicksaves and quickloads inside the private save folder
  using the default F5/F9 bindings. Keep Starfield foreground and leave input idle
  until the run completes; losing foreground can block input/capture acceptance.
- Runtime integration defaults to the published **OSF Settings v1.0.0** and **OSF UI v2.0.0**
  ZIPs from GitHub. Downloads are cached by their published SHA-256, verified, and
  installed in private test mods. Missing releases/checksums or network access block
  this gate. `-Hosts Deployed` instead copies the configured MO2 `OSF Settings` and
  `OSF UI` mods into the private test mods and records their DLL hashes. This tests
  your latest deployed host changes without changing the vendored released SDKs.
  It does not build the sibling projects or silently substitute their source trees.
  Released Settings 1.0.0 ignores the private values-directory configuration. Use
  `-Hosts Isolated -AnimationSettingsCandidate <candidate-root>` when ordinary settings
  must remain untouched. This uses the pinned released UI with a verified Settings
  test host; results qualify that combination, not the published Settings DLL.

No ordinary development mod is overwritten by the bench. The production build
installs under this run's evidence directory. The runtime DLL is built in
`build/smoke-native` and staged separately, leaving `build/windows/x64/releasedbg`
available to the release packager. The original deployment environment variables
are restored, and the final XMake configuration is `releasedbg`, `build`, with
`animation_smoke=n` and `profiling=n`.

## What runs

| Stage | Evidence |
| --- | --- |
| Coverage | Every registered XMake suite and runtime case is mapped in `test/smoke/coverage.json`. Inventory drift fails. |
| Bench contracts | Rejects missing suites, stale or changed evidence, mismatched source/DLL hashes, skipped game cases, and truthy string flags. Exercises release receipts, instrumented DLL rejection, staged/ZIP tampering, forbidden entries and Papyrus mismatch rejection. |
| Browser boundary | `tools/Test-BrowserBoundary.ps1` checks isolation between the Browser addon and the engine. |
| Production | Normal releasedbg DLL, installed into private staging. |
| Native | All sixteen `xmake test` suites, including the profiler core, shared preparation/rollback, actor-state ownership/reconciliation, synthetic AF/rig/BA2 import, playback stage/mark semantics, production catalog conversion, clip-duration cache separation, depth-one byte-identical layer composition, shared scene-launch behavior and browser/engine boundary coverage. Executed suite identities and counts must match the inventory. |
| Fixtures | Compiles the private Papyrus script; generates the live GLTF/GLB/gzip clips and WAV; decodes and samples the three clips through the production importer. |
| Browser | Independent production addon DLL build, clean dependency install, all Vitest assertions, TypeScript check, and production Vite build. A fresh JSON receipt must include every test file, with no skipped/todo tests; individual assertions appear in the aggregate report and JUnit. |
| Distribution | Unified FOMOD ZIP; required entries across `Core`, `Browser`, `Immersion`, and `fomod`, exact engine and browser production DLL hashes, strict payload separation across FOMOD folders, and no test fixtures, source maps, or player values. |
| Install matrix | Fresh sandbox installs of engine only, minimal browser, browser + library, browser + emotes, and everything from the unified FOMOD (verifying Step 2 flag gating). Each installs twice, verifies exact payload hashes and preserves synthetic user content/cache/settings and another mod's schema. This tests file overlays, not MO2 or gameplay migration. |
| Runtime preflight | Harness protocol version, host modes, save/load/browser input controller and exact case inventory agree before building the instrumented DLL. An outdated harness blocks with a corrective message. |
| Runtime build | Optional, separate instrumented DLL and live fixture content. |
| Runtime | Optional, owned disposable game session, per-case assertions and retained native snapshots/screenshots. |
| Final checks | Production configuration restored; source fingerprint unchanged. |

The native importer suite generates its own small assets. It exercises real
GLTF/GLB/gzip decoding and ozz sampling without copyrighted game assets or a
developer's local clip library. Existing standalone `osf-import-test` and
`osf-af-import-test` remain useful for specific content.

The game suite currently has **71 assertions** across the 19 areas in the coverage
manifest. It uses installed vanilla assets plus generated test content:

- Native API validation; compiled Papyrus calls, scene callbacks and post-load rebind.
- AF, GLTF, GLB and gzip playback; live rig binding/stamping, resolved additive mask
  bones/weights; solo speed, observed anchor displacement/restoration and stop;
  shared clock/speed across two live actors.
- Scene stages, navigation, timers, events, explicit roles, files scenes, pause/resume
  and cancellation; invalid starts, actor admission, bounded roster queries, exact
  event ordering; tagged matchmaking and per-file registry diagnostics.
- Actual input masks and worn inventory changing/restoring; native orbit camera
  state restoring; live prop attachment/reattachment/destruction; bounded fade and
  subtitle deadlines; sound-pool lookup and Wwise voice replacement/stop.
- Real quicksave/quickload, fresh `.sfs`/`.osf` evidence, persistence callbacks,
  saved-value restoration, FormID resolution and active scene teardown on load.
- Scene-start default lock/strip policy, opt-outs, explicit native API overrides,
  exact restoration after each variant, stale handles and retained callbacks after load.
- Settings value/issue APIs; real browser document and catalog/library/import/wheel
  feeds, including the shipped library larger than the host's per-message limit;
  decoded library counts rendered by the application; a trusted Windows click
  opening Imports; browser close/reopen and wheel display.

The browser observer is injected only into the private staged document. It reports
DOM state and trusted input; it does not synthesize page clicks or replace the host
bridge. Native lifecycle/engine observations and retained captures remain separate
from pixel quality or audio acceptance. Missing prerequisites block the run;
failed observations fail it. Independent feature groups continue after owned cleanup;
shared-prerequisite failures and unsafe cleanup stop the run. Unexecuted cases are
reported as blocked. A command acknowledgement alone cannot complete the suite.

The foundation regressions exercise public query launch, paused node revisits,
manual progression with continuing cues, role-swapping handoff and event identity,
rejected replacements, and original actor position/equipment/input/camera restoration.
Alignment save, cleared-cache reload, new-scene readback and saved reset use a
private file under the run's mailbox directory; the user's alignment file is never
written. The save/load case saves while a stripped, locked orbit scene is active,
then verifies live re-engagement and loaded apparel/input/camera recovery.
The [author example](../examples/query-handoff/README.md) is compiled from its actual
source and its scene JSON is checked offline and loaded with the private fixtures.
These checks do not establish visual pose quality or a real process restart.

## Player compose callbacks

With the sibling OSF Locomotion and OSF Test Harness checkouts, deploy both
releasedbg builds and start the harness desktop watcher. Run from OSF Animation
with Starfield closed.

```powershell
xmake build OSFComposeProbe
foreach ($case in 'Both','Animation','Locomotion') {
    & '../OSF Test Harness/Submit-StarfieldTest.ps1' -Action script `
        -ScriptPath 'OSF Animation\tools\test-compose.ps1' -ScriptArgs @('-Case',$case) -TimeoutSeconds 390
    if ($LASTEXITCODE) { throw "Compose test failed for $case" }
}
```

Each launch uses the pinned disposable player save and checks loaded DLL hashes
and the owner of the model update hook. The private probe registers the same
callbacks twice through Character Bus v1 when Locomotion is present, or directly through Animation when running alone. It changes a finger joint by
1–3 mm before composition and checks its world position afterward against the
parent transform. With Locomotion present it checks that stage 200 ran first.
With Animation present it starts and stops a clip between idle checks.
See `build/compose-live/<run>/` for the report, loaded modules and probe log.
Keep the probe out of normal profiles and release packages.

## Scene keys and dialogue camera

For a manual ship test, compile `test/ship-bunk/OSFBunk.psc` with the CK compiler, importing
`dist/Scripts/Source` and the vanilla sources. Install the PEX under `Scripts` in a separate test mod.
With OSF Animation and Settings enabled, take off, leave the pilot seat and stand beside an empty
bunk in third person. Run `cgf "OSFBunk.Start"` and close the console. The built-in solo scene anchors
to the nearest bed and requests scene orbit with the player locked. Check that mouse look and wheel
zoom work, then toggle OSF free camera twice (default middle mouse) and check the cabin stays lit.
End the scene (default End, with a 90-second timeout) and activate the bed to check the sleep prompt.
Use `getini "b3rdPersonCameraCollision:Camera"` before, during and after to verify restoration.

For the automated bunk check, use the local game queue with a private Settings candidate as described
below and the sibling Seamless Spaceships bench's `ShipObserver.dll`. The observer locates the generated
home ship. This test takes focus and sends keyboard and mouse input.

```powershell
& '../OSF Test Harness/Submit-GameRun.ps1' -Script 'OSF Animation\tools\test-scene-input.ps1' `
    -ScriptArgs '-Interactive','-ShipBunk','-AnimationSettingsCandidate',$candidate,'-ShipObserver',$observer `
    -Purpose 'Check the camera, hotkeys and cleanup at a bunk in orbit' -Wait
```

The trial takes off, leaves the pilot seat, finds an `AnimFurnBed` reference and anchors the locked
scene there. It checks native camera direction and zoom, regular F6 callbacks and collision restoration
from both third person and free camera. It aims with the mouse, verifies the original bed is under the
reticle, presses E once and checks for the sleep menu. A missing target blocks the activation check.
Check `locked.png`, `free-camera-settled.png`, `back-in-third.png` and the exit captures for lighting.
The prompt and sleep menu are in `bed-target.png` and `bed-activation.png`.

Queue `OSF Animation\tools\test-scene-input.ps1` with `-Interactive` through the local game queue. It
uses the same private setup as the temporary audio check, but focuses the game and sends real Space
presses. Space must jump outside a scene, advance a locked scene by one stage without jumping, and jump
again afterwards. The test then holds the engine in its dialogue camera state until an orbit scene takes
over, and requires the player's own view and camera history back. It opens no conversation, so a scene that
ends while `DialogueMenu` is still open needs a manual check. Furniture and bleedout starts do too.
To check regular mod callbacks too, pass `-AnimationSettingsCandidate <directory>` with a private
Settings build under `settings/OSF Settings` and its `settings-receipt.json`. This adds F6 and Escape
presses. F6 must fire once in ordinary gameplay, third person, vanity, free camera and scene orbit,
stay silent in Pause, and work again after the lock releases. Results are in `build/scene-input/<run>/`.

## Temporary audio playback

Run `pwsh -NoProfile -File tools/test-one-shot.ps1` from this project with the game and MO2 closed.
This separate background check uses the sibling harness, its disposable Animation fixture, the
deployed hosts and an isolated instrumented engine build. It needs the CK compiler and FFmpeg
with libmp3lame for test fixtures. The test sends no keyboard or mouse input. See
`build/one-shot/<run>/result.json`, `events.jsonl` and `loaded-modules.json` for the results.

The internal `SoundService::PlayChannel` option `FileLifetime::OneShot` reads a loose Data file
on the audio worker each time. An owner creates and closes the channel as usual. Admission
does not guarantee a Wwise post. The producer must finish writing before submission and keep
the file stable while preparation is pending. [Standalone actor speech](../API.md#standalone-actor-speech)
uses the same worker and buffer pool. The actor service resolves pending form IDs during
frame maintenance and owns its private channels through completion or world replacement.
Ordinary scene sounds retain their existing cache and channels.

Up to 64 accepted one-shots can hold 128 MiB of posted media in total, separate from worker
decode buffers and the permanent cache. Each post gives Wwise a unique callback cookie.
The frame tick frees the buffer once the matching end arrives, even across channel closure
or a world reset. After five minutes without an end the engine logs once and keeps the
buffer until the callback. The warning is diagnostic only. A callback cannot establish
the exact time output reaches the device.

The initial 2026-12-13 run on Starfield 1.16.244 released all 262 accepted posts. It verified fresh
decoded sizes on a rewritten WAV, replacement, explicit close, 256 distinct natural ends,
mid-play save load, subsequent playback, disposal of a speaking actor and an MP3 replacement.
The permanent media cache stayed at zero bytes. These checks measure Wwise events and
buffer ownership. Audible output, positioning and dialogue mix need separate listening tests.

The extended run that day added five posts through the public voice APIs. Engine services
1.0 and 1.1 both resolved. Papyrus reported OSF 2.2.0 and agreed with C++ on the handle,
20-second WAV duration and finished state. The run also verified pending cancellation,
successful replacement, continued playback after a failed replacement, explicit stop and
MP3 and PCM WEM durations. All 267 accepted posts were released. Both retained one-shot
media and the permanent cache ended at zero bytes.

The [memory playback](../VOICE_FROM_MEMORY.md) run on the same build of
Starfield verified services 1.0, 1.1 and 1.2. A native caller submitted 10 seconds of
raw PCM and immediately overwrote its buffer. The pending input count reached zero
while 480,064 bytes of Wwise media remained in use. A malformed replacement failed
without cutting off the PCM. The test also cancelled a buffer before submission.

For the cross-process test, FFmpeg generated fresh audio on stdout. The harness
published each clip in a new shared mapping and sent only its token, length and format
mode to Papyrus. The producer closed each mapping during playback. WAV, FLAC and
PCM16 finished with a duration of 1.000 second and MP3 with 1.056 seconds. All 273
posts across the suite were released. Pending copies, retained media and permanent
cache each ended at zero bytes. In `result.json`, use `memoryVoice.<format>.script`
for the Papyrus handle and its final native state. The outer handle still tracks the
deliberately malformed native input.

On 2026-12-14 the handle-stop run resolved services 1.0 through 1.3. Papyrus and
C++ observed the same change from posted (`2`) to interrupted (`4`) and retained the
20-second duration. Cancelling the incoming request left the current line playing.
Stopping the current line preserved its pending replacement. Stale and duplicate
stops failed. Actor-wide stop, successful replacement, save load and actor removal
also produced `4`. Cancellation before posting yielded `-2`. MP3, PCM WEM and all four
shared-memory formats ended normally (`3`). OSF released all 276 posted clips and
finished with zero bytes in pending copies, posted media and the permanent cache.
This isolated run used the deployed Settings 1.2.0 host, which logged a warning
about the 1.3.1 minimum. It exercised the voice API independently of AISS.

**MO2 file visibility.** Identical MP3 bytes worked when atomically replacing a placeholder
present at launch. A new filename created in the same mod directory after launch failed
preparation. The bench records this environment-dependent result as `lateFilePosted`.
For file-based AISS playback, ship a small ring of named placeholders. Write a complete temporary file and
atomically replace an available slot before requesting playback. Keep each pending slot
reserved until its worker has read the file. The shared-memory path bypasses MO2 file lookup.

## Results and automation

Each invocation creates a new `build/smoke/<UTC timestamp>-<id>` directory containing:

- `report.md`, `result.json`, and `junit.xml`, including each executed native suite,
  browser assertion, every live assertion and
  per-feature completion; offline live cases are explicitly not run;
- per-stage logs, source identity including dirty/untracked files and submodule
  contents, and production/runtime DLL hashes;
- both archives, their SHA-256 hashes, manifests tied to production build receipts,
  browser JSON results and the five disposable installer layouts;
- with `-RunGame`, a runtime suite receipt pointing to the harness's captures,
  session, requests/responses and final native snapshot.

Use `-OutputDirectory <new directory>` to choose another destination. Within this
repository it must be under `build/smoke` so output cannot alter its own source
fingerprint. Existing directories are rejected. Bench invocations are serialized
with an exclusive file lock; ordinary editing/build commands should stay idle
while it runs. `-Jobs` controls native compilation parallelism throughout the gate, including the Browser
helper. It defaults to 4; use `-Jobs 1` for serial compilation.

Exit codes are **0** for the requested checks passing, **1** for a failed assertion
or build, and **2** for blocked infrastructure or missing evidence. Skipped stages
remain skipped in JUnit. An offline success is `offline-passed` with
`completeAutomatedSuite=false`. A complete game run can report
`automated-passed-acceptance-gaps-open`; this means every implemented automatic
case passed, not that every engine feature has been proven.

### Reusing verification results

Receipts under `build/workflow-cache` identify the original passing run. The Browser
boundary check reuses its receipt when its inputs match. Browser dependencies are reused when the package files,
configuration, Node/npm versions and installed files match. Use
`BuildBrowserAddon.ps1 -CleanDependencies` to force `npm ci`.

Pass `-ForceVerification` to the smoke or release runner to repeat workflow self-tests.
The Browser boundary check accepts `-Force`. Offline and runtime checks use separate
receipts. Changed or missing inputs or outputs, corrupt receipts, and failures invalidate the
cached result. Native tests, Browser tests and asset builds, package and reinstall checks,
and requested game cases still run.

## Coverage boundaries

The coverage manifest lists every major subsystem and its remaining gaps. Passing
all 71 cases is **not** proof of every feature, asset or failure path. Manual or
additional fixture acceptance remains for visual sync/pose/culling/prop fit,
creature rigs, audible mixing/spatialization, visible fade/subtitle quality,
physical controllers and the full launcher/hotkey matrix, weapon draw/sheath,
engine race/keyword filters, actor 3D unload/reload, every termination cause,
delete/failed-load/restart paths, and complete wheel persistence/browser editing.

To extend the bench, add assertions in `src/Testing/AnimationSmoke.cpp` or
`AnimationFeatures.inl`, add content under `test/smoke`, then update the compiled
`AnimationCases.h` inventory, `runtime-cases.json` and coverage mapping together.
The bench rejects inventory drift. Instrumentation is compiled only with
`--animation_smoke=y`. The owning mod handles a small session/deadline-checked
mailbox on the normal frame-maintenance thread; no testing command or fixture is
included in the default release build.

An interrupted or failed run keeps its evidence. Use the harness's normal owned
session stop command if a process remains; never close an unrelated game to make
a smoke run pass.

## Browser acceptance after updating the hosts

Use matching engine/browser builds with the released Settings/UI hosts and record
each result independently:

- Core-only installation with Browser and OSF UI absent: gameplay consumers and playback work, `OSF.OpenBrowser()` returns false,
  and Mod Issues contains no warning merely because the optional browser is absent.
- Browser installed with missing UI: engine playback remains available and the addon is inactive without an issue.
- Browser installed with unsupported UI or invalid assets: engine playback remains available;
  addon-owned Mod Issues gives the corrective reason and reinstall/update action.
- Open through Settings' Launcher and bound keyboard/controller hotkeys; use Back
  inside the view before closing it. Confirm game input and cursor return on close.
- Start a player scene and an NPC-only scene in separate runs. Confirm player
  scenes stop on close, NPC-only scenes survive and resume their prior speed,
  orbit releases, and reopening gives fresh tokens and state.
- Reload the document, close while it is loading, reopen quickly, and load another
  save while open. Confirm stale play/selection/orbit commands do not affect the new
  presentation or world. Retest failed/cancelled loads and focus loss separately.

Keep visual/controller and save-load observations alongside the automated report;
passing the smoke suite alone does not close these acceptance gates.
Use the [2.0.0 acceptance record](RELEASE_2.0.0_ACCEPTANCE.md) to record the
remaining installation, restart and hands-on observations against the candidate.
