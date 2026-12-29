# Design proposal: simultaneous animation layers

Animation 2.0 plays one OSF graph per actor. Simultaneous layers are deferred to 2.x.
This design lets a gesture affect selected bones while the rest of the body keeps playing
an authored OSF pose. Each layer composes over the result below it. Layer zero uses the
engine pose.

The October prototype tested single-layer byte parity. Commit `bf99a94` removed its unused
composer and fixture. The runtime still samples and stamps through the existing graph.

The contract is stated against the current code so each point is checkable:
`src/Animation/Graph.cpp` (`Sample`, `StampPose`), `src/Animation/PoseMath.h`
(`WriteAdditive`, `WriteOverrideTransition`, `WriteOverrideBlended`, `EffectiveWeight`),
`src/Animation/BoneMask.h`, `src/Animation/FrameClock.h`, `src/Animation/LiveBasePose.h`.

---

## L0. One write point per frame; the stack composes off-buffer

This is the prerequisite for every other point, and the reason a retrofit would be ugly.

Today the rig slot array (`rig->local->data`) is simultaneously **the engine-base source** and
**the output**. Once per `enginePoseRevision`, `StampPose` checks each evaluated slot against
the bytes OSF last wrote there. A matching slot keeps its joint's previously proven engine
base. Other slots capture their fresh transforms independently.

For third-person override masks that leave the legs free, `StampPose` also copies the blended
rotation and translation to each written bone's scene node. Starfield can use these locals
between composes when it attaches a prop or rebuilds the rig. The node keeps its own scale.
The graph checks node names and rig indices before writing, even when the table size is unchanged.

Layer *N* must read what layer *N-1* wrote this frame. Keeping that intermediate pose in OSF
memory preserves the distinction between an evaluated engine base and a layer's output.

**Contract.** The stack composes into OSF's own per-joint buffer and the rig slots are written
once, at the end of the frame's compose:

1. capture `base(0)` from the rig slots once per `enginePoseRevision`, checking prior writes per slot;
2. compose layers bottom-up in OSF memory;
3. write each driven joint to its rig slot once;
4. record the bytes written to each slot.

`displayedPose` and `displayedDriven` store the result and its per-joint driven flags.
`basePoseRevision`, `enginePoseRevision`, `LiveBasePose::Evaluation` and the saved rig-slot
writes guard capture of the engine base.

Allocate layer buffers for the declared maximum depth at bind or stage setup, outside the
stamp hook. **No layer buffer is ever allocated from the stamp hook.** Ordinary capture and
stamp use preallocated storage. The current graph's exceptional compose-time rig rebind
can resize its rig-binding data when the engine replaces the local transform buffer.

---

## L1. What a layer's base is

- `base(0)` is the engine live base: the actor's evaluated pose for this frame.
- `base(N)` is the composite of layers `0..N-1` for this frame, per joint.
- For a joint no lower layer drove, `base(N)` is the engine live base for that joint.

Both write helpers already take the base as a parameter (`a_live` in `WriteAdditive` and
`WriteOverrideTransition`). **The pose math does not change** — only which buffer that pointer
addresses. That is the whole mechanical content of layering, and it is why the math can be
specified now and implemented later without risk of the spec not fitting.

Two consequences to state explicitly, because they are observable:

- `WriteAdditive` preserves the base's scale and pad bytes (`a_slot[15] = liveScale`, pads copied
  from `a_live`). At depth *N* that means the **composite below's** scale propagates, so stacked
  additive layers inherit the bottom layer's scale. Additive scale remains intentionally ignored.
- `WriteOverrideTransition` composes the incoming sample over the base by `strength`, then
  crossfades from the outgoing display by `transition`. At depth *N* the "over the base" half is
  against `base(N)`.

---

## L2. What a mask releases to

**A mask at depth *N* releases its unlisted bones to `base(N)` — the composite below — never to
the engine pose.**

This is the one point that must be stated or depth 1 becomes a permanent special case. At depth 0
`base(0)` *is* the engine pose, so today's documented behaviour ("every other bone stays fully
engine-driven") is the depth-0 instance of the general rule rather than a different rule.

Mechanically: **pre-seed the layer's output with `base(N)` before writing it.** Both helpers have
paths that decline to write — `WriteOverrideTransition` returns false at zero weight or with no
base, and a zero-strength bone is meant to release smoothly — and on a pre-seeded buffer
"declined" correctly means "inherit the composite below" with no extra branch.

Fractional mask weights keep their current meaning, per bone, against `base(N)`:
weight 1 takes the sample absolutely, fractional blends sample-against-base, unlisted inherits.
The feathered-seam masks in `BoneMask.h` therefore feather into the layer below, which is what
makes a torso gesture over an authored position look continuous rather than detached.

---

## L3. How weights compose

Per layer, unchanged in form from today:

- `strength(N, bone) = poseWeight(N) * maskWeight(N, bone)`
- additive uses `EffectiveWeight(transition(N), poseWeight(N)) * maskWeight(N, bone)`
- override passes `transition(N)` and `strength(N, bone)` separately

Rules:

- **There is no stack-wide weight.** A layer's contribution is its own strength against its own
  base. Nothing multiplies across depths; a stack-wide scalar would make a layer's appearance
  depend on how many layers sit under it.
- **Clamp per layer, not once at the end.** Both helpers clamp their inputs to `[0,1]` already;
  that stays per layer so an out-of-range declaration can never reach into another depth.
- **The mask is not applied to the crossfade.** This is already called out in
  `WriteOverrideTransition`'s comment: applying the mask to the transition double-weights
  feathered bones and prevents the incoming layer ever reaching full strength before its snapshot
  disappears. The rule holds per layer.
- Transition weight is **per layer**: each layer owns a `BlendPhase`, `blendClock` and
  `blendDuration`. A gesture fading in does not re-blend the position under it.

---

## L4. Clock ownership

Each layer declares one clock source. The existing types cover all three.

| Source | Behaviour | Use |
|---|---|---|
| `inherit` (default) | the playback session's or solo `SyncGroup`'s clock, exactly as today | layer 0; any layer meant to stay phase-locked to the position |
| `own` | an independent `FrameClock` owned by the layer | a one-shot gesture whose length is unrelated to the position's loop |
| `group:<id>` | a named `SyncGroup` shared across actors | a paired gesture that must stay in step on both participants |

Points that have to be in the contract:

- `SyncGroup` is deliberately **not wrapped** — "each graph wraps by its own clip duration, so
  mismatched lengths share a phase origin". That property is what makes `inherit` usable for a
  layer whose clip length differs from the position's, and it is preserved.
- An `own`-clock layer needs its own `holdClipAtEnd`, so a one-shot clamps at its last frame
  (`localTime = min(clock.time, duration)`) instead of wrapping.
- **Scene speed applies to every clock by default, including `own`.** A layer may not opt out
  silently. Pause is speed zero in practice, and a gesture that kept running through the panel's
  pause would be a visible defect rather than a nuance.
- Owner-token gating (`FrameClock::ShouldAdvance`, `kClockOwnerStaleMs`) applies per clock
  unchanged: `Sample` runs several times per frame per graph and only the owning manager advances
  time. Adding clocks does not add clock reads — `Sample` already takes one timestamp per call and
  shares it.

---

## L5. Lifetime, removal, and what a blend-out lands on

- **A layer blending out lands on `base(N)`**, the composite below it — the layering generalisation
  of today's "blend-out keeps sampling while weight ramps to 0 and lands on the live pose".
- The outgoing snapshot (`blendFromPose`, `blendFromDriven`, `BlendSource::Prepared`) becomes
  per layer. Today's rule "only joints the outgoing stage stamped have a valid snapshot; newly
  masked-in joints blend from live" generalises to *from `base(N)`*.
- A one-shot layer self-removes after its fade completes; a sustained layer persists until removed.
  Removal is queued the way `RemoveFadedGraph` is today rather than taken inside the compose.
- **Removing layer *N* must not disturb layers above it.** They recompose against the new,
  shallower composite on the next frame. This requires that per-joint driven flags are recomputed
  each frame rather than carried across frames — `StampPose` already clears `displayedDriven` at
  the top of every compose, and that must stay true per layer.
- Depth is bounded by a declared maximum (L0's allocation rule). A request that would exceed it
  refuses with a readable reason at request time, never mid-frame.

---

## L6. What is per layer and what stays per role or participant

| Declaration | Scope | Why |
|---|---|---|
| clip, `poseMode`, `poseWeight`, `mask`, blend time, loop/hold, clock source | **per layer** | these are what a layer *is* |
| `preserveBones` | **per role**, and outranks every layer | it means "never write this bone"; a per-layer exclusion would let a higher layer reintroduce a bone the role excluded |
| world placement, anchor, offset, alignment delta | **per participant** | a gesture does not move the actor; placement belongs to the body, not a layer |
| role filters, `equip`, anatomy requirements | **per role** | casting is settled before any layer exists |

Data shape: a playback segment's per-participant arrays (`anims`, `poseModes`, `poseWeights`,
`masks`, `placements`, indexed by participant, applied at the stage switch in `Sample`) become
indexed by **(participant, layer)**, except `placements`, which stays per participant.

---

## L7. Single-layer conformance

When implementing a layer stack, compare a single layer against the production helpers in
`PoseMath.h`. Cover masked joints inheriting the engine base, override and additive output,
zero weight, rest-pose input, and exact preservation of scale and pad bytes. A declined write
must leave the pre-seeded joint unchanged. Reject unsupported stack depths before writing.
The prototype fixture is available in Git at `eadc656:test/LayerPoseTest.cpp`.

## L8. Ordering authority

Content declares a layer's **slot class**, and the runtime orders the stack deterministically by
slot class, then by request order within a class. Two independent callers adding gesture layers
must not be able to produce a frame-order-dependent pose.

This matches the arbitration rule OSF Intimacy's provider model already uses: one owner per
domain, deterministic arbitration, conflicts logged. The slot-class set itself is content-neutral
and intentionally small; naming it is part of the 2.0 design, not of this contract.
