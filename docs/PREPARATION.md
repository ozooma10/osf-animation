# Shared scene preparation

Engine services **6.0** coordinates equipment and playback for scene starts and destination changes. Consumers supply their own admission policy and attachment checks.

## Admission and observable completion

Every registered-scene start (native, Papyrus, matched or Browser), ad-hoc files/staged start,
same-cast handoff, explicit/edge/automatic node transition, and runtime-owned internal playback
stage change enters the same coordinator. Standalone low-level animation playback without a
scene owner has no scene preparation contract.

A nonzero start handle now means **reserved and queued**, not already playing. A true transition
result means **accepted for preparation**. Actors are exclusive from reservation through
termination. Definitions and the exact destination cast are retained for the attempt. Source
motion freezes on the verified frame drain while readiness is pending; speed and user pause
remain independent. Sampling hooks only queue stage requests and hold the current stage.

Successful `SCENE_BEGIN`, `NODE_TRANSITION` and destination `NODE_ENTER` follow preparation
and playback admission. An internal playback segment does not invent a node-enter event.
A rejected queued start emits `SCENE_END` with interrupted/cancelled cause, without a preceding
begin/enter, so callers holding its reserved handle receive a terminal acknowledgement.
World replacement emits no old-world scene events.

Subscribe to lifecycle events before issuing a start. Native callers can also use
`ReadScenePreparation` through `Post`. Its copied JSON text contains
`{scene,status,reason,pending,playing,attempt?}`. Status is `pending`, `committed`,
`vetoed`, `failed`, `cancelled`, `timed-out` or `owner-withdrawn`.
Before the first drain, a pending attempt ID can be zero. Playing reports a published runtime
playback identity; it is not renderer evidence. Terminal results are retained with the bounded
ended-roster cache, and disappear on world replacement or handle retirement.

## Covered node transitions

`ReplaceNode` with `OSFTransitionOptions.covered = true`, or an authored edge with `covered: true`,
uses the same admission, roles, scopes and failure policy as a seamless transition. Null roles with
zero count retain positional order. Invoke caller transitions on the verified `Post` drain.

The runtime acquires one exclusive screen-fade token, posts a 250 ms fade-out, and waits
300 ms before preparing the destination. It holds source motion during preparation and holds
destination clip/stage progression through reveal. Pose blending still advances at speed zero.
Once every participant graph has stamped the full destination pose, it posts a 500 ms fade-in,
then releases the hold and token. A five-second deadline from acceptance bounds
preparation and blending; the fade service has a separate six-second held-fade safety cap.
These deadlines run on frame time and are checked on engine frames: any gap between two
frames counts at most 100 ms, so a pause, focus loss or long hitch neither consumes them nor
authorizes a late commit on resume. Both run on one process frame clock, advanced once per frame
by the frame hook, which stands still for a save window (see the preparer contract). `startedMs`
is on this frame clock, not wall time.

`ReadScenePreparation` additionally returns `cover: null` or `{phase,token,startedMs}`, with
phases `closing`, `preparing`, `blending`, `revealing`. `pending` includes the cover lifetime;
`status: committed` and `NODE_TRANSITION` can precede reveal completion. New handoffs are refused
until release. Authored OSF fade actions cannot override the token. Another held OSF fade refuses
admission; direct game/third-party fades outside this service are not arbitrated.

Cancellation, veto, timeout and lost ownership release cover and use the normal conservative
stop/rollback policy. World replacement revokes the token and clears the held engine fade latch
before loading; old callbacks cannot release a newer token or commit into the new world.
The coordinator does not add camera restoration, pool selection or content-specific pose policy.

## Preparer contract

Register a version-3 `ScenePreparer` on the verified frame drain. Registration copies the descriptor. Keep the callbacks and their context alive through unregistration and outstanding finalizers. Registrations survive world replacement. The coordinator copies the provider list at the start of each attempt and sorts by ascending order, breaking ties by registration order. Withdrawing a provider cancels its attempts and stops its committed scenes.

All callbacks receive a borrowed context with attempt and provider tokens, scene, kind, origin, coverage, both destinations and the exact ordered cast. Copy anything needed beyond the callback.

1. **Plan.** Each provider runs once and approves or vetoes. Declare up to 256 equipment requests for destination actors through `RequirePreparedEquipment`. Animation previews the combined equipment plan and prepares playback resources before firing exit effects. Destination clips that are not yet in the import caches are decoded on a worker before the attempt begins (resource reads stay on the game thread); the source is held at its current pose meanwhile, so it neither fires timed marks nor completes, and after two seconds the attempt proceeds and decodes the remainder inline.
2. **Apply.** Animation fires the source exit when applicable and applies the change list. Required provider items, authored equipment, optional equips and optional hides retain their priority. Each provider has its own lane within the scene equipment scope.
3. **Ready.** On each drain Animation checks cast 3D and reconciles inventory. Each provider polls its readiness and returns Approve, Pending or Veto. All must approve in the same drain. The borrowed `equipment` array reports this provider’s requests in submission order. Optional equips may report Missing or Conflict. Readiness callbacks must leave managed actor state unchanged.
4. **Commit.** Animation records actor revisions after all approvals and reconciles once more. Each optional `commit` runs once in provider order and may refuse or hold a short publication lease. Animation compares revisions after the callbacks, immediately before publishing playback. Each entered commit receives a reverse-order `release`, including on refusal, cancellation or exception. Both callbacks can inspect equipment results. An unreported external inventory change can only be detected when observed.
5. **Finish.** Each provider whose plan was entered receives a reverse-order `finish` after release and before scene events. Consumers promote tentative reservations on Committed, discard tentative reservations on refusal, and release committed reservations at scene end. World replacement revokes old-world state.

The shortest registered timeout bounds the entire attempt, up to five seconds. The coordinator checks the deadline between external calls. An on-time publication runs to completion. Call `SetPreparationFailure` during plan, ready or commit to supply a diagnostic. A preflight refusal can resume an untouched manual source. A failure after application starts terminates the scene and closes its equipment scope. Automatic boundaries terminate on refusal. Saving suspends pending preparation and scene equipment for the save window: no attempt starts or is polled inside it, and the attempt, cover and held-fade deadlines do not count it, however many frames it spans. A save window with no end event is closed after 30 seconds of running frames. Equipment that was already applied is restored for the save and reapplied afterwards, so `ready` can report Pending again.

For equipment provenance, restoration and observation limits, see [actor state](ACTOR_STATE.md). See the [preparer regression results](RELEASE_2.0.0_ACCEPTANCE.md#preparer-regression-runs-2026-12-02) for the measured commit and cleanup behavior.
