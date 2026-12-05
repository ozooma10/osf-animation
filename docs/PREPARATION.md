# Scene preparation

OSF reserves the cast before starting playback. Register your scene callback before calling a start
function. A nonzero handle means OSF accepted the request. Wait for `SCENE_BEGIN` before acting on
the playing scene. If preparation fails or the start is cancelled, you can receive `SCENE_END`
without a begin event. Loading another world clears the old scene without sending callbacks.

## Changing nodes or stages

OSF holds the current pose while preparing the destination. A successful request can still fail
during preparation. For a node change, `NODE_TRANSITION` and the destination's `NODE_ENTER` confirm
the switch. A stage change within the same node emits neither event.

A manual transition refused before OSF applies any changes can resume the source. Once application
has started, failure ends the scene and releases its equipment. Refusal at an automatic boundary
also ends the scene.

## Writing a native preparer

Use a preparer when your plugin needs equipment or an attachment ready before playback starts.
Register a `ScenePreparer` (descriptor version 3) with `RegisterScenePreparer` from an engine `Post`
callback. The engine services ABI is 1.0. See [OSFPreparation.h](../src/API/OSFPreparation.h) and
[OSFEngineAPI.h](../src/API/OSFEngineAPI.h).

| Callback | What your plugin does |
|---|---|
| `plan` | Approve or veto once. Declare up to 256 equipment requests for actors in the destination cast with `RequirePreparedEquipment`. OSF checks the combined plan before it applies equipment. |
| `ready` | Check your attachment or other prerequisites after OSF applies equipment. Return `Pending` to check again next frame, `Approve` to proceed, or `Veto` to stop. Keep this check read-only for managed equipment. |
| `commit` / `release` | Optional pair. Use `commit` for a final check or to hold a resource while OSF starts playback. Every entered `commit` gets a `release`, even if it refused. |
| `finish` | Handle the outcome for every attempt that entered your `plan`. Keep successful reservations until scene end and discard tentative ones on failure. |

The context lists actors in destination role order. During `ready`, `commit`, and `release`, it also
contains your equipment results in request order. Copy anything you need after the callback. See
[equipment requests and restoration](ACTOR_STATE.md).

Preparers run in ascending `order`, with registration order breaking ties. Every preparer must
return `Approve` from `ready` in the same frame. OSF calls `release` and then `finish` in reverse
order before sending scene events. The shortest provider timeout applies to the attempt (maximum
five seconds). Saving pauses the timeout and equipment checks. Use `SetPreparationFailure` to tell
the caller why your plugin refused.

Registration survives a world load. Unregistering cancels attempts involving your preparer and stops
scenes it helped commit. Keep your callbacks and context alive until unregistration and outstanding
callbacks finish.

## Covered node transitions

Set `OSFTransitionOptions.covered` on `ReplaceNode`, or `"covered": true` on an authored edge, to
change nodes behind a fade. OSF needs exclusive use of its screen fade. It holds the destination
until all participants have reached their new pose, then fades back in.

For diagnostics, call `ReadScenePreparation` through `Post`. It reports `status`, `reason`,
`pending`, `playing`, and the attempt ID when available. During a covered change, `cover.phase` runs
through `closing`, `preparing`, `blending`, and `revealing`. A node can already be committed while
the screen is still fading in. Wait for `pending` to clear before requesting another handoff.
