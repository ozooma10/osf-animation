# Scene schema (`*.osf.json`)

To register a solo animation, save this as `Data/OSF/MyPack/wave.osf.json` and point `clip` at your animation:

```json
{ "schema": 2, "id": "mypack/wave", "clip": "OSF/Anims/Wave.glb" }
```

OSF loads these files anywhere under `Data/OSF` at startup and on `OSF.ReloadPacks()`. JSON comments are allowed. A **node** is the definition you start by ID. A **stage** is one segment of its timeline. A running **scene** keeps its handle as it moves between nodes. For published 1.4 packs, see [v2 migration](V2_MIGRATION.md#published-14-compatibility).

## Files and node IDs

Use `nodes` to put several definitions in one file. This example plays an intro once, then loops an idle until the player chooses **Finish**.

```json
{
  "schema": 2,
  "pack": "My Greetings",
  "clipRoot": "OSF/Anims",
  "roles": [{ "name": "speaker" }],
  "nodes": [
    {
      "id": "mypack/greeting",
      "tags": ["greeting"],
      "clip": "Intro.glb",
      "edges": [{ "when": "end", "to": "mypack/idle" }]
    },
    {
      "id": "mypack/idle",
      "unlisted": true,
      "clip": "Idle.glb",
      "loops": 0,
      "edges": [{ "id": "finish", "label": "Finish", "to": "$end", "default": true }]
    }
  ]
}
```

Node IDs are global and case-insensitive. Prefix yours with your mod name. `pack` groups content in the Browser. File defaults apply only to nodes in that file. A node can override its `name`, `clipRoot`, cast, placement, controls, camera, and matchmaking settings.

| Matchmaking field | How OSF uses it |
| --- | --- |
| `tags` | Combines file and node tags, ignoring case and duplicates. Put entry tags on the nodes you want a query to start. |
| `priority`, `weight` | Among nodes matching the tags, cast and anchor, the highest priority wins (default `0`). OSF draws from that tier by weight (integer `1`–`1000000`, default `1`). |
| `unlisted` | `true` excludes a node from ordinary matchmaking. It remains available by ID and as an edge destination. |

At file level, `section: "library"` puts content in the reference catalog. For a Browser emote or default Quick Access wheel entry, tag a listed, solo, free-space node `player.emote.<name>` and give it a natural ending. The wheel uses the suffix as its label. `immersion` is an ordinary tag used by the shipped pack.

## Clips and stages

Each node needs exactly one of `clip` (one actor, one stage) or `stages` (one or more stages). Give every stage one clip per role, in cast order. Omit `roles` to infer anonymous roles from the first stage.

```json
{
  "schema": 2,
  "id": "mypack/handshake",
  "clipRoot": "OSF/Anims",
  "roles": [{ "name": "lead" }, { "name": "partner", "offset": { "heading": 180 } }],
  "stages": [
    ["ReachA.glb", "ReachB.glb"],
    { "name": "Shake", "loops": 2, "clips": ["ShakeA.glb", "ShakeB.glb"] }
  ]
}
```

A clip can be a Data-relative path or an object with `file`. For a named animation inside a GLB or glTF, use `{"file":"Wave.glb","anim":"WaveLeft"}` or `"Wave.glb:WaveLeft"`. Use `clipRoot` to share a path prefix. `naf:Wave.glb` resolves under `Data/NAF`. Object clips also accept a premeasured duration in seconds (`sec`, positive) and per-stage role overrides (`offset`, `mask`, `preserveBones`).

A stage can be a clip array or an object with `clips`. Optional `name` and `tags` label the stage in the Browser. Stage indices start at zero.

| Stage timing | When the stage advances |
| --- | --- |
| Omit timing | Plays through once. |
| `"loops": 3` | Completes three cycles. `"loops": 0` keeps playing until a timer, route or caller moves it on. |
| `"timer": 4.5` | Advances after 4.5 seconds. |
| `"hold": true` or `"hold": 0.5` | Freezes on the last frame or at the given fraction (`0`–`1`). Use a timer or manual advance to leave. A frozen stage rejects `loops`. Timed marks up to the held position fire once. |

For a configurable count, use `"loops": {"global":"MyPack.esm|0x800","default":3}` on a stage or node. OSF reads the game global on each node entry. A missing global or a value outside the integer range `0`–`2147483647` uses `default`, which must also be in range. When a stage has both a timer and a loop count, the first limit reached advances it. A caller's `LoopScale` scales positive counts after the lookup. Zero still loops indefinitely.

## Roles and filters

Name a role to address it from a cue, action, sound, or named-cast start. An empty object (`{}`) accepts any actor. Use `Plugin.esm|0xLOCAL` for form references, with the form's local hexadecimal ID.

| Role field | What to write |
| --- | --- |
| `gender` or `filters.gender` | `male`, `female`, or `any` (default). `m` and `f` also work. |
| `filters.keyword`, `filters.race` | One form reference or an array per filter. A keyword may be on the actor's base or race. The actor must match at least one value in **each** supplied filter. Unresolved or wrong-type filter forms fail at load. |
| `offset` | Local `x`, `y`, `z` and `heading` in degrees, relative to the scene anchor. A clip's `offset` replaces the role offset for that stage. |
| `poseMode`, `poseWeight` | `override` (default) uses the sampled pose. `additive` layers the clip's rest-relative rotation and translation over the actor's live pose. A finite `poseWeight` controls strength in either mode, clamped to `0`–`1` (default `1`). |
| `mask`, `preserveBones` | Limit playback to `upperBody` (feathered at the spine), `arms`, `leftArm`, `rightArm`, `lowerBody`, or `hands`. List individual bones in `preserveBones` to leave them engine-driven; names match case-insensitively and each excluded bone must be named separately. A clip can override the role's `mask` or `preserveBones` (including `[]`) for one stage. |
| `skeleton` | `thirdPerson` (default) targets the actor's third-person skeleton. `firstPerson` targets the player's first-person viewmodel skeleton (player-only; rejected for NPCs and incompatible with world anchoring/pinning). Use `mask` (such as `arms`) and `followActor` + `playerInputLock: false` + `camera: "none"` to keep player camera and locomotion under engine control. |
| `equip` | A form reference, an ordered array of candidate form references (first loaded plugin wins), or an object keyed by `male`, `female`, and optional `any` fallback (each a string or candidate array), plus optional `"optional": true`. Schema 2 keeps existing equipment by default; an explicit role item must resolve during preparation unless `optional` is `true` (in which case missing plugins or conflicting provider claims are skipped). OSF releases the scene's equipment claims on cleanup. See [actor state](ACTOR_STATE.md). |

A file-level `roles` **array** supplies the default cast. A node's own array replaces it. Use a file-level **object** to define reusable role templates instead:

```json
{
  "schema": 2,
  "roles": { "speaker": { "mask": "upperBody" } },
  "nodes": [{
    "id": "mypack/conversation",
    "roles": ["speaker", { "id": "speaker", "name": "listener", "mask": "hands" }],
    "stages": [["OSF/Anims/Talk.glb", "OSF/Anims/Listen.glb"]]
  }]
}
```

Template IDs are case-sensitive. Use an ID string to copy a template, or an object with `id` to override fields. Nested objects merge by key, arrays replace, and `null` removes a field. An unnamed template takes its ID as its role name. Repeated implicit names become `speaker`, `speaker2`, and so on. Explicit names must be unique regardless of case. With a template map, a node that omits `roles` still infers its cast.

## Routes between nodes

An edge's `to` names any registered node, including one in another file, or `$end` to stop. Within a node, automatic playback works through the stages in order. Node-level `loops` and `timer` change the timing of the **last** stage.

| Edge `when` | When OSF takes it |
| --- | --- |
| `end` | The timeline finishes with its own stage timing. With no matching edge, the scene ends. |
| `loops` | The node's positive loop count finishes. A global-backed count can use this edge even if its default is zero. |
| `timer` | The node timer expires. Set a positive node `timer` for a timed route. |
| `advance` (default) | Manual choice. Supply both `id` and `label`, plus optional `labelKey` for localization. Advance moves through remaining stages before taking a route. Named navigation selects a route directly. |
| `trigger:<cueId>` | The matching cue fires on this node. |

Give at most one edge `default: true` for manual Advance. Higher `priority` wins between competing eligible edges, then declaration order. Set `covered: true` to fade out during the transition and reveal the destination once posed. For script-driven transitions, see the [query and handoff example](examples/query-handoff/README.md).

## Node tracks

Put `cue`, `action`, `sound`, and `camera` directly on the node. Use separate nodes when stages need different tracks. This node plays a line on entry and sends a cue half a second into the clip:

```json
{
  "schema": 2,
  "id": "mypack/hello",
  "clip": "OSF/Anims/Hello.glb",
  "roles": [{ "name": "speaker" }],
  "sound": [{ "spec": "$greeting", "role": "speaker", "emitter": "role" }],
  "cue": [{ "atFrame": 15, "id": "wave", "role": "speaker" }]
}
```

| Position | Meaning |
| --- | --- |
| `"at": "enter"`, `"exit"`, or `"end"` | Node entry, node exit, or the first time the final stage reaches the end of its clip, respectively. Cues require an explicit position. Actions, sounds, and camera changes default to `enter`. |
| `"at": 0.5` | Halfway through the clip. Fractions start at `0` and must be less than `1`. |
| `"atFrame": 15` | Zero-based whole frame at 30 fps. A frame beyond the clip never fires. |

Choose one of `at` and `atFrame`. Timed marks default to the final stage. A cue or sound can select a zero-based stage explicitly, for example `{"stage":0,"atFrame":24,"id":"release","role":"partner"}`. This also works with `"at":"end"`. A sound ladder passes its stage to each hit unless the hit names its own. Node entry and exit are shared across stages. Numeric and frame marks fire once per stage visit by default. Add `"repeat":"loop"` to fire on each loop. At the same timed mark OSF processes actions, camera changes, sounds, then cues.

For an ordinary **cue**, supply an `id`. An optional `role` names the participant sent with the event. `delivery` defaults to `both` (native and Papyrus). Use `native` for native-only callbacks. Either setting can drive a `trigger:<cueId>` route. See [scene-event callbacks](API.md#scene-event-callbacks).

A role can request a performance from the mod controlling the scene. Write `{"stage":0,"atFrame":43,"role":"climber","request":"voice.effort"}` in the cue track. Animation resolves the role and sends the cue ID `osf.performance.voice.effort` with the actor, scene handle and original mark timestamp. The controlling mod chooses the response. With no handler, the scene continues. Request names are open to packs and consumers. A request uses `request` in place of `id`, requires a named role, and defaults to native delivery. Set `"delivery":"both"` to include asynchronous Papyrus listeners. To use an exact recording for a particular beat, author a normal sound at that mark and omit that request. The other requests stay active.

For a facial expression on Starfield 1.16.244, give the cue a role and the ID `osf.face.` followed by an `AnimFaceArchetype` keyword's full editor ID. For example, `{"stage":0,"atFrame":24,"role":"partner","id":"osf.face.AnimFaceArchetypeEyesClosed","delivery":"native"}` closes the partner's eyes at frame 24 of the first stage. A later cue can change the expression. The actor's original face animation resumes when the node exits or the scene ends. If the actor has no active face yet, Starfield first resolves the actor's existing face keywords or its Neutral fallback. That resolved animation becomes the one restored. If the game or another mod changes the active face in the meantime, the scene yields that actor's face.

### Sounds and subtitles

A `sound` entry takes a `spec` (`sound` and `pool` are aliases). Supply a Data-relative audio path, `event:<WwiseEvent>`, or a pool query such as `$greeting,female`. Pool tags are case-insensitive. Each hit makes a weighted draw from clips matching all tags. In a query, `{gender}` expands to the role actor's gender or drops out if unknown.

Each actor has one voice channel. A new sound on that channel replaces the previous one. `role` selects the channel and subtitle speaker, defaulting to the first participant. `emitter` defaults to `listener`. Set it to `role` for positional audio that follows the actor.

Save pools separately under `Data/OSF` as **`*.sounds.json`, schema 1**. This pool supplies the `$greeting` query above:

```json
{
  "schema": 1,
  "pools": [{
    "tags": ["greeting"],
    "clips": [
      { "spec": "Sound/MyPack/Hello.wav", "text": "Hello there.", "weight": 2 },
      "Sound/MyPack/Hi.wav"
    ]
  }]
}
```

Each pool needs nonempty `tags` and `clips`. Its `name` is optional. A bare clip has weight `1`. For subtitles at equal weight, `clips` also accepts a map from path to subtitle text. Playing the same path directly can display its registered subtitle.

To repeat a sound at several positions, group hits in a single entry. For example, `{"spec":"$step","at":{"soft":[0.1,0.3],"loud":[0.8]}}` fires `$step,soft` twice and `$step,loud` once. An ordered array can mix bare positions, tuples, and overrides, as in `"at": [0.1, [0.3,"soft"], {"atFrame":24,"spec":"$step,loud"}]`. Use `atFrame` as the outer key for frame-based hits. Each hit inherits the entry's `role`, `emitter`, and `repeat` unless overridden.

### Actions and props

An `action` entry requires a `type`. Actor-targeted actions default to the first participant. Use a declared role name to target someone else. Custom types outside the reserved `osf.` namespace emit an action event. Scene cleanup releases reversible effects automatically.

| Built-in `type` | Effect and fields |
| --- | --- |
| `osf.control.lock` / `osf.control.release` | Lock or release player input. |
| `osf.equipment.hide` / `osf.equipment.restore` | Hide the role's worn apparel, or release the scene's apparel hides. |
| `osf.equipment.equip` / `osf.equipment.unequip` | Equip the `item` form reference, or release the role's scene-authored equipment claims. |
| `osf.weapon.sheathe` / `osf.weapon.restore` | Holster or restore the role's weapon. |
| `osf.fade.out` / `osf.fade.in` | Fade to or from black. `duration` is in seconds (`0` uses the default). `hold: true` on fade-out keeps the screen black through cleanup. |
| `osf.voice.play` | Play the sound spec in `set`. Accepts the same `emitter` as the sound track. |
| `osf.prop.attach` / `osf.prop.destroy` | Attach or remove a visual identified by its scene-local `prop` ID. Reattaching the same ID moves the existing visual. |

An attach needs a `source` and an `attachmentNode` on the actor's rig. Supply them inline or reuse a file-level `props` template:

```json
{
  "schema": 2,
  "props": {
    "helmet": {
      "source": { "equippedArmor": { "keyword": "ArmorTypeSpacesuitHelmet" } },
      "attachmentNode": "R_AnimObject1"
    }
  },
  "nodes": [{
    "id": "mypack/helmet",
    "clip": "OSF/Anims/LiftHelmet.af",
    "action": [
      { "at": 0.1, "type": "osf.prop.attach", "prop": "helmet" },
      { "at": 0.9, "type": "osf.prop.destroy", "prop": "helmet" }
    ]
  }]
}
```

Choose one source. Use `form` with a form reference to clone its ground visual. `equippedArmor.keyword` takes one keyword EditorID or an array; optional `equippedArmor.excludeKeyword` (string or array) skips worn armor carrying any excluded keyword. Among matching worn items, items with both a world model and a third-person worn model are preferred over first-person-only overlays with only a world model, which in turn are preferred over invisible overlays without a world model, keeping first-match order on ties. Optional `position` and `rotation` are local XYZ arrays (rotation in degrees), both defaulting to zero. `scale` defaults to `1` and must be greater than zero and at most `10`.

By default, `prop` also names the template. Use `"prop":"spare","use":"helmet"` for a second instance. Template IDs are case-sensitive. Inline fields override the template, and an inline `source` replaces its entire selector. When the target role uses `"skeleton": "firstPerson"`, OSF attaches the prop to the player's first-person skeleton and applies first-person render flags so it sorts on the first-person depth layer. If the visual or attachment bone is missing at playback, the scene continues without the prop.

## Placement and player controls

| Field | Default and overrides |
| --- | --- |
| `placement` | `anchorAndPin` places participants relative to the scene anchor and holds their positions and headings. `followActor` plays on each actor wherever they stand. For a mobile gesture, pair it with `playerInputLock: false` and `camera: "none"`. |
| `anchor` | Normally the first participant supplies the anchor. To require furniture, supply a `keyword`, a `base`, or both, for example `{"keyword":"Starfield.esm\|0x0EF961","offset":{"y":-12}}`. `keyword` accepts a form reference or array; `base` accepts a form reference, an object `{"form":"Plugin.esm\|0xHEX","offset":{...},"optional":true}`, or a mixed array. A per-base `offset` replaces `anchor.offset` when that base form matches. Set `"optional": true` on `anchor` or an individual `base` entry to skip entries from unloaded plugins without load errors (malformed references or missing forms in a loaded plugin still fail); if every optional selector in a node's anchor comes from unloaded plugins, that node is omitted cleanly. The caller must supply a matching world reference. An anchor requirement is incompatible with `followActor`. |
| `playerInputLock` | Defaults to `true` when the player participates. The movement lock also consumes gameplay Jump presses by action name; a scene control bound to the same key still responds. A press that began before the lock keeps its release. Set `false` to keep ordinary player input. |
| `sceneControls` | Defaults to `true`, granting OSF scene controls. Use `false` to disable all, or an object such as `{"disable":["speed","align"],"locked":true}`. Capabilities are `advance`, `navigate`, `speed`, `align`, `freecam`, and `end`. `locked` prevents the player from ending the scene through these controls. The object also accepts `enabled`. File and node disable lists combine. |
| `fade` | Defaults to `false`. Set `true` for a brief fade to black and back at the start of a player-participant scene. |
| `camera` | Defaults to `scene_orbit`, framing the participants (see [SCENE_CAMERA.md](SCENE_CAMERA.md) for player controls and settings). Other postures are `freefly`, `vanity_orbit`, and `thirdperson_hold`. Use `none` to leave the camera alone. Camera changes apply to player-participant scenes. |

With OSF Settings native API 1.2 or later, regular mod hotkeys can still fire while `playerInputLock` holds the player in place, including in third person and vanity. Active scene bindings take priority. Other movement locks can still suppress hotkeys. Older versions of Settings keep their existing behavior.

A camera string sets the opening posture. To change posture during a node, provide a camera track, such as `"camera": [{"at":0.5,"state":"thirdperson_hold","distance":1.5}]`. A track replaces the file's opening posture. Its `state` must be one of the four active postures. For `thirdperson_hold`, `distance` uses the third-person zoom axis from `0` to `2`. Zero or omission opens fully zoomed out.

## Pair contact alignment

Use stage-level `contactAlignment` when two actors need to meet at specific points in a paired motion. Choose the `reference` and `moving` participants by distinct, zero-based role indices. The following stage brings their hand markers together during the middle half of a clip:

```json
{
  "clips": ["OSF/Anims/Offer.glb", "OSF/Anims/Accept.glb"],
  "contactAlignment": {
    "reference": { "role": 0, "bone": "R_Hand", "offset": [0, 0.02, 0] },
    "moving": { "role": 1, "bone": "L_Hand", "offset": [0, 0.02, 0] },
    "targetOffset": [0, 0, 0],
    "window": [0.25, 0.75],
    "maxDistance": 0.12
  }
}
```

Bone offsets use each bone's local axes. Optional `midpointBones` takes two distinct names and uses their midpoint when both resolve. `targetOffset` gives the desired moving-minus-reference separation in **scene-anchor axes**. To vary separation through the motion, also supply `targetSamples`, an array of 2–65 XYZ vectors spaced evenly across the whole stage.

Set `window` to `[start,end]` with `0 <= start < end <= 1`. `maxDistance` bounds the correction in game units. Zero disables correction. Automatic alignment requires `anchorAndPin` and yields to manual or saved offsets on either participant.

To use the separation already in the clips, define file-level `contactLandmarks` and select `target: "clips"` in place of explicit offsets or samples:

```json
{
  "schema": 2,
  "contactLandmarks": {
    "right.palm": { "bone": "R_Hand", "offset": [0, 0.02, 0] },
    "left.palm": { "bone": "L_Hand", "offset": [0, 0.02, 0] }
  },
  "nodes": [{
    "id": "mypack/pass",
    "stages": [{
      "clips": ["OSF/Anims/Offer.glb", "OSF/Anims/Accept.glb"],
      "contactAlignment": {
        "target": "clips",
        "reference": { "role": 0, "landmark": "right.palm" },
        "moving": { "role": 1, "landmark": "left.palm" },
        "window": [0.25, 0.75],
        "maxDistance": 0.12
      }
    }]
  }]
}
```

Use lowercase letters, digits, periods, underscores, or hyphens in landmark IDs and unique bone names in the source hierarchy. A native provider maps each landmark onto the actor's current body. When a required landmark is unavailable, playback keeps the authored placement. See the [native landmark resolver](../src/API/OSFContactLandmark.h).

- `movingAxisBase` names a third landmark on the moving actor for clip-derived targets. Its live point must be at the base joint's origin, with the moving tip below it in the joint hierarchy. The base rotates toward the reference while the actor stays in place. Optional `movingSupportBones` lists one to eight distinct joints outside the rotated subtree.
- `plantedFeet` takes one or two leg chains on the moving actor, for example `[{"thigh":"L_Thigh","calf":"L_Calf","foot":"L_Foot"}]`. All joint names must be distinct. Use it to preserve the authored foot trajectory while the actor is translated.

## Hand contact with another actor

An anchored stage can declare one `handContact`. OSF fits the surface at stage entry using the other actor’s skin and equipped third-person armor addon models. During playback it skins the fitted garment patch with the actor’s current pose, aligns the palm to the outward direction, and solves the upper arm, forearm, and wrist. A stage can use this together with mouth alignment and planted feet.

For hands that slide during a reach or embrace, use `handClearance` on the stage. It accepts an array of one or two objects using the fields below. Omit `palmNormal` and `digits` and supply `handProbes` for each hand. The arms must have distinct joints and share the same hand and surface roles. A stage may use only one of `handContact` and `handClearance`.

Clearance preserves the animated wrist orientation and finger pose. OSF projects the probes at the moving wrist onto the posed patch and moves the arm outward by the smallest displacement that clears the sampled points, subject to the correction limit and arm reach. A missing patch or a hand already clear of the surface leaves the authored pose unchanged. Choose a window that starts before the initial contact and ends after release. Calibrate the probes on the pose during contact, since the pads move rigidly with the wrist.

```json
"handContact": {
  "handRole": 0, "surfaceRole": 1,
  "chain": ["R_Biceps", "R_Forearm", "R_Wrist"],
  "palm": [0.06, 0.001, -0.0225], "palmNormal": [-0.12, -0.30, -1],
  "handProbes": [[0.06, 0, -0.02], [0.15, 0.02, -0.01], [0.09, 0.05, -0.055]],
  "surfaceBone": "L_Biceps", "center": [0.095, 0, 0], "normal": [0, 0.458, 0.889],
  "patchRadius": 0.022, "fallbackDepth": 0.074, "clearance": 0.003, "maxDistance": 0.16,
  "digits": [{"chain": ["R_Thumb", "R_Thumb1", "R_Thumb2"], "curl": [30, 9, 6], "probes": [[0.093, 0.052, -0.057]]}],
  "window": [0, 1]
}
```

Roles index the stage cast. The three arm joints must form a directly connected, animated chain. Measure `palm` on the skin in wrist-local coordinates and point `palmNormal` out of the palm toward the other actor. Optional `handProbes` are 1–64 wrist-local skin points in the authored hand pose. Sample the palm pads, thumb, fingertips, and wrist edge. These points seat the hand on folds and curved surfaces. The example uses three points for brevity.

In the surface bone’s local coordinates, `center` is the origin of the outward measurement and `normal` points toward the palm. `patchRadius` spaces the initial surface samples. `clearance` is the skin-to-garment gap, `fallbackDepth` supplies an authored surface for unsupported assets, and `maxDistance` limits wrist correction. Distances are in game metres. The optional phase window defaults to the whole clip. The solver retains the elbow bend and respects arm reach.

The seated hand is rigid, so a thumb or finger that reaches past the curve of an arm floats by an amount that depends on the garment. Optional `digits` lists up to five of them to close onto the surface. `chain` names the three joints from knuckle to tip, which must be animated and descend from the wrist. `curl` is each joint's flexion in degrees at full closure, turning towards `palmNormal`. `probes` are 1–16 wrist-local skin points on that digit in the authored hand pose. Each frame the digit closes from the authored pose until its nearest probe is `clearance` from the garment, and stays open where the authored pose already touches. This gap is a true distance, so a thumb can close around the side of an arm. Author the clip with these digits open, and leave their probes in `handProbes` so the open pose never cuts into a bulky garment. Debug logging reports the first digit's closure, from 0 to 1.

Fitting reads loose or archived Starfield NIF models (streams 172, 173, and 175) and embedded or external LOD 0 skin geometry. Attached visible shapes take priority over equipped models whose render nodes cannot be identified. Outfit changes are picked up on the next stage entry. Cloth simulation and shape-key deformation are outside the skeletal fit. Debug logging reports the selected asset, measured depth, correction, and residual IK error.

## Curated animations

Use `clipLibrary` to publish individual animations in the Browser's **Animations** catalog. It can stand alone or share a file with `nodes`.

```json
{
  "schema": 2,
  "pack": "My Poses",
  "clipRoot": "OSF/Anims",
  "clipLibrary": [
    "Wave.glb",
    { "file": "Sit.glb", "anim": "Idle", "name": "Seated idle", "folder": "Furniture/Seated" }
  ]
}
```

Entries accept the usual clip syntax plus `name`, `tags`, and `folder`. The default label uses the filename and animation ID. A file-level `folder` supplies the default. Use relative folder names separated by `/`, without empty segments, `.`, `..`, or backslashes.

Curated entries play on one actor and hold until advanced or stopped. They follow the actor, leave input unlocked, and stay out of matchmaking. Within a pack (or file if `pack` is omitted), the first explicit registration of a file and animation ID wins. It takes precedence over any Browser-generated inspection entry for that clip. Missing clips are reported and hidden.

## Troubleshooting a pack

Reload with `OSF.ReloadPacks()`, then check **Imports** in the Browser or call `OSFAdvanced.GetSceneLoadErrors()`. Use `OSFAdvanced.GetMissingClipRefs()` for missing assets.

- **A node is missing.** Check for duplicate global IDs (the first definition wins), mismatched role and clip counts, undeclared track roles, or an unknown template ID. A malformed shared template can reject its whole file.
- **A route is missing.** A missing or invalid destination also rejects nodes that route to it. Cycles are allowed. A trigger edge must name a cue on its own node.
- **The node loads but playback fails.** Check the cast, required anchor, clip paths, and explicit equipment. A start handle can be reserved before preparation finishes. See [preparation](PREPARATION.md) and the [API guide](API.md).
