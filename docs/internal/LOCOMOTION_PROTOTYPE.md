# Starfield locomotion prototype

**Is a pose-matched stop or pivot visibly more grounded and just as responsive as the best movement we can already get on Starfield 1.16.244?** Build one playable experiment for the third-person player, on foot, on level ground, in normal gravity, with the weapon holstered.

The test route is a straight jog down a ship corridor, a 180° reversal at a floor seam, then a stop at a hatch close enough to activate it. The two authored behaviors are **jog to stop** and **jog to reverse**. Vanilla supplies starts, steady walking and jogging, collision, facing, acceleration and stopping distance. A brief movement tap is a control case. Combat, traversal, and zero-G are places to hand control back.

## 1. Record the movement we have to beat

Use a disposable save in the local **OSF Testing** profile. Pick a corridor with visible floor seams and a fixed camera distance. Save the starting position, outfit, input device, frame cap, load order and game/mod versions with the captures. Record the route in both configurations.

- **Vanilla locomotion.** Use stock movement and stock animation graphs.
- **Stride directional movement.** Enable directional movement and disable its camera and slide features. Use a separate launch with the appropriate graph files winning. Record Stride's settings and version. Stride already plants and turns on sharp reversals using Starfield animations. [Stride description](https://www.nexusmods.com/starfield/mods/18791?tab=description) · [Feature switches](https://www.nexusmods.com/starfield/mods/18791?tab=posts)

Try the stop and reversal from both parts of the stride. Mark which foot bears weight, when the actor first responds, which way the body faces, and whether the boot slides against the seam. Check what a reverse input does with the chosen camera angle. Compare pivots only on trials where the actor actually turns around. Record backpedaling as a separate behavior. If both baselines already look and feel right, identify a repeatable defect before investing in a selector.

## 2. Prove one interruptible transition

Select a small set of retargeted clips from Epic's Game Animation Sample, acquired directly from Fab. Aim for one forward jog reference, stops that accept either supporting foot, and enough pivot entries to cover both support phases. Inspect the source to confirm that coverage. Before exporting, retain each candidate's entry time, foot contacts, root travel and facing change. Use this data to align and score the pose. Starfield continues to move the actor. The local AF exporter drops root-motion curves and events. [Epic sample](https://www.fab.com/listings/880e319a-a59e-4ed2-b268-b32dac7fa016) · [Exporter limits](../../../Tools/glb2af/README.md)

Audition a single stop first. OSF's documented mobile playback settings are `placement: "followActor"`, `playerInputLock: false`, `camera: "none"`, and `sceneControls: false`. Check scale, foot height, facing, and how the pose returns to the live jog when the player immediately moves again. Use the same clip in clothing and a spacesuit. [Scene settings](../SCENE_SCHEMA.md)

For the playable test, use a development-only movement component. First log the movement request, actual horizontal velocity, actor facing and current foot pose against the same frame. Verify that releasing or reversing input is visible in time to choose a transition. Then play the stop from one fixed entry while input and collision stay live. Verify a weapon draw, boost, interaction and OSF scene can take over immediately. OSF currently plays one graph per actor. Establish one owner and a reliable release path before trying continuous selection. If input or a clean handoff cannot be observed on this build, record the missing capability and keep the clip audition as the result of this stage. [OSF playback design](LAYER_CONTRACT.md)

## 3. Add the smallest useful matcher

Use one prototype build with two selectable modes. Both use the same clips, native movement, event detection, blend settings and interruption rules. Restore the vanilla graph files for these runs.

| Mode | What happens on a stop or reversal |
| --- | --- |
| Fixed entry | Detect the maneuver and choose its authored default clip and start frame. Let a reversal use its turn direction. |
| Matched entry | For the same maneuver and direction, score a short list of authored entry frames. Compare foot position and velocity in actor space, the supporting foot, and near-future travel direction and speed inferred from input and actual velocity. Pick the closest plausible entry. |

Trigger a stop on input release while the actor is still moving. Trigger a pivot when the requested travel reverses and the actor begins a native hard turn. Check that panning the camera or moving the stick inside its dead zone does not trigger either. Precompute the candidates once and search at the transition. Verify that playback actually starts at the requested frame. Keep the choice through that step unless the player changes intent or another action takes over. Return to native motion when there is no plausible match. Log the selected clip, entry frame, contact foot and release reason. [Epic's pose and trajectory selection](https://dev.epicgames.com/documentation/unreal-engine/game-animation-sample-project-in-unreal-engine)

## 4. Play and score the comparison

Run **vanilla, Stride, fixed entry and matched entry** through the same route. Start with keyboard and one outfit. Capture three stops and three reversals on each supporting foot per configuration. Alternate the prototype modes and shuffle the labels for visual review. Then play the leading variant against the strongest baseline with a controller and in a spacesuit. Include a gentle stick release, rapid reverse-and-cancel, a weapon draw or boost mid-pivot, hatch activation, a camera switch to first person and a save reload. Check ordinary footstep timing as well as pose recovery.

| Question | Evidence to keep |
| --- | --- |
| Does the foot stay planted? | From first weight-bearing contact to lift-off, measure horizontal boot travel relative to the floor. Use world positions when available or estimate in boot lengths against the seam in fixed-view video. Compare medians by maneuver and supporting foot. |
| Does it obey input? | Count frames from input to the first native speed or direction change and, separately, to the first visible pose response. Compare stopping distance to the hatch and note missed taps, extra steps and activation failures. For video-only timing, include an input indicator and report to the nearest captured frame. |
| Does it hold up in play? | Record which unlabeled take looks better and which configuration feels better under direct control. Keep frame times for the route and flag repeatable hitches at selection. Record whether each interrupt succeeds on the first input. |

**Advance matching** if it consistently reduces planted-foot drift beyond capture noise against fixed entry and the stronger external baseline on at least one maneuver, holds up on the other, and the tester prefers it in direct play. Use one frame at a 60 fps cap (about 17 ms) as the initial tolerance for added response delay. Require comparable stopping distance, successful handoffs and no repeatable selection hitch. Treat noisy or contradictory results as inconclusive and rerun only the affected comparison.

**Keep the simpler transition** if fixed entry feels and looks as good as matching and improves on the external baselines. **Stop or narrow the experiment** if vanilla or Stride wins, or if planting the boot requires slowing the player's physical response. The useful deliverable is a short set of labeled captures, a one-page scorecard and a decision for each maneuver. A win on stops alone is enough to pursue stops alone.
