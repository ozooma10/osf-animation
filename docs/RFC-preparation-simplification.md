# RFC: Simplify scene preparation and actor-state ownership

> **Version renumbering (2026-12-02):** before release, the unpublished development numbers were
> renumbered to the first published ones: motion schema 3 → 2, scene ABI 3.0 → 2.0, engine services
> 6.0 → 1.0, catalog schema 5 → 1 and compact provider input 2 → 1. Numbers in the dated entries
> below are the development numbers in use at the time.

Written 2026-12-01 against `dev` at `be95daa1` (OSF Animation) and `0538d2f` (OSF Intimacy).
Revision 3, the same day, after a second source review. The services 6.0 implementation follows this revision. See [preparation](PREPARATION.md) and [actor state](ACTOR_STATE.md) for the current contract. The migration checklist below describes the intended qualification, including live checks.

## Summary

Scene preparation (H3), actor-state ownership (H2) and their engine-services ABI were built
on 2026-10-20/21 as a general multi-provider transaction system. Exactly one provider exists,
OSF Intimacy. This RFC reduces the provider protocol from four phases to `plan`, `ready` and
`finish` plus an optional final commit check, removes the public actor-state mutation API
that no production code calls, and moves resource exclusivity into Intimacy. Every
player-visible behavior and the existing final admission guarantee are kept.

Do it before 2.0 ships, as one coordinated move to **engine services 6.0**. None of these
APIs has shipped: `main` and tag `v1.4.0` contain no preparation or actor-state ABI. After
release, the append-only policy freezes every slot.

### Changes from revision 1

1. **The final admission guarantee stays.** Revision 1 dropped the commit guard and revision
   compare on the grounds that `ready` would be the last call before commit. That fails with a
   second provider, ignores Intimacy's cross-thread device reports, and the active-playback
   poll (250 ms, skipped while preparing) would only catch a bad destination after its enter
   events fired. The guard becomes an optional callback pair in the preparer struct.
2. **Major version bump.** Revision 1 kept services 5.0. Negotiation accepts any host with the
   same major version and an equal or larger table, so a rebuilt client could bind to an older,
   larger 5.0 host and call through shifted slots. Compaction requires 6.0.
3. **Reservations keep two levels.** Intimacy's replacement must reproduce Animation's split
   between a scene's committed reservations and an attempt's tentative ones.
4. **Cleanup and gear are proven first.** `BeginEdit`/`FinishEdit` go only after a test proves
   scope close restores a partially applied, failed attempt. Gear keeps a per-request result.
5. **Audio is out of scope.** The Test Harness calls the D3 probes by command name.

Journal and revision removal is deferred to a later, measured step (see "Deferred").

### Changes from revision 2

1. **Once-only Validate work lands in `commit`, not `ready`.** Intimacy's Validate does more
   than checks: it blesses the validated actor snapshot, reserves the finisher and runs the
   body check in its strict mode. `ready` is re-polled every drain, so that work moves into
   `commit` (see "Where Intimacy's Validate work goes").
2. **Revisions are recorded after provider `ready` approvals**, as today's Ready hook records
   them after the providers. Recording before them would let a `ready` that mutates managed
   state refuse its own attempt at the commit compare; the contract now also forbids such
   mutation in `ready`.
3. **The equipment status array is per-provider**: only the receiving provider's
   `RequirePreparedEquipment` calls, matching `ReadPreparedEquipment` today. Engine-added
   role defaults and authored actions are not included.
4. **Reservation releases are observable.** The move trades Animation's authoritative release
   at scene termination for a mirror that must not miss the event, so the Intimacy ledger adds
   a live-reservation dump and the acceptance tests add a terminated scene.
5. **Smaller contract notes.** `plan` losing `Pending` is listed under "What this gives up",
   and `SetPreparationFailure` is accepted from the commit callback so a refused commit
   names itself.

## What must keep working

1. **Dress actors before playback.** Authored equipment actions, role default equipment and
   Intimacy's required items are applied before the destination animation starts. Optional
   gear and optional hides yield to required items.
2. **Refuse impossible scenes cleanly.** A conflict or missing required item refuses before any
   exit effect fires, so a manual transition resumes the untouched source.
3. **Wait for readiness.** Playback waits for actor 3D and every provider's own checks, bounded
   by the shortest provider timeout (at most 5 seconds).
4. **Final admission guarantee.** A late change to managed H2 state or Intimacy metadata after
   readiness refuses the attempt before destination playback and its begin/enter events.
5. **Restore without clobbering.** Scene end restores only what OSF changed, never deletes an
   item OSF did not add, and does not undo equipment another party changed meanwhile.
6. **Keep scene state out of saves.**
7. **Playback-side preparation.** Clip decoding before the switch, holding the source pose while
   waiting, covered transitions and node exit/enter event ordering.

## Current use

Intimacy production code is `src/Engine/`; `src/Testing/` holds probes. Engine-services 5.0
actor-state and preparation slots:

| Slot | Intimacy production use | 6.0 |
|---|---|---|
| `CreateActorStateScope`, `AcquireActorEquipment`, `ReleaseActorStateClaim`, `ReleaseActorStateGroup`, `CloseActorStateScope`, `ReconcileActorState`, `ReadActorStateRevision` | none (probes only) | removed |
| `ReservePreparationResource` | `Inventory.cpp`, one toy adapter | removed; moves into Intimacy |
| `GuardPreparationCommit` | `Preparation.cpp` | removed; becomes preparer callbacks |
| `ReadPreparedEquipment` | `Gear.cpp` | removed; becomes a status array in the ready context |
| `RegisterScenePreparer`, `UnregisterScenePreparer` | `Preparation.cpp` | kept; registers version 3 preparers |
| `RequirePreparedEquipment`, `SetPreparationFailure` | `Preparation.cpp`, `Apparel.cpp`, `Gear.cpp`, `Inventory.cpp` | kept |
| `ReadScenePreparation` | `Apparel.cpp`, `Events.cpp`, `Osf.cpp` | kept |
| `ReadActorEquipment`, `ReadActorInventory` | six engine modules | kept unchanged |
| `ReadActorStateChanges` | `ActorSnapshots.cpp` | kept (see "Deferred") |

That is 10 of 18 slots removed. The table is compacted in 6.0, which also drops the null
`reservedClipSceneProvider` placeholder from `be95daa1`. Audio and every other slot are
unchanged. Suit Protocol uses only `Post`, `Subscribe` and scene speed but must re-vendor and
rebuild because offsets move. No other project under `C:\Modding\Starfield` uses engine services.

## Why the current design is larger than its job

- **Four phases for one provider.** Plan, Apply, Ready and Validate assume several providers
  each mutating private backends. Intimacy's Apply makes no changes, and its Plan never
  returns Pending.
- **Edit transactions that termination may already cover.** `BeginEdit`/`FinishEdit` snapshot
  selected scopes for selective rollback. Any failure after equipment is applied terminates the
  scene, and termination closes the session scope. Step 1 tests whether that close is a full
  substitute (see "Equipment ownership").
- **A public ownership API with no owners.** Persistent scopes, claim handles and group
  release were built for third-party device mods. None exist; Intimacy's production code routes
  all equipment through preparation, and only its probes create scopes.
- **Per-provider scopes and a resource ledger in the engine** for exclusivity that only one
  provider ever requests.

## Target design

### Preparer version 3

```cpp
struct PreparedEquipmentResult {          // one per this provider's RequirePreparedEquipment
    const ActorEquipmentRequest* request; // call, in call order; borrowed for the callback.
    ActorStateStatus status;              // Ok applied; Missing/Conflict skipped (optional only)
};                                        // Engine-added role defaults/authored actions excluded.

struct PreparationContext {               // version 3, borrowed for the callback
    std::uint32_t size, version;
    // ... existing attempt, provider, scene, kind, origin, covered, nodes, stages, actors ...
    const PreparedEquipmentResult* equipment; // this provider's requests; ready, commit and
    std::uint32_t equipmentCount;             // release only; else null
};

struct ScenePreparer {                    // version 3
    std::uint32_t size, version;
    std::int32_t  order;
    std::uint32_t timeoutMs;
    // Once per attempt. Declare equipment with RequirePreparedEquipment. Approve or Veto;
    // Pending is not available (see "What this gives up").
    PreparationDecision (*plan)(const PreparationContext*, void* context);
    // Polled once per frame drain after apply — every provider, every drain, until all
    // approve in the same drain. Approve, Pending or Veto. Re-entrant; must not mutate
    // managed actor state. Once-only final work belongs in commit.
    PreparationDecision (*ready)(const PreparationContext*, void* context);
    // Optional pair. commit runs exactly once, only in the drain where every provider's
    // ready approved, in provider order, after Animation's final reconciliation. Return
    // false to refuse; SetPreparationFailure is accepted here. Must not mutate gameplay;
    // checks and internal reservations that release undoes are fine. release runs exactly
    // once for every entered commit, in reverse order, before finish, rollback and scene
    // events, even after false or throw.
    bool (*commit)(const PreparationContext*, void* context);
    void (*release)(const PreparationContext*, void* context);
    void (*finish)(const PreparationContext*, PreparationOutcome, void* context);
    void* context;
};
```

The `commit`/`release` pair has the same contract as today's `PreparationCommitGuard`. It moves
into the struct so a provider declares it once instead of registering it from Validate on every
attempt. Intimacy's existing `AcquireCommit`/`ReleaseCommit` and its metadata publication lease
are reused unchanged.

### Attempt flow

All steps run on Animation's verified frame drain.

1. **Plan.** Call every provider's `plan` once, in order. Build the combined equipment change
   list in today's order: provider required items, role defaults and authored entry actions,
   optional items, optional hides.
2. **Preflight.** `PreviewPlan` dry run and playback resource preparation. A refusal fires no
   exit effects, so a manual source resumes.
3. **Apply.** Fire node exit, then apply the change list. Record each request's status.
4. **Ready loop**, once per drain until every provider approves in the same drain:
   1. Wait for every cast actor's 3D; reconcile each actor's inventory once.
   2. Call each provider's `ready`. Any Veto refuses; any Pending waits for the next drain.
   3. Record each actor's H2 revision, after provider approval as today's Ready hook does.
      Recording before the providers would let a mutating `ready` refuse its own attempt at
      step 5.3; `ready` must not mutate managed state regardless.
5. **Commit**, in the same drain where every `ready` approved:
   1. Check actor 3D and reconcile each actor once more, as today's final reconciliation does.
   2. Call each provider's `commit`, in order. Any false refuses.
   3. Compare H2 revisions with step 4.2. Any change refuses with
      `actor-state-changed-after-validate`. This catches a `commit` callback that breaks its
      no-mutation contract, the case the existing fixture probes deliberately.
   4. Publish playback.
   5. Call `release` in reverse order for every entered `commit`.
6. **Finish.** Call `finish` in reverse order, then publish scene events.

The ordering from final reconciliation through publication is today's, unchanged. Failure
after step 3 terminates the scene, as today.

Removed from the coordinator: the Apply and Validate phases, the `Guard` registration path,
and the `"transition-cover-timeout"` string comparison (replaced by a `timedOut` flag).
`beforeCommit` and `checkCommit` survive as steps 5.1 and 5.3.

### Where Intimacy's Validate work goes

Validate today is not only checks. It also blesses the validated actor snapshot
([Preparation.cpp:299](../../OSF%20Intimacy/src/Engine/Preparation.cpp:299)), reserves the
finisher, and runs the body check in its strict mode (`phase == Phase::Validate`). None of
that belongs in `ready`, which is re-polled every drain:

- **Once-only checks** — `ValidatePrepared` and the strict body check — run in `commit` and
  refuse by returning false. An item still pending at the all-ready drain refuses instead of
  waiting, which matches today: the coordinator already fails a Pending returned from Validate.
- **The finisher reservation** also runs in `commit`. It is internal Intimacy state, so it does
  not break the no-gameplay-mutation contract, and `release` drops it on a refused attempt.
- **The repeated checks** — gear capture, clothing, device reports, inventory, lenient body
  readiness — stay in `ready` and now run every drain while waiting, where today they stop at
  Intimacy's first approval and Validate re-checks once at the end. That is stronger (an early
  approval can no longer go stale under another provider's Pending) and heavier; step 4
  includes a profiler pass over a waiting attempt.

### Equipment ownership (internal only)

`ActorState::Store` stays as Animation's internal claim table without its public mutation ABI.

Keep: session scopes with group lanes (apparel, held, authored, one lane per provider);
first-observed baselines; "OSF added this copy" provenance; restore on last release;
`PreviewPlan`, `ApplyPlan`, `Reconcile`; save suspension; world reset; revisions and the change
journal; lost-readback tracking and the ambiguous-external-change rule.

Remove:
- the public scope, claim, reconcile and revision shims in `ActorStateAPI.cpp`
- the `Persistent` lifetime and its save-window special case. Only the public API creates it.
- per-provider scopes, replaced by a provider lane in the scene's session scope
- `BeginEdit`/`FinishEdit` and selective rollback, **only after** the step 1 cleanup test passes

`CloseScope` today reconciles only actors that still hold a claim in that scope
([Store.cpp:331](../src/ActorState/Store.cpp:331)). After a partial apply whose readback failed,
an actor can be left with pending records and no claim. The likely fix is for scope close to
also reconcile actors with pending records. The step 1 test decides.

### Resource exclusivity moves into Intimacy

Intimacy keeps a map from resource key to holder, with two levels that reproduce Animation's
current finish logic ([SceneRuntime_Preparation.cpp:448](../src/Scene/SceneRuntime_Preparation.cpp:448)):

- **Committed:** keys held by a scene's current playback.
- **Tentative:** keys reserved by an in-flight attempt. A key conflicts with any other scene's
  committed or tentative hold.

On `finish(Committed)`, the attempt's keys become the scene's committed set, and keys only the
previous node used are released, even though the scene handle survives. On any other outcome,
only the attempt's tentative keys are dropped; the source keeps its committed set. Scene end
and world reset release everything.

Animation's ledger today releases at scene termination authoritatively, whether or not anyone
listens; a mirror that misses the event silently blocks a key until world reset. Intimacy
therefore adds a live-reservation dump to its probe surface so a leaked key is findable.

Acceptance: a manual transition from A to B reserves B's item and fails preflight. A resumes
with its original reservation, and another scene can immediately acquire B's item. A scene
terminated after commit releases its committed set.

### Gear outcomes

`Gear::Capture` reads the `equipment` array from the ready context instead of parsing
`ReadPreparedEquipment` JSON. The status answers "did my optional request succeed," which is
what decides the gear carried into the next internal stage. Worn state is a different fact:
it describes the actor, not the outcome of Intimacy's request.

### Test-only H2 injection

The commit-guard fixture injects late changes through the public scope API being removed
([HatersProbe.cpp:41](../../OSF%20Intimacy/src/Testing/HatersProbe.cpp:41)). It does so from
inside its own preparer callbacks, so the replacement must be callable in-process; a file-based
mailbox command cannot hit that window. Before removal, export a small test table from
`OSF_ANIMATION_SMOKE` builds only (for example `OSF_RequestEngineTestAPI`) with create-scope,
acquire, release and close. Instrumented Intimacy probes request it and fail clearly when it is
absent. Release builds export no injection path.

### Engine table

Services **6.0**: v3 preparer, the context additions above, the 10 slots removed and the table
compacted. Requests for 5.x return null, so mixed development installs fail cleanly. Intimacy
and Suit Protocol re-vendor `OSFEngineAPI.h`, `OSFActorState.h` and `OSFPreparation.h` and
rebuild together with Animation.

## What this gives up

- A public API for third-party device mods to protect worn items. Design it when such a mod
  exists, against its real needs.
- Engine-level resource exclusivity between independent providers. Each provider would manage
  its own keys; only Intimacy reserves any today.
- Multi-phase participation (separate apply and validate callbacks) for future providers.
- `Pending` from `plan`. A future provider that needs asynchronous planning data waits in
  `ready` or vetoes; Intimacy's plan is synchronous today.

## Migration steps

Tests come first so each removal has a pass/fail gate.

**1. Acceptance tests against current code.**
- Reservation handoff, in Animation's coordinator tests: the A-to-B preflight failure above,
  success releasing A-only keys while the handle survives, and termination releasing the
  committed set.
- Cleanup: partial apply followed by a failed inventory readback, then scene termination,
  restores the actor. Run with `FinishEdit` (passes today) and record which mechanism restores.
- Gear parity: for applied, missing and conflicting optional items, record today's
  `ReadPreparedEquipment` statuses. Step 4's status array must report the same values.
- Commit guard: confirm `Test-ProtectedBelt.ps1 -CommitGuard` passes on the current pair as the
  baseline (24 cases; 4 controls commit, 20 late changes refuse).

**2. Test-only injection path.** Add the smoke-only test table; switch the Intimacy probes and
the commit-guard fixture to it; rerun the step 1 commit-guard baseline.

**3. Intimacy reservations (Intimacy only, current ABI).** Implement the two-level map and test
it with the same handoff cases. It runs alongside `ReservePreparationResource` until step 4.

**4. Services 6.0 (both repos in lockstep).** v3 preparer and coordinator; equipment status
array; slot removal and compaction; Intimacy splits its Validate work between `ready` and
`commit` (see "Where Intimacy's Validate work goes"), registers `commit`/`release` in the
struct, drops `ReservePreparationResource` and `ReadPreparedEquipment`; Suit Protocol
re-vendors and rebuilds.
Verify: native suites in both repos, browser boundary test, both DLL configurations, the
commit-guard fixture ported to v3 (same 24-case expectation), the reservation and gear tests,
and live start, handoff, node, internal-stage and covered-transition cases plus a save during
preparation, an item still pending at the all-ready drain (must refuse through `commit`), and
a profiler pass over the re-polled `ready` of a waiting attempt.

**5. Store simplification (Animation only).** Remove `Persistent` and per-provider scopes; remove
`BeginEdit`/`FinishEdit` only if the step 1 cleanup test still passes, adding the pending-records
reconcile to `CloseScope` if needed. Rewrite `osf-actor-state-test`'s persistent-owner cases
around session scopes.

**6. Docs.** Rewrite `ACTOR_STATE.md` and `PREPARATION.md`; update `API.md`, `V2_MIGRATION.md`,
`EQUIPMENT_MIGRATION.md`; in Intimacy, `ACTOR_SNAPSHOTS.md`, `H4_COMMIT_GUARD.md` and `CONTRACT.md`.

## Implementation verification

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

## Deferred

**Journal and revision removal.** Intimacy's snapshot invalidation and active-playback poll use
the change journal; the commit check uses revisions. Removing them would mean rereading inventory
instead. Decide later, after measuring:
- the game-thread cost of rereading a realistic cast's inventory on the 250 ms poll
  ([ActivePlayback.cpp:97](../../OSF%20Intimacy/src/Engine/ActivePlayback.cpp:97)), and
- whether candidate selection (`Candidates.cpp`, via `ActorSnapshots::Current`) still rejects
  stale state without journal-driven invalidation.

**Audio probe retirement.** Not part of this RFC. The Test Harness drives `d3-qualification` and
reads `wwiseTrace` (`scenarios/IntimacyAudioQualification.ps1`, `IntimacyAudioRecovery.ps1`).
Retiring the probes is a separate decision, made together with those harness changes.

## Size estimate

Rough, from current line counts.

| Area | Today | After |
|---|---|---|
| `ActorState/Store.*` | ~590 | ~470 |
| `SceneRuntime_Preparation.cpp` | ~610 | ~460 |
| `Preparation/Coordinator.*` | ~310 | ~210 |
| `ActorStateAPI` + `PreparationAPI` | ~225 | ~110 |
| Actor-state and preparation slots | 18 | 8 |

Roughly 400–500 lines out of Animation. Intimacy gains a small reservation map (~60 lines) and
loses its JSON gear parsing and per-attempt guard registration; its probes move to the smoke-only
test table.
