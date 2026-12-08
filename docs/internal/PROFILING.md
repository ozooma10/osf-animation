# Profiling OSF Animation

Two complementary tools:

| Tool | Answers | Binary |
| --- | --- | --- |
| **Profiler override** (in-house) | Which OSF systems cost what, per frame and per event, on every thread: named scopes, lock waits, allocations, counters, frame cost; a Perfetto timeline | A separate development-only DLL deployed as an MO2 override |
| **WPR/WPA CPU sampling** | Where CPU time goes at function level, including inside the engine and third-party code | The ordinary shipping DLL, unmodified |

## The shipping DLL carries no instrumentation

Every profiling macro compiles to nothing (or to the plain statement it wraps) unless the build is
configured with `--profiling=y`. The production configuration is `--profiling=n` (the default), and
the profiler core (`shared/Profiling/*.cpp`) and engine host (`src/Profiling/*.cpp`) are not compiled
into it at all.

Release safety:

- Every profiling build embeds the marker `OSFAnimationProfilingBuild`. `Test-InstrumentedDll`
  (`tools/ReleaseRules.ps1`) rejects it, so the packager, the smoke bench and the game scripts refuse
  to ship or stage it.
- Production build receipts record `profiling=n`. Every scripted `xmake f` passes `--profiling=n`.
- `osf-profiler-test` compiles `test/ProfilerNoopTest.cpp` without the define and checks that the
  production expansion has no side effects and that the lock macro is an ordinary lock.

When the instrumentation was added (2026-10-22), the production DLL was compared with one built from
the previous commit: identical `.text` size and identical function set (7370). The only code
differences were source-line constants in log calls whose lines moved, branch targets in one
function that moved, and one register-allocation change caused by such a line constant. Repeat the
comparison when you add instrumentation with anything other than the macros below.

## Build and enable the profiler override

With Starfield closed, from this repository:

    pwsh -NoProfile -File tools/profiling/Build-ProfilingOverride.ps1

The script configures `build/profile` with `--profiling=y`, builds only the engine target, deploys
`OSF Animation.dll`, its PDB and a `meta.ini` to `<mods>\OSF Animation Profiling`, checks that the
normal mod's DLL did not change, and restores the production xmake configuration even on failure.
The override contains nothing else; it inherits scripts, schemas and content from the normal mod.

In MO2, enable **OSF Animation Profiling** at a higher priority (lower in the left pane) than
**OSF Animation**; the Conflicts tab must show it winning `SFSE/Plugins/OSF Animation.dll`. Disable
it after profiling. The normal mod is never touched, so no rebuild is needed to go back.

The SFSE log confirms the override:

    [Profile] OSFAnimationProfilingBuild: development-only profiler build of OSF Animation. Never ship or package this DLL.
    [Profile] capture started (stats) at load; commands go to ...\SFSE\OSF\profiles\command.json

## Capture modes

| Mode | Records | Cost per scope* |
| --- | --- | --- |
| `off` | Frame times only: the overhead baseline | about 1 ns (one relaxed load) |
| `stats` | Per thread and scope: count, total, min, max, log2 histogram, allocations; OSF time per frame; counters and gauges | about 45 ns |
| `trace` | `stats` plus a per-thread event ring (default 131072 events, 4 MB per thread) for a timeline | about 45 ns |

\* Measured by `osf-profiler-test` (it prints the numbers) on the development machine. Two
`QueryPerformanceCounter` reads dominate.

The override starts in `stats` at plugin load, so the first dump includes boot and registry loading.

## Run the performance budgets

For a reproducible run on the configured Starfield test machine, close the game and MO2, build the profiling
override, then run the following command from this checkout. A fresh menu launch isolates pre-load
startup. A second launch loads the pinned save for a cold import, synchronized eight-actor playback,
a suited contact target, first-person arms, and camera input sent to the handshaken game window.

    .\tools\profiling\Test-ProfileWorkloads.ps1 -Interactive

On a shared test machine, let the sibling desktop watcher serialize launches with other tests.

    & '../OSF Test Harness/Submit-StarfieldTest.ps1' -Action script -ScriptPath 'OSF Animation/tools/profiling/Test-ProfileWorkloads.ps1' -ScriptArgs @('-Interactive') -TimeoutSeconds 1800

The runner uses the sibling **OSF Test Harness**, its built native plugin and input helper, its
initialized pinned save and Settings fixture, and its configured MO2 installation and source profile.
It requires OSF UI, OSF Animation Browser, the game-version Address Library, the private Settings
host, Auto Load, the Creation Kit Papyrus compiler, and sibling PapyrusSource imports. Set
`-HarnessRoot`, `-PapyrusImports`, or `-ProfileDll` to override local paths.
`-BrowserModRoot` stages a complete Browser candidate in the disposable profile. The run records
the staged native DLL and Browser view asset hashes for matching a capture to its build. Use `-ExpectedHash`
to require a particular profiling DLL SHA-256. The runner compiles its own test script, generates
the GLB and WAV fixtures, and reads the AF clips and prop model from the installed base game.
It stages a temporary MO2 profile, output mod and copy of the pinned save. The camera workload
briefly takes foreground for mouse movement, actor focus and recenter controls. Other workloads
can run in the background, for example `-Workload idle,paired,eight-actors`.
The first-person fixture readies a vanilla Cutter to keep the player arm rig active. Use
`-Workload first-person -FirstPersonState Sheathed` for a separate diagnostic run on the same
save. The runner checks the scene handle, player playback and weapon state after the measurement.
The camera case records both its steady orbit window and a separate `camera-release` capture
for the return to first person.

Use `-FaceRefusal` for the separate refused-load facial-performance diagnostic.
It issues the engine's `qload` command in a fresh private save directory with no quicksave, then checks the debug log for face restoration and the refusal. If `-Workload` is also supplied, the
selected budget windows finish before the diagnostic game starts. Its outcome is in
`diagnostic-result.json` alongside the retained logs.

Results are in `build/profiles/<run>-AnimationProfiling/`. The directory contains the loaded
binary and workload hashes, machine information, source profile mod list, plugin logs, raw `captures/<scenario>.stats.json` files,
and `gates.json` with each budget result. A failed workload or threshold gives a nonzero exit. After an operational failure the runner retains its partial capture and logs, then starts the next selected case from the pinned save in a fresh game.
Compare matched windows across runs with `Test-ProfileBudget.ps1 -BaselineDirectory`.

To investigate a catalog hitch in the frame queue, capture the same reload, matchmaking and
Browser-open sequence with the trace recorder.

    .\tools\profiling\Test-ProfileWorkloads.ps1 -CatalogTrace

The catalog workload adds a playable, uniquely tagged solo node to its already mounted private
fixture. It verifies that matchmaking first returns no match, reloads, checks the returned authored
node count against the startup count plus one, then checks the exact new scene ID and opens Browser.
`reload-publication.json` retains both matches, counts and fixture hashes. The runner restores the
original fixture bytes after the check. Its stats gate measures the **longest real game frame
that intersects the reload**, from request through terminal completion across threads. The limit
is **33.33 ms**, alongside the **16.67 ms** maximum main-thread drain. The frame measurement uses
the full interval between frame boundaries, including gaps over 250 ms. A frame that starts
before the request or ends after completion still counts if it overlaps. The gate requires one
marker pair and continuous finalized frame coverage from the start of the request through completion.
`gates.json` includes the worst frame number, wall time, overlapping frame count and reload duration.

The standalone trace run retains `captures/catalog.trace.json.gz`, matching trace-mode stats and
`reload-frames.json`. It independently checks marker overlap on the trace timeline. In Perfetto,
inspect that frame on the **Frames** track and its work on **Game Main** and the worker threads.
For older captures taken while `Registry.ReloadAll` was fully synchronous, the following command
uses the historical scope as the interval. Contemporary captures use the explicit markers.

    .\tools\profiling\Measure-ReloadFrames.ps1 -TracePath <catalog.trace.json.gz> -LegacySynchronousScope -MaxFrameMs 33.33

Use a dedicated profiling game session. Choose the same save, cell, visible actors, content packs,
camera, resolution, frame cap and log level for each revision. Record the game version, installed
override DLL SHA-256, machine and workload with the results. Start a fresh output directory for
each repetition. The capture script uses the running override and accepts a PowerShell workload
from a game harness or time for the operator to perform the actions.

    $run = 'build/profiles/candidate-1'
    $cases = (Get-Content tools/profiling/budgets.json -Raw | ConvertFrom-Json -AsHashtable).scenarios
    $cases.GetEnumerator() | ForEach-Object { "{0}: {1}" -f $_.Key,$_.Value.workload }

    # First, while the initial profiling window is still open at the main menu.
    .\tools\profiling\Measure-ProfileScenario.ps1 -Scenario startup -Directory $run -Focus
    # Load the desired save and settle the camera before capturing idle.
    .\tools\profiling\Measure-ProfileScenario.ps1 -Scenario idle -Directory $run -Focus
    # Warm the two-person scene and keep both actors in view throughout this window.
    .\tools\profiling\Measure-ProfileScenario.ps1 -Scenario paired -Directory $run -Seconds 30 -Focus

Repeat with the workload specified for each remaining scenario. For **contact**, start the scene
or change the contact target's worn equipment during the window so the capture includes surface
measurement and sustained hand solves. For **scene**, exercise cue, audio, equipment, prop and
navigation actions during the same window. For **cold-import**, restart the game or clear clip
caches before the capture and play a previously uncached GLB and AF. `-Workload { ... }` runs
after the window opens. The duration includes the supplied actions and extends until they finish.
The wrapper restores the prior auto-dump setting and recording mode. Starting a scenario opens
a new recording window; save any earlier measurements first.

    # A full run requires every configured case. Print a JSON report for archiving.
    .\tools\profiling\Test-ProfileBudget.ps1 -Directory $run -ReportPath "$run/budget-report.json"
    # Compare against a previous matched run, or explicitly select a subset.
    .\tools\profiling\Test-ProfileBudget.ps1 -Directory $run -BaselineDirectory build/profiles/baseline-1 -Scenario paired,eight-actors
    pwsh -NoProfile -File test/ProfileBudgetTest.ps1

The first failing capture is retained and the command exits with an error. The full evaluator
reports all selected cases, including missing samples. A harness using `Invoke-Profiler` directly
can copy the acknowledged dump to `<run>/<scenario>.stats.json` with the exact scenario label.
Use `Show-ProfileStats.ps1` on the raw dump to inspect individual scopes and allocation sites.

The checked-in policy sets **initial engineering targets** for aggregate time inside instrumented engine code.
These numbers can be adjusted for a supported machine or content size with `-PolicyPath` on both
scripts. At 60 Hz, the 0.5 ms paired-scene p95 target amounts to about 3% of a 16.67 ms frame
in aggregate OSF work across threads. The eight-actor target is 1 ms. Named event maxima catch
infrequent work such as catalog reads and imports that frame percentiles can hide. Catalog refresh
also limits each game-main-thread queue drain to 16.67 ms, one complete frame at 60 Hz. The gate
requires the named scopes, the sustained pose-stamp rate, and actor graph counts where specified.
It also requires completed first-person pose writes, attached props, applied hand solves and skinned
vertices in their respective scenarios. A function that exits early cannot satisfy those counters.
It checks lock waits and allocations on the warmed paired path. Steady windows reject any gap
over 250 ms. Load and startup cases retain gaps in the report. Each case requires at least
120 or 300 finalized non-gap OSF samples and 95% finalization of the timed frames.

Each run must use a single game version and profiling DLL build. The report records the
loaded DLL's CodeView GUID and PDB age for each sample. This distinguishes rebuilds that
share the same plugin version. A baseline can carry a different build ID on the same game version.
Baseline comparisons flag each budgeted timing metric that exceeds its previous value by both
30% and 0.05 ms. These allowances are configurable. Compare several independent matched windows
to establish repeatability; a single pass covers the selected scenes, hardware and content.
Historical dumps that predate `buildId` or `frames.osfSamples` can be explored with
`Show-ProfileStats.ps1`. The budget gate needs both fields to qualify a comparison. The Browser scenario
measures the engine API, provider and frame-queue cost. Use a Chromium performance trace for the
Browser document and WPR/WPA for engine calls, scheduling and end-to-end frame stalls.

### Measure Browser rendering offline

Run from the repository root with an installed Edge or Chrome and the UI's npm dependencies.
Schedule this separately from a live engine capture so the two processes can use the same CPU
without competing during a measurement.

    npm --prefix extensions/browser/ui run bench -- --report ../../../build/browser-render-budget.json

To compare two packaged builds under the same display conditions, run the same benchmark for
each unpacked Browser view directory. Each report records the hash of the bundle it served.

    node extensions/browser/ui/bench/run.mjs --view "<path to the directory containing index.html>" --report build/browser-package-budget.json

This builds the shipping UI bundle, launches an isolated headless Chromium profile on loopback,
and supplies the recorded catalogs from `extensions/browser/ui/fixtures/live`. A small host
adapter delivers the two documents through the view's 64 KiB chunk decoder and supplies a matching
single-player cast. The workload requests real catalogs, types a broad and narrow search into the
production input, and opens the largest matching result group. Missing result rows, missing paints,
or a timed-out workload fail the run.

The output reports Chromium's first contentful paint since navigation, catalog delivery until the
populated list has had a render opportunity, and input-to-render times for searching and opening a
group. The interaction measures include two animation frame callbacks after the expected DOM update.
The first navigation warms the process. Ten subsequent navigations contribute nearest-rank p50 and
p95 times. The p95 limits in `extensions/browser/ui/bench/budgets.json` are adjustable engineering
targets. `--samples`, `--browser` and `--policy` override the measured navigation count, Chromium path
and budget file. `--report` retains the raw samples, thresholds, fixture and view bundle hashes,
runtime and browser identity. This measures the renderer locally. The in-game OSF UI bridge,
native addon and GPU composition still require an in-game capture.

## Commands

`tools/profiling/Invoke-Profiler.ps1` writes `command.json` into the profiles folder and waits for
the game to acknowledge it in `status.json`. The game reads commands about once a second from its
frame hook. **Starfield pauses while unfocused**, so switch to the game after issuing a command, or
pass `-Focus`.

    # Fresh timeline capture of a two-actor scene
    pwsh -NoProfile -File tools/profiling/Invoke-Profiler.ps1 -Command start -Mode trace -Label two-actor -Focus
    # ...play the scene...
    pwsh -NoProfile -File tools/profiling/Invoke-Profiler.ps1 -Command mark -Label climax -Focus
    pwsh -NoProfile -File tools/profiling/Invoke-Profiler.ps1 -Command dump -Show -Focus

| Command | Effect |
| --- | --- |
| `start [-Mode stats\|trace]` | Reset the window and record in that mode. `-RingEvents` (1024..4194304) sizes new trace rings. |
| `stop` | Stop recording (frame times continue). Data stays until `start` or `reset`. |
| `dump [-Reset]` | Write the dump files; `-Reset` starts a new window afterwards. `-Show` prints the stats. |
| `mark -Label x` | A labelled instant on the trace timeline. |
| `reset` | New window, same mode. |
| `status` | Report only. |

`-AutoDump on|off` applies with any command. **Automatic dumps** are on by default: at every scene
end (`scene-end-<id>`) and after every world replacement such as a save load (`world-reset-<reason>`,
written on the first frame after the load so the load is inside the window). Each automatic dump
resets the window, so every scene gets its own file. A world reset that ends several scenes produces
one dump. In trace mode the copy at dump time runs on the game thread and can take tens of
milliseconds; that hitch is the profiler's, and it lands outside the dumped window.

Without the script, write the same JSON yourself (write a temporary file, then rename it to
`command.json`):

    { "command": "start", "mode": "trace", "label": "orbit", "autoDump": false, "ringEvents": 262144 }

A stale `command.json` from an earlier session is deleted at startup. A file that is not valid JSON
after three polls is renamed to `command.rejected.json`.

## Output

Everything lands in `<Documents>\My Games\Starfield\SFSE\OSF\profiles\`:

| File | Content |
| --- | --- |
| `<yyyyMMdd-HHmmss>-<label>.stats.json` | Aggregates (schema 1): capture window, frame distribution, every scope, counters, threads, allocation hot spots |
| `<yyyyMMdd-HHmmss>-<label>.trace.json.gz` | Trace mode only: Chrome trace-event JSON, gzip-compressed |
| `status.json` | Current mode, label, last command and last dump; rewritten after every command and dump |

Each dump also logs a `[Profile]` summary in the SFSE log: window and frame count, frame-time and
OSF-per-frame percentiles, the top 10 scopes by total and by maximum, the top allocation sites, and
the written paths.

### Reading stats

    pwsh -NoProfile -File tools/profiling/Show-ProfileStats.ps1 -Path "<profiles folder or .stats.json>"
    pwsh -NoProfile -File tools/profiling/Show-ProfileStats.ps1 -Path after.stats.json -Compare before.stats.json -Category Anim

`-SortBy total|max|mean|count|allocs|perFrame`, `-Top n`, `-AsJson`. With `-Compare`, each scope gets
the change in total and mean time against the baseline, which is the before/after check for an
optimization.

### Reading a trace

Open `https://ui.perfetto.dev`, choose **Open trace file**, and pick the `.trace.json.gz` (it reads
gzip directly; `chrome://tracing` also works). Tracks:

- **Frames** show `osfUs`, the aggregate time spent inside top-level OSF work across threads during
  the frame, using the same samples as the stats file. `calls` counts recorded root events beginning
  in the frame. `spill` flags a recorded root event that continued past the frame end.
  `gap` identifies intervals longer than 250 ms.
- **Game Main (...)**: the frame-maintenance thread: `Frame.*`, `MainQueue.Task` and everything the
  frame drain runs (`Scene.*`, `Prep.*`, `API.*`, Browser addon work posted through the engine).
- Job threads (named by the engine, or `thread-<id>`): `Anim.GraphUpdate`, `Anim.Compose` and their
  children, with `Lock.*` waits nested inside.
- **OSF Audio Worker** threads: `Audio.Job*`.
- Counters and gauges appear as counter tracks.

## What the numbers mean

- A **frame** is the interval between two passes of OSF's frame hook after Main's update. At each
  boundary the profiler samples cumulative top-level OSF elapsed time on every registered thread,
  including ongoing scopes. **OSF ms/frame** sums the differences since the previous boundary.
  A scope spanning several frames contributes to each interval it overlaps. A standalone lock
  wait reports its elapsed time at acquisition and is charged to the frame in which it completes.
  The total includes waits and simultaneous work on multiple threads. `osfShareOfFrame` divides
  that aggregate by frame time. Use the trace and WPR/WPA to identify scheduling and critical-path stalls.
- Frames longer than 250 ms (loading screens, pauses, focus loss) are **gaps**: counted, but excluded
  from the percentiles.
- `callsPerFrame` is count divided by frames in the window. `Anim.GraphUpdate` runs for every
  animated actor update in the loaded area (about 7 per actor per frame) while any OSF graph exists,
  and `Anim.Compose` for every skeleton compose. Use `Anim.GraphUpdate.Hit` and
  `Anim.GraphUpdate.Miss` to distinguish updates for actors with an OSF graph from the other actor updates.
- `Lock.*` entries are time spent **waiting** to acquire. `*.Hold` scopes (`Anim.PlayPrepared.Hold`,
  `Anim.StopAll.Hold`, ...) are time spent holding GraphManager's exclusive state lock, during which
  every actor's animation update waits.
- Allocations count global `operator new` calls (and requested bytes) on the calling thread inside
  the scope, children included. The profiler's own first use on a thread allocates its tables and,
  in trace mode, its ring: that shows up once per thread.
- A trace ring that wraps keeps the newest events. `Show-ProfileStats` warns when a ring wrapped
  inside the window; raise `ringEvents` or dump sooner.

### Measuring the profiler's own overhead

For an engine-free scope microbenchmark, run `xmake run osf-profiler-test --overhead-bench`
after building the tests. It prints measurements for off, stats and trace modes and is excluded
from the default test run because it has no pass/fail criterion.

Play the same scenario three times with `start -Mode stats`, `start -Mode trace` and `stop` (off),
dump each, and compare frame times with `Show-ProfileStats -Compare`. The off capture still records
frame times. For a comparison against the shipping DLL, use the WPR/WPA workflow below on both DLLs.

## Instrumented scopes

Names are `Category.Sub.Leaf`; the category is the text before the first dot.

| Category | Covers |
| --- | --- |
| `Frame` | The frame hook and each tick: drain, camera, fade, subtitle, graph maintenance |
| `MainQueue` | Every task the frame drain runs (`MainQueue.Task`), batch size gauge |
| `Anim` | Animation-update hook (lookup, `Sample`, mark/end queueing, flush), compose hook (`StampPose`, recovery binds, root pin), `Graph::Sample` (advance, stage switch, bind), `StampPose` (ozz sampling, unpack, live-base capture, bone writes), maintenance (anim-driven flags, stall scan, stranded sweep), exclusive-lock holds |
| `Lock` | Waits on GraphManager's state lock (shared/unique), graph locks and sync-group locks |
| `Scene` | Timed marks, fire/cue/action/sound/camera dispatch, native and Papyrus event relay, start, navigation, transitions, cover polling |
| `Prep` | Preparation start/poll/plan/commit/finish, coordinator pump, each provider and phase |
| `Load`, `Import` | Clip load (cache hit/miss counters, bytes), resource and rig reads, GLTF gunzip/sanitize/parse/skeleton/animation, AF parse/build, BA2 reads, duration probes |
| `Registry`, `Boot` | Content, sound, gear and requirement registry loads with their sub-passes, discovery, provider publish, pack reload, the kPostDataLoad steps |
| `API` | Engine services reads, JSON send size, catalog build, clip-provider rebuild, posted frame callbacks |
| `Launch`, `Match`, `Anchor`, `ActorState`, `Equip` | Scene launch, matchmaking, anchor resolution, actor-state plans and inventory reads, equip calls |
| `Save`, `Persist` | Save begin/end, equipment save window, sidecar save/load, form-delete sink, form-ID resolution |
| `Papyrus` | Every native in `OSF.psc`/`OSFAdvanced.psc` (`Papyrus.<NativeName>`) |
| `Audio`, `Input` | Sound play, worker job prepare/commit, queue depth; engaged input processing and verb dispatch |
| `Camera`, `Contact`, `Prop` | Orbit stepping, worn mesh measurement, surface publication and hand solving, prop attachment |

The `Anim` scopes include procedural twist and first-person stamping. The
`Anim.Maint.ActiveActors` gauge samples graph count during frame maintenance.

Registry file preparation runs on the loader and up to three workers in batches with at most
1 MiB of discovered input. Larger files run individually. `Registry.File.Prepare` includes the
mounted file open, handle size, bulk read and parse. `Registry.File.Wait` measures how long the
loader waits for an ordered result. `Registry.File.Visit` and `Registry.File.DestroyJson` measure
serial conversion and document destruction. The loader's elapsed time includes waits that can
overlap worker scopes. Use the per-thread totals and trace timestamps to attribute that overlap.
These scope names aggregate all four registry types. `Registry.LoadAll.ResolveLegacyUses`,
`BucketProblems` and `RetainAvailability` cover the motion registry's remaining validation and
clip availability work. Loader scope durations include time waiting for I/O or scheduling.
Use WPA's CPU and file I/O views to distinguish them.

The Browser addon DLL is not instrumented; its work that runs through the engine's frame queue is
measured as `MainQueue.Task` and `API.*`.

## Adding instrumentation

Include `Profiling/Profile.h` (the `shared` folder is on every include path):

| Macro | Production expansion | Use |
| --- | --- | --- |
| `OSF_PROFILE_SCOPE("A.B")` | nothing | Time the rest of the enclosing block |
| `OSF_PROFILE_CALL("A.B", expr)` | `(expr)` | Time one expression and yield its value; use instead of wrapping a call in a lambda |
| `OSF_PROFILE_LOCK(Type, var, "Lock.X", mutex...)` | `Type var{ mutex... }` | Declare a lock and record the wait |
| `OSF_PROFILE_COUNTER("A.B", delta)` | nothing | Running total |
| `OSF_PROFILE_GAUGE("A.B", value)` | nothing | Sampled value (min/max/last) |
| `OSF_PROFILE_TASK("A.B", callable)` | `(callable)` | Name a queued task or job; the scope opens when it runs |
| `OSF_PROFILE_THREAD_NAME("name")` | nothing | Name the calling thread in captures |

Rules:

- Names are string literals. Use a new `Category` only for a new subsystem.
- Never put side effects in macro arguments: production does not evaluate them. `OSF_PROFILE_CALL`
  is the exception; it evaluates its expression exactly once in both builds.
- Instrumentation must not change behavior: no logging, extra locking or extra work added around a
  scope. The profiler itself only allocates and takes its registry lock the first time a thread or
  site is seen.
- Limits: 512 instrumented sites and 256 threads per process; extra ones are counted as dropped and
  reported in the stats.
- `src/Profiling/ProfilerHost.h` (`OSF_PROFILE_HOST_*`) is only for the frame hook, plugin load and
  the automatic dump points.

## CPU sampling with WPR/WPA

Windows Performance Recorder and Analyzer are part of the Windows Performance Toolkit. Start
Starfield normally, load the state to measure, then run an elevated PowerShell from this repository:

    .\tools\profiling\Capture-Cpu.ps1 -Label camera-orbit

Reproduce for 10-20 seconds and press Enter in the PowerShell window. The script saves a compressed
ETL under build/profiles, configures the local normal and profiling-override PDB directories ahead of
Microsoft's symbol server, and opens WPA. In WPA:

1. Add **Computation > CPU Usage (Sampled)**.
2. Filter Process to Starfield.exe.
3. Load symbols, group by Stack, and find OSF Animation.dll frames.
4. Use inclusive samples to find expensive call trees and exclusive samples to find leaf work.

Recording has system-wide sampling overhead only while WPR is active. If capture fails, the script
cancels its named WPR session instead of leaving a recorder running.

References: [WPR command line](https://learn.microsoft.com/windows-hardware/test/wpt/wpr-command-line-options),
[WPA symbols](https://learn.microsoft.com/windows-hardware/test/wpt/loading-symbols),
[Perfetto UI](https://ui.perfetto.dev), [trace event format](https://docs.google.com/document/d/1CvAClvFfyA5R-PhYUmn5OOQtYMH4h6I0nSsKchNAySU).
