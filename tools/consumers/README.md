# Consumer regression harness

Re-runnable release gate: checks every known dependent of OSF Animation against
the current engine. Durable successor to the one-shot December 2026 audit
(`build/all-consumers-20261202-090857/results.md`), whose probes and checks it
promotes into `tools/`.

## The dependent list

`manifest.json` → `consumers` is the registry: every mod known to consume OSF
Animation, with its Nexus ID (when it has one), how it binds (`native-dll`,
`papyrus`, `content`, `gear`), and where its payload lives locally.

Refreshing from Nexus: the required-by endpoint
(`https://www.nexusmods.com/api/games/4187/mods/17457/required-by`) only lists
mods whose authors *declared* the dependency, and adult-flagged dependents are
hidden unless the session is signed in with adult content enabled — so check it
signed-in, and also sweep the posts tab and the OSF UI / OSF Settings
required-by lists, then reconcile with the manifest by hand. Most real
consumers (AISS, the GE/Snu/Andromas packs, Autonomous) never declared the
requirement.

## Running

```powershell
.\tools\test-consumers.ps1                  # offline audit only (no game)
.\tools\test-consumers.ps1 -Live All        # plus every live scenario
.\tools\test-consumers.ps1 -Live Consumers  # one scenario
.\tools\test-consumers.ps1 -Live Gear -CompareBaseline  # also on published 1.4.0
.\tools\test-consumers.ps1 -Plan            # read-only preview
```

Output lands in `build/consumer-regression-<stamp>/` (`results.md` +
machine-readable reports + live run artifacts). Exit code is nonzero on any
finding.

### Offline audit (`audit.py`)

No game session; covers every consumer with a local payload:

- **Registry inspection** — each `offlineGroups` entry's `*.osf.json` /
  `*.sounds.json` through the standalone production registry
  (`osf-scene-registry-test --inspect`): parse errors, validation problems,
  node/clip counts.
- **Papyrus contract** — every `OSF`/`OSFAdvanced`/`OSFVoice` call and `OSFTypes` struct
  member in consumer bytecode (`pexConsumers`) against the current
  `dist/Scripts` contract. Catches removed/renamed natives and arity changes.
- **Asset coverage** — locates every referenced clip (loose + BA2) and decodes
  it with the native importers (`osf-af-import-test`, `osf-import-test`).

### Live scenarios (`Invoke-ConsumerLive.ps1`)

Background disposable game sessions through the sibling `OSF Test Harness`
(private MO2 profile, pinned save fixture, console-launched compiled probe,
`CHECK <name> <bool>` assertions). Scenario staging recipes and plugin lists
live in `manifest.json` → `liveScenarios`; probe sources in `probes/`.

Probes call consumer scripts that ship no source. Prefer `compileStubs` (a
scenario lists the staged `.pex` files, and `stubgen.py` writes the stubs from
them) over hand-written stubs in `probes/imports/`: a hand stub drifts when the
consumer updates, and Papyrus then rejects the compiled call at runtime. Never
deploy either kind.

`knownFailures` maps a check name to the reason it fails for causes outside
the engine (tracked elsewhere). Those checks are reported as `KNOWN-FAILURE`
without failing the scenario; one that passes is reported as `NOW-PASSING` so
the stale entry gets removed.

Consumers can start their own scenes after load (Suit Protocol's automatic
mode stows the player's helmet ~3s after every load). Probes call `Settle`,
which requires 5s of continuous idle, before claiming actors.

Launch from an interactive shell (a normal terminal). A sandboxed or service
shell can stage everything and then fail when MO2 starts `sfse_loader.exe`
from Program Files (access denied in `MO2/logs/mo_interface.log`), which
leaves MO2 open and blocks the remaining scenarios.

A passing scenario proves its recorded checks, nothing more. Staging a mod is
not testing it:

| Scenario   | Checks | Staged without a check |
| --- | --- | --- |
| Consumers  | AISS 4.01 helper: one solo, one paired scene, invalid-ID refusal. Autonomous 1.2: authored scene, manager start/retain/cleanup | |
| Gear       | Registered gear auto-equip for the AISS Cumstellation add-on and OSF Attachments; AISS 5.0 dance and paired scene; Companions hug | AISS 5.0's first-person camera DLL is not staged |
| GearPolicy | `test/legacy-gear` probe: gear equip, restore, handoff, cancel, authored-slot priority, schema-2 neutrality | |
| Apparel    | Strip policy: schema-1 defaults, forced on/off, schema-2 neutrality, restore after stop and cancel | |
| Packs      | One vanilla cower and one wave emote | GE, Snu Snu and Andromas definitions register only: their clips are not installed, so none of their scenes play |
| Wide       | Companions hug, Defeat down/recover, Intimacy `IsReady`, Suit Protocol helmet-hold request, Seduce (known failure) | Browser, Outpost Siege, Attachments |
| Hosts      | Same checks as Wide | Wide's, plus Body Physics (see Known gaps) |

`-CompareBaseline` first runs each scenario on the published release
(`manifest.json` `publishedBaseline`, verified by hash) and fails on any check
that passes there but not on this build. Packs, Wide and Hosts stage mods that
need the unreleased engine, so they are not compared.

The engine payload defaults to a fresh production staging built into the run
directory; pass `-EnginePath` to test a published or archived build instead
(the runner asserts the loaded DLL hash matches the staged payload).

Requirements: game + MO2 not running, `OSF Test Harness` built
(`.\Test-Starfield.ps1 -Action Build`), CK Papyrus compiler installed.

## Known gaps

- Consumers with no local payload are listed in `results.md` as not covered
  (SIKU, High Heels Framework); download and add payload + checks before
  relying on the report.
- Third-party downloads the Gear scenarios need (AISS 5.0, Cumstellation) live
  under the ignored `build/all-consumers-20261202-090857/downloads`. A cleanup
  already removed AISS 5.0's `X2357SceneCamera.dll`; re-download to cover it.
- Body Physics disables its jiggle when OSF Animation loads first: it finds
  `BGSModelNode::Update` already hooked and refuses to patch. Its log reports
  `jiggle hook UNAVAILABLE`; no check covers it. The published 1.4.0 source
  installs the same hook at plugin load.
- "N scene(s) hidden" log counts are not comparable across versions: 1.4.0
  counts scenes, 2.0 counts every stage node.
- No scenario saves and reloads during a scene.
- Visual/appearance behavior (overlay rendering, physics motion, UI pixels)
  stays unverified by probes; see the Dec 2026 results for what that missed.
