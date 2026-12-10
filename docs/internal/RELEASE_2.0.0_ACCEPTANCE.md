# OSF Animation 2.0 candidate verification

> **Version renumbering (2026-12-02):** before release, the unpublished development numbers were
> renumbered to the first published ones: motion schema 3 → 2, scene ABI 3.0 → 2.0, engine services
> 6.0 → 1.0, catalog schema 5 → 1 and compact provider input 2 → 1. Numbers in the dated entries
> below are the development numbers in use at the time.

The 2.0 candidate uses global node IDs, scene ABI 2.0 and services ABI 1.0. The December 1
package manifest (`build/release-candidates/2026-12-01/manifest.json`) records engine, Browser
and Intimacy archive and DLL hashes and marks that exact package set as untested in game.
The December 2 runs below exercised preparation on identified development builds.

Open release checks include consumer continuation and recovery, camera and input restoration,
visible transitions, audible playback, physical controller use and a real mod-manager upgrade.
See the [live gate matrix](#current-candidate-live-gates) for the required observations.

## Post-camera & refactor live gate, 2026-12-07

Run `build/smoke/20261207-134254-863-afa957da` passed all 14 stages (`automatedPassed=true`,
`completeAutomatedSuite=true`) against source revision `224c234` (orbit camera overhaul, MMB
free-fly handoff, OSF Settings camera options/gamepad parity, and the 5-phase architecture
cleanup) with `-Hosts Deployed` (deployed OSF UI 2.1.0 and OSF Settings 1.2.0):

- **71/71 live in-game assertions passed** (including `camera.orbit`, `camera.restore`,
  `mechanisms.*`, `pose.additive-mask`, `persistence.save-reengage`, `persistence.load-restoration`,
  `integration.browser-*`, `integration.wheel`, `multi-actor.*`, and `foundation.*`).
- **16/16 native C++ suites**, **163/163 Browser UI tests** (with typecheck + Vite build),
  58 Papyrus signature checks, both archive checks, and the 5-combination repeated FOMOD install
  matrix passed.

| Verified production artifact (`224c234`) | SHA-256 |
| --- | --- |
| Animation DLL | `873F6ACCD25F19B4F9FCFF916F8DB30BE420DA8155D16CB4294C3574D3637480` |
| Animation 2.0.0 ZIP | `36A8CACCAD603CD8AAB647457EFFD649E89A81ADE1B9C27E2E7A2403F1C99421` |
| Browser 2.0.0 ZIP | `C047008023C1C9C5C71CFC0B0A8FFBFC3E69A43F4A3FAADBAB184E15A09DBD4F` |

This documentation entry and the 2.0.0 changelog/Nexus stamp follow that run; no native or script
code changed after `224c234`, and the retained receipt above is not rewritten.

## Preparer regression runs, 2026-12-02

These results use the development ABI numbers in effect at the time. Run paths below are
relative to the parent of the Animation checkout.

- All 15 registered Animation native suites and the browser boundary check passed with services
  6.0. The Browser passed 163 UI tests, typechecking and the production build. Intimacy passed
  nine native and four content/host suites, and Suit Protocol passed 159 core tests.
  The private Animation DLL exports the in-process injection API. The production DLL exports
  only the production interfaces.
- The partial-apply regression ran first with edit rollback and again with scope closure.
  In both cases the inventory baseline was restored after a failed readback. Tests also
  cover applied, missing and conflicting optional equipment and provider-local result order.
- Intimacy's host tests exercise the production reservation ledger through a refused
  handoff, a committed handoff on the same scene handle, and scene termination.
- An offline profile ran 100 waiting attempts through 12,000 attachment polls and 12,000
  polls of a second provider. All attempts committed. A separate attempt lost its mesh
  on the all-ready drain and the strict commit check refused playback.
- Both the original services 5.0 pair and the services 6.0 pair passed all 24 in-game
  commit-guard cases. Four controls played and 20 late changes refused across starts,
  handoffs, nodes and internal stages. See `OSF Intimacy v5 baseline/build/qualified-baseline-runs/20261202-034505-141-Commit-Guard`
  and `OSF Intimacy/build/preparer-live/runs/20261202-035318-767-Commit-Guard`.
  Each run passed 398 assertions.
- The inventory-toy run passed 89 live assertions. It verified an existing reservation
  survives the first plan in a new world, reuse and release at handoff, cleanup on timeout
  and owner withdrawal, and restoration of the original inventory copy. See
  `OSF Intimacy/build/preparer-live/runs/20261202-034235-815-Inventory-Toy`.
- The save and timeout run passed 413 live assertions covering manual saves, autosaves,
  pending preparation, late readiness, world replacement and restoration of the original
  equipment and controls. See `OSF Intimacy/build/preparer-live/runs/20261202-035802-371-Haters-SaveTimeout`.
- Both the non-profiling and profiling builds passed 162 live fade assertions each, including
  paused and running handoffs, cancellation, deadline, refusal and world replacement. See
  `OSF Intimacy/build/preparer-live/runs/20261202-041158-856-D8-Fade` and the profiling run below.
  Each recording directory includes a lossless `video.bgra.7z` archive and the verified SHA-256
  of the uncompressed frames in `video-archive.json`.
- In a two-actor, paused handoff on Starfield 1.16.244.0, the profiling build measured
  363 provider readiness calls across 120 frames while the same attempt waited. Callbacks
  averaged 89.8 microseconds each, with a maximum of 326.3 microseconds. The measurement
  includes the private fixture providers. See `OSF Intimacy/build/preparer-live/profile-runs/20261202-040905-708-D8-Fade/pending-profile.json`.

Two follow-ups remain. Before retiring the actor-state journal, measure game-thread inventory
reads at Intimacy’s 250 ms poll interval and check candidate rejection with journal-driven
invalidation disabled. The audio qualification and recovery scenarios still consume
`d3-qualification` and `wwiseTrace`. Coordinate any probe removal with those harness changes.

## Latest hosts and open-panel save repair, 2026-11-12

This follow-up qualifies **production OSF Settings 1.2.0 RC8** and the updated
**OSF UI 2.1.0 save-fix2 candidates**, in both WebView2 and CEF editions. It
supersedes the older isolated-host limitation and encounter-panel save workaround
below, for these exact candidates. It does not qualify every consumer or replace
hands-on release acceptance. UI and Settings are still unpublished candidates.

| Retained run | Result |
| --- | --- |
| `build/smoke/v2-hosts-followup-20261112-02` | Offline release gate passed: 16 native suites, 169 Browser tests, 103 bench contracts, SDK/PEX/fixtures, both archives and installer matrix |
| `build/release-followup-20261112/foundation-runs/20261112-173635-565-AnimationSmoke` | All 69 live cases passed with UI WebView2 and production Settings |
| `build/release-followup-20261112/foundation-runs/20261112-173757-624-AnimationSmoke` | All 69 live cases passed with UI CEF and production Settings |
| `build/release-followup-20261112/consumer-live/runs/20261112-173045-561-Animation-Consumers-ShippingHosts` | All 54 AISS/Seduce/Autonomous checks passed using production Animation/Intimacy and UI WebView2; active encounter saved with its panel open, then reloaded with original controls and apparel |

The foundation runs replay the maintained scenario with its separate instrumented
Animation payload. A private VFS redirect isolates Settings values before the
**unchanged production Settings DLL** initializes; no private Settings binary is
substituted. Loaded module hashes and full host inventories are retained. Each
accepted run restored normal browser storage and Settings files by hash. The first
foundation attempt passed 69 cases but had a wrapper cleanup-variable error; its
separate cleanup recovery and the fresh passing repeat are both retained.

The save bug belonged to OSF UI. Its input-routing menu contributed to the engine's
save veto, and simply removing that veto exposed temporary control locks in loaded
saves. UI now allows saves through that menu, suspends its own input layer while
saving (including `Game.RequestSave`), and reconciles that layer after loading.
It leaves other owners' layers intact. UI's 76 native test cases pass; permanent
live regressions save with the panel still open and compare fresh control masks
after loading the exact save. The consumer run also verifies the active `.osf`
sidecar: five blocks loaded, no corruption or callback failures. Production
Animation and Intimacy DLLs remain byte-identical to the earlier accepted builds.
AISS's separate startup text-entry prompt still needs normal dismissal.

The final packaged UI regressions passed **84 assertions per edition**, including
both quicksave and `Game.RequestSave` round trips, browser recovery and actual
rendered captures. Evidence in the sibling UI repository:
`build/backend-validation/game/20261112-173946-304-webview2-stock-background` and
`20261112-174124-084-cef-stock-background`. Both have zero failed assertions or
evidence warnings. These are background checks, not physical-input acceptance.

Exact host candidates are under `build/release-followup-20261112/ui-save-fix2/`:

| Artifact | SHA-256 |
| --- | --- |
| `OSF-UI-v2.1.0-save-fix2-webview2.zip` | `7ABBDB6BFA33E9616B3EAD399569B0D70B6258DA5423CC8F3A99BD489AFD5458` |
| `OSF-UI-v2.1.0-save-fix2-cef.zip` | `00EDD4169A4D896E4AE2B2456DEB12AA04AE56B609B6003D0F3EAD48E48BE76D` |
| `OSFSettings-1.2.0-rc8.zip` | `DC5306CB79575892A54DE94F730A4869184B301E707C448297A2A3BD6A664C22` |

Settings is source `ce14c0aa9c985c1c11d33972ad5e023329e32f8d`; UI is
`a3975f0becbca4884474161649435ab4dbbd6a8d` plus the local save repair. The active
remote branch heads matched both revisions when checked. UI manifests honestly
record dirty source. Rebuild the final UI release from a clean committed revision
before publication; the older unpatched 2.1 archives are superseded for saving.

The tested WebView2 and Settings payloads are installed in the normal MO2 mod
folders, verified against every archive payload file. Original hosts are retained
under `build/release-followup-20261112/normal-host-backup`; `deployed-hosts.json`
records the exact replacement and unchanged Default profile/saved Settings values.
No test instrumentation was installed in those normal mods.

Browser development dependencies now use Vite 8.1.6, Vitest 4.1.12 and happy-dom
21.0.4, with tinypool 2.1.2 overriding the older transitive pin. Fresh installation,
typecheck, build and all 169 tests passed; `npm-audit-after.json` records **zero
advisories**, down from 15. The fixtures helper now compiles from its explicit
source directory so retained long-path evidence cannot break Papyrus import scans.
The offline and live source receipts precede this documentation update; they are
not rewritten to pretend this later annotation was part of those runs.

## Full release gate, 2026-11-12

`build/smoke/v2-release-live-20261112-02/result.json` reports
`automated-passed-acceptance-gaps-open`, `completeAutomatedSuite=true` and
`automatedPassed=true`. All 69 live assertions, 16 native suites, 169 Browser tests,
58 Papyrus native signatures, both archive checks and the repeated installer matrix passed.
The game evidence is retained in the sibling Test Harness at
`artifacts/20261112-150835-967-AnimationSmoke`.

The run used `-Hosts Isolated`: released UI v2.0.0 plus the private Settings host from
`OSF Intimacy/build/smoke/desktop-ready-20261020/candidate`. Released Settings v1.0.0
does not honor the private values-directory override. This host choice protects normal
saved values, but does **not** qualify the exact released Settings DLL. The foundation
scenario uses separate instrumented Animation DLLs; consumer checks use production DLLs.
The report binds source revision `dda9722` plus its recorded dirty-source fingerprint.
This documentation entry was added after that run; it does not rewrite its receipt.

| Verified production artifact | SHA-256 |
| --- | --- |
| Animation DLL | `3928A8686085A1DD50E36EAB05CD860B88142F81CD1F9B5D04D3325EB3C4F836` |
| Animation 2.0.0 ZIP | `9A3908E6D3D88CD4F6C88596ECD29C5632679004CD15EA3393E934B6C224DD83` |
| Browser 2.0.0 ZIP | `7D602A2581785FDA4A24D31E206450B5E820BA4A93EF312AF5A0355DB1CB4236` |

The release entrypoint now forwards an explicit isolated Settings candidate to the smoke
runner. Foundation staging disables other OSF native consumer modules in its copied
profile so its module-identity check measures the intended combination. The corresponding
103 smoke-bench contract checks and 47 harness coordinator checks passed. The first
attempt, `v2-release-live-20261112-01`, was interrupted before game launch to correct
Settings isolation; its partial evidence is retained and is not a pass.

## AISS, Seduce and Autonomous compatibility, 2026-11-12

This focused follow-up supersedes the Seduce/Intimacy blockers and AISS version-specific
findings in the November 11 audit below. It does not resolve other consumers' findings.
The installed Animation DLL still matches the production payload from
`build/smoke/v2-compat14-offline-20261111-01`; no production engine changes were needed.

| Consumer | Offline result and changes |
| --- | --- |
| AISS 4.01 | All 265 PEX files decoded; inspected OSF-family calls and SceneOptions members match installed contracts. All seven legacy scene files load through the production adapter: 121 nodes, no errors or warnings. All 250 distinct referenced clips were found in installed loose files or BA2 name tables. AISS was not modified. |
| OSF Seduce | Migrated to schema-2 global nodes and `EncounterRequest.NodeId`, then recompiled all 11 scripts against current Intimacy. All 12 nodes load without errors; the three original entry IDs, authored clips, timing, cues and routes are preserved. Entry-only tags keep random starts out of interior nodes. Eight semantic bindings now address global nodes and pass the current Intimacy schema. |
| OSF Intimacy | Rebuilt current source for scene ABI 2.0/services ABI 4.0 with fresh public PEX and production instrumentation disabled. Deployed the complete 21-file production payload together with matching Seduce scripts/content. The old installed DLL requested unsupported unpublished 1.5/3.5 interfaces. |
| OSF Autonomous NPC Interactions 1.2 | Inspected calls and SceneOptions/SceneEvent members match installed contracts. Its legacy scene loads as one node with four sound cues and no errors; its clip is installed. Added a generated current Settings schema, preserving all 27 keys/defaults while converting groups and enum labels. Original scripts/assets and the retired-path schema are unchanged; old saved settings are not migrated. |

Validation passed: Animation's 16 native suites and 58 Papyrus signature checks,
Intimacy's eight native suites and four content/host suites, Seduce's 11-script compile,
and content/schema checks. The Seduce conversion checker also retained all 106 native
beats and 154 existing voice assets. Final installed hashes match the tested Intimacy
production payload, all 11 Seduce PEX files, 187 Seduce content/source files and the
generated Autonomous settings schema. This is a focused compatibility verification,
not a new full release gate or live qualification.

Evidence: `build/consumer-check-20261112` contains decoded consumers, production-parser
reports, asset inventory and pre-deployment backups of Intimacy and Seduce. The final
Intimacy candidate/receipt is in the sibling repository at
`build/consumer-compat-20261112-final`. The reusable Autonomous conversion lives in
the sibling `OSF Compatibility Packs/autonomous-settings` directory. The scene registry
test executable now accepts `--inspect <root containing Data/OSF>` to report imported
consumer definitions; it explicitly does not validate asset availability. Asset inventory
across installed mods does not prove profile activation or successful clip decoding.

The offline migration above launched no game or changed a profile. At that checkpoint
MO2 selected `Default`, where AISS, Seduce and Autonomous were all disabled. The later
live follow-up qualifies only the cases and combinations explicitly recorded below.
The original in-game acceptance inventory was:

- AISS: exercise pair/solo triggers, delayed and failed admission, fallback, timed advance,
  stop and redressing. A reserved positive handle does not yet mean playback has begun.
- Seduce/Intimacy: test dialogue and explicit/random entry, Bridge/DownDog navigation,
  voices and callbacks, interruption, equipment/control restoration and save/load. Verify
  configured actor anatomy/access and the existing Haters body-fit requirement; no actor
  setup was silently changed. The old Stage debug helper selects internal segments, not
  global nodes; use Intimacy navigation for node changes.
- Autonomous: confirm the Settings page and setting changes, scene begin/cue/end/node-exit
  handling, initial speed and cleanup. Exercise delayed admission against its IsPlaying
  desynchronization audit, plus interruption and save/load.
- Run these checks with required animation providers enabled, including a pre-upgrade save
  to cover existing Papyrus state. Offline name/arity/member checks do not establish full
  VM compatibility or saved-state migration.

### Copied-profile live follow-up

The final run, `build/consumer-check-20261112/live/runs/20261112-153845-455-Animation-Consumers`,
finished `passed`, with no evidence warnings. All **54 consumer assertions** passed, plus
idle/active save completion and cross-load controls/apparel comparisons. Its copied Default
profile enabled the three consumers, their required animation assets, and the same isolated
Settings host described above. The loaded production Animation hash matches the release
artifact. Production Intimacy was
`10C76CBD998385D9175662434A8504B409CD9BBF6031BA0795F15315F1A0C97C`.
The current Intimacy candidate receipt is `OSF Intimacy/build/consumer-live-20261112-02`.

| Path exercised in the actual installed/rebuilt scripts | Observed result |
| --- | --- |
| Unchanged AISS `AISSStartSceneById` helper | Solo and pair playback, legacy linear advance to the next global node, stop, invalid-ID refusal, controls and apparel restoration; 13 checks |
| Rebuilt Seduce / production Intimacy | Bridge and DownDog start, original entry IDs, encounter ownership, Bridge navigation to `/build`, stop and restoration; 15 checks |
| Unchanged Autonomous quest manager | Bound quest, current Settings writes, solo/pair start, speed 1 after BEGIN, active-scene audit and emergency cleanup; 12 checks |
| Active Seduce plus world replacement | 8 active-start checks, completed quicksave with sidecar, that exact sidecar parsed with five blocks/five loads and no callback failures, 6 post-load checks, controls/apparel equal to the pre-scene baseline |

These invoke the real consumer entrypoints; they do not drive AISS's AI conversation or
Seduce's dialogue UI, or wait for Autonomous's natural scheduling/eligibility scan. Autonomous
requires furniture by default, so its pair test explicitly disabled that requirement only in
private Settings values for the empty fixture cell. Original consumer PEX hashes were checked;
compile-only declarations were never staged over those scripts. The combined registry loaded
136 nodes from ten files with zero problems.

At this earlier checkpoint, save testing established two UI preconditions: dismiss AISS's startup text-entry prompt, and
hide the Intimacy encounter panel before requesting a save. Idle quicksave stalled while the
AISS prompt was open; active quicksave still stalled with the encounter panel open after that
prompt was dismissed. Hiding the panel without ending the encounter allowed the active save
and reload to complete. This is **not** a pass for saving while either UI remains open. Failed
attempts and the interrupted evidence-writer run remain beside the passing run. No native
Animation or Intimacy production fix was needed for the exercised paths.
The latest-host follow-up above fixes and retests the OSF UI encounter-panel case;
this paragraph preserves the original run's limitations.

Test preparation now recognizes the installed male-skeleton folder alias and uses the preserved
Seduce entry IDs instead of retired `/intro` names throughout affected Intimacy fixtures and
expected callback sequences. All ten private smoke scripts, nine production fixtures, two
public Intimacy scripts and eleven Seduce scripts compiled; changed PowerShell files parse.
The rebuilt production Intimacy DLL is byte-identical to the deployed candidate.
After cleanup, all 16 recorded Default-profile/Settings files matched their original hashes,
no consumer test profile remained, and the owned game had exited.

Before release, still perform hands-on acceptance on the intended shipping host combination:

- Trigger AISS through actual conversation, Seduce through dialogue/random selection, and
  Autonomous through its normal scheduler with furniture, location/privacy filters and NPCs.
- Check delayed/failed admission, natural completion, combat/unload interruption, repeated use,
  and an existing pre-upgrade save across a full game restart.
- Inspect animation alignment, blends, multi-actor sync and body/gear fit; listen to voices,
  spatial audio and subtitles. Exercise first-person/zoom restoration and focus loss.
- Use Browser/Settings/encounter controls with keyboard and a physical controller, close/reopen
  panels, and save/reload during normal play. Production Settings 1.2.0 pairing and open-panel
  automated save/load now pass in the latest-host follow-up above.
- Install/upgrade the final archives through MO2, checking settings, pins, alignment migration
  and hotkey rebinding. Other consumers in the November 11 audit are outside this focused pass.

## Installed consumer audit, 2026-11-11

Read-only inspection covered 141 DLLs, 524 PEX files (including private test duplicates),
and eight mod BA2 archives. All 522 loose installed-mod PEX files decoded without parser errors;
the two archived PEX files received string inspection. Native request versions were verified
from installed machine code. Papyrus checks covered function names, argument counts and accessed
struct members, not full type checking, saved VM migration or runtime behavior.

| Consumer | Installed compatibility and remaining work |
| --- | --- |
| OSF Intimacy | Blocked: requests scene 1.5/services 3.5. Current source has 2.0/4.0 headers; build and deploy a matching complete package, then qualify it live. |
| Suit Protocol | Animation integration blocked: requests scene 1.3/services 3.0. Current source has 2.0/4.0 headers; update the installed build and test equipment changes/interruption. |
| OSF Seduce | Blocked through Intimacy. Installed PEX and current source still write `EncounterRequest.SceneId`; current Intimacy source exposes `NodeId`. Migrate/recompile Seduce together with Intimacy, including matching scripts/types/content. |
| AISS | All 28 inspected OSF calls match names/arity; used struct members exist. Test delayed/failed admission, fallback, timed advance, stopping and redressing. |
| OSF Defeat | Scene ABI 1.1 and its 128-byte options prefix are supported. Installed code immediately stops then starts a scene; test pending teardown/admission, repeat defeat, recovery and load. |
| OSF Companions Prototype | Bindings match, but its timer drops the scene handle if `IsPlaying` is false after 0.25 seconds. Retain/cancel pending ownership explicitly and test delayed admission. |
| Animation Browser | Installed scene 2.0/services 4.0 match; offline checks pass. Live qualification remains open. |

Outpost Siege uses unchanged persistence ABI 1.0, not the animation scene API. Body Physics
detects Animation's presence but does not request its scene/services APIs; visual coexistence
remains untested. Snu Snu/Gergel packs are content-only. The original SAF Seduce uses SAF,
not OSF. No additional normal Animation trigger consumers were identified in this scan.

MO2 selected `OSF Testing`, with normal gameplay consumers disabled; `Default` enables
Intimacy and Suit Protocol. No profiles or mods were changed and no game was launched.
Raw local evidence is retained under `build/consumer-audit` (ignored build output).
These findings supersede earlier claims that all sibling consumers were already migrated.

## Published 1.4 compatibility, 2026-11-11

The [compatibility adapter](../V2_MIGRATION.md#published-14-compatibility) changes native/Papyrus code after the
initial documentation-only preparation below. Both production DLLs and fresh PEX are
built/deployed for this change; no game run, commit or publication is implied.
The candidate gate for this revision is `build/smoke/v2-compat14-offline-20261111-01`.
Read its generated `result.json`, `report.md` and archive hashes for actual status;
this reference is not itself a passing receipt. Previous evidence does not qualify it.

New offline coverage includes the frozen published vtable/options prefixes, five
unchanged v1.4 JSON fixtures, graph/linear/use conversion, role inference/templates,
legacy stage launch rules and pinned reload references. All 16 native suites pass in
the focused run. The live compatibility checklist in the linked contract remains open,
especially unchanged consumer PEX/SceneOptions saves and a real ABI-1.2 consumer DLL.
Preparation remains asynchronous for legacy clients too.

## Initial release preparation, 2026-11-11

Current scope: reconcile the 2.0 documentation and run the offline release gate. This step does
not launch the game, deploy to ordinary MO2 mods, publish archives or qualify runtime behavior.
The repaired candidate's authoritative outcome, source fingerprint, case counts and archive hashes
belong in `build/smoke/v2-offline-20261111-02/result.json`, `report.md` and `archive-hashes.json`.
Read those generated files before treating the run as passed; this planned evidence path is not
itself a success receipt. Failed attempts remain retained and retries use a new directory.

```powershell
pwsh -NoProfile -File tools/test-release.ps1 -Offline -Jobs 1 -ForceVerification `
  -OutputDirectory build/smoke/v2-offline-20261111-02
```

The gate builds production engine/Browser DLLs, runs native/Browser/fixture checks, verifies both
archives and the repeated installer matrix, restores production configuration, and checks that
source did not change during execution. Do not edit source or docs while it runs. Reports qualify
only their exact source and binary identities; subsequent changes require fresh evidence.

The initial `v2-offline-20261111-01` run failed its release-validator self-test and packaging:
the local October 20 `OSF.pex` still exported `GetSceneId` instead of the source's `GetNode`.
Its 16 native suites, 169 Browser tests, typecheck/build, SDK checks and private fixtures passed;
the installer matrix could not run without verified archives. The failure report is retained.
All four public/development Papyrus scripts were then recompiled with the canonical CK command;
`tools/verify-papyrus.py` confirmed all 58 native signatures match source and registrations.
No PSC or native source change was required. `OSFTest.pex` remains excluded from release archives.

A separate `npm audit` is retained in the first run's `npm-audit.json`: 15 affected packages
(3 moderate, 5 high, 7 critical, including transitive ratings). Browser verification passing
did not resolve these advisories. Dependency exposure/update review remained a release follow-up;
no dependency upgrade or claim of shipped-runtime exploitability is made by this preparation.
An earlier November 12 recheck reported the same 15 affected packages; its raw report is
`build/consumer-check-20261112/npm-audit-current.json`. The dependency updates in the
latest-host follow-up above supersede this finding: the fresh audit reports zero.

## Migration checkpoint checks

| Check | Result |
| --- | --- |
| Animation production build | Engine and Browser DLLs built with `xmake build -j 1`, exit 0 |
| Animation native suites | `xmake test`: 16/16 passed, exit 0 |
| Browser view | 166 tests passed; TypeScript and Vite build passed |
| Animation private probe build | `animation_smoke=y`, separate `build/v2-smoke`; both DLLs built, exit 0 |
| Intimacy production and private probe builds | Both configurations built, exit 0 |
| Intimacy native suites | 8/8 passed, exit 0; includes audio ownership and API contracts |
| Intimacy content suites | 4/4 passed, exit 0; includes semantic resolution, candidates and active host guards |
| Papyrus | Animation 4, Intimacy public 2, private fixtures 10, Seduce fixtures 9, Seduce 11 and query/handoff example 1 compiled |
| Seduce content | Static content checks passed; conversion retained 8 semantic bindings, 106 beats and 154 voice assets |
| Authoring fixtures | Sidecar schema validation passed; changed PowerShell files parse |
| Generators | D3: 7 nodes; highlights: 161 nodes; unique IDs and resolved routes; changed Python generators parse |

Builds cleared `XSE_SF_MODS_PATH` and `XSE_SF_GAME_PATH` to disable deployment. Private probe
options were restored off, with production output under `build`. Compiler and suite logs are
retained locally in `%TEMP%/osf-v2-01a164fd`. Earlier compilation failures exposed stale API
callers and were repaired before the passing runs recorded here.

## Offline release gate, 2026-10-22

`tools/test-release.ps1 -Offline -Jobs 1` passed with exit code 0 against commit `a98ffb0`.
The retained run is `build/smoke/v2-offline-20261022-01`: `result.json` reports `offline-passed`
and `completeAutomatedSuite=false`. All eleven required offline stages passed, including:

- 16 native suites, 166 Browser tests, typecheck/build, private Papyrus fixtures and importer checks;
- 98 smoke-bench contract checks, 28 release-validation checks, SDK locks and Browser isolation;
- engine and Browser 2.0.0 archives, compiled Papyrus signatures, source/build receipts and hashes;
- all five disposable FOMOD combinations installed twice, preserving synthetic user and other-mod files;
- restoration of production configuration and an unchanged source fingerprint during the run.

The Browser build helper now receives the gate's job limit; it no longer silently uses four
compiler jobs. No game or MO2 action ran. Each later candidate needs its own fresh report and
matching archive hashes; this dated result does not qualify subsequent source changes.

## Contract coverage at the October 22 checkpoint

- The depth-one composer delegates to `PoseMath`. Its fixture uses byte comparisons for
  override/additive parity, nonzero base pads and scale, masked inheritance and declined writes.
  Stacks deeper than one are refused without output writes. The layer-composer change does not
  alter runtime stamping or live-base capture; no runtime layer hookup or multi-layer playback
  is included. Other playback fixes are separate changes.
- Registry tests cover flat nodes, actual segment indices, inherited defaults, retired-schema
  rejection, cross-file routes and immutable publication references. Route validation runs after
  generated/provider nodes are merged; provider addition/removal can change route availability
  without reparsing authored files, while pinned older publications remain valid.
- Scene ABI 2.0 and services 4.0 reject the previous majors. Authored edges and exact requests
  share admission/preparation; cover is a boundary requirement. Per-start policy overrides,
  ownership, cancellation and generation checks remain in that path.
- Intimacy events use global nodes; `Change` now denotes every committed global-node transition.
  Audio voice and contact scopes close at that boundary for both authored and requested changes.
  Contact ownership survives state refreshes/internal segments within one node. Pure tests and
  private harness assertions encode those boundaries.

## Current-candidate live gates

The October 22 migration/offline checkpoint launched no game. Later October 22-23 live runs did
execute, as summarized below and in the sibling qualification record. Those passes qualify their
recorded binaries, not the later merged candidate, role-emitter change or Settings split.

| Gate | Required evidence on the intended release combination |
| --- | --- |
| Foundation and consumers | November 12's 69-case Animation suite and 54 focused consumer checks passed on the combinations recorded above. Broader migrated Intimacy/Seduce continuation, role swaps, manual/automatic progression and refusal/interruption paths still need current-combination acceptance. |
| Camera and input restoration | First-person and nonzero third-person zoom baselines through stop, completion, interruption, handoff and load. Exercise pause/manual combinations, focus loss and auto-vanity separately; retain any reproduction of the unexplained historical failure. |
| Transition/pose quality | Visually inspect seamless and covered changes, the half-turn rotation fix, spine/mask seams, additive base capture, rig/3D rebuilds, multi-actor sync, furniture anchoring and representative creature rigs. |
| Role-emitter audio | Listen to near/far and moving actors, compare listener/role emission, test actor unload and world replacement, cancellation/late decode, ordinary completion tails, mixing and subtitles. Earlier automated audio runs predate the role-emitter change. |
| Browser, Settings and hosts | Latest production Settings and both updated UI editions pass the automated foundation cases above. Still exercise launcher/wheel/keyboard and a physical controller, verify cursor/input return and saving through ordinary controls, and check alignment rebinding, alternate speed keys, and middle-mouse / R3 free-camera rebinding in normal play. |
| Ownership and recovery | Save during active locked/equipped scenes, load and restart, verify equipment/input/camera cleanup, conflicting equipment/weapon demands, props, provider withdrawal, hot reload, failed/cancelled load and save-delete paths. |
| Install and upgrade | Install both candidate archives through the real mod manager in a copied 1.4 profile; migrate custom content/alignment, rebind hotkeys, check pins/preferences through restart. Exercise core-only and missing/incompatible optional-host combinations. |

Use disposable profiles/saves and retain host versions, source receipts, loaded module hashes,
logs and observations. Physical controller, human listening and visual review cannot be closed by
offline tests. Automated game success still leaves the [coverage boundaries](SMOKE_TESTING.md#coverage-boundaries).

Release packaging and the disposable install matrix require a fresh
`tools/test-release.ps1 -Offline -Jobs 1` report with outcome `offline-passed`. The report under
`build/smoke` binds both archives to the exact source fingerprint and binary hashes and records
each installer combination. The dated gate result above supplies that evidence for its recorded source. Actual MO2
installation/upgrade, binary distribution and third-party consumer acceptance remain separate. Old alignment files are preserved but refused by the v2 reader; users must review
and reauthor global-node alignment entries. Multi-layer runtime playback remains deferred.

## Live camera regression, 2026-10-22

The disposable Intimacy qualification reproduced third-person zoom loss with a
stable wheel-selected baseline of 1.0: scene free-camera entry changed it to 0.0,
and cleanup restored camera mode 20 but left zoom at 0.0. The failure is retained
as `q3-h4-zoom-01` / `20261023-010355-849-H4-Active` in the
[Intimacy execution record](../../../OSF%20Intimacy/docs/ANIMATION_2_LIVE_QUALIFICATION.md).
The measured gameplay interval contained only the recorded setup wheel input;
previous unrelated injected events occurred before gameplay.

Commit `f08840c` captures current and target third-person zoom with the shared
camera baseline, restores them after final mode handback, and drops that baseline
on world replacement. It does not change Graph, StampPose or layer composition.
The one-job private preparation gate in `build/smoke/v2-prepared-20261023-01`
passed 16 native suites, 166 Browser assertions, both package checks and all five
repeated installer combinations. It produced these DLL identities:

| Build | SHA-256 |
| --- | --- |
| Production engine | `9D5986F4E10C46473B0CAB60982A67C145D931F7E9DD69989BE743D4C9FF80DE` |
| Instrumented engine | `4A227D7D48D395155C8BE391C136C7A6B112966A80DC4ECE8A3041134CAD9948` |

That preparation preceded the fix commit; its source receipt records the exact
pre-commit revision and files. The foundation runner includes HEAD and documentation
in its source identity, so a fresh post-commit preparation is required before its
next full runtime gate. Never rewrite the earlier receipt to imply it was built
from a later checkout.

## Subsequent live checkpoint, 2026-10-23

The [Intimacy execution record](../../../OSF%20Intimacy/docs/ANIMATION_2_LIVE_QUALIFICATION.md)
records the later results; its chronological entries supersede earlier pending notes:

- The zoom fix passed all 12 nonzero-zoom H4 cases. Q1's 69 assertions, both Q2 interruption
  matrices, Q3 ownership/save/revalidation and automated Q4 checks passed on recorded pairs.
- Q5 fallback and policy cases passed. A separate reopening failure was fixed in OSF UI commit
  `f22ee80f`; the focused live WebView2 test passed on a private UI payload. The broader matrix
  and live CEF acceptance were not repeated with that payload.
- Applicable Q6 automated audio measurements passed. Human listening and physical controller
  review were unavailable; these runs do not qualify the later Animation role-emitter change.
- An Intimacy continuation defect was fixed in `fb6388d`. All seven selected Q7 production runs
  passed on Animation `9D5986F4...` / Intimacy `B5893594...` (1,046 assertions including repeated
  preflights). Older consumer results do not blanket-qualify that newer Intimacy binary.
- `first-person-targeted-01` passed 12 camera cases / 276 assertions with zero injected input,
  observing mode 0 before and after each scene and mode 15 during playback. It used the earlier
  Animation production DLL above with instrumented Intimacy, not the later merged Animation
  binary or a full production pair. No camera code changed in that follow-up.

The historical intermittent first-person failure remains unexplained; the clean repetition did
not establish its cause or qualify auto-vanity. Q8 and full live release acceptance remain open.
The targeted follow-ups preserved normal mods/profiles/saves and stopped at that checkpoint.
