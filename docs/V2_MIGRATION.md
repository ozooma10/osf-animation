# Animation 2.0 migration

The 2.0 registry, Browser and consumer APIs address motion by global node ID. Rebuild native
consumers against scene ABI 2.0 and services ABI 1.0. See the [candidate acceptance record](internal/RELEASE_2.0.0_ACCEPTANCE.md)
for tested build combinations and open live checks.

## Published 1.4 compatibility

Existing schema-1 packs can start scenes by their original IDs. Stage indices and Papyrus callback
node names keep their 1.4 meanings. The engine also accepts published scene ABI 1.0–1.2 and the
legacy Papyrus options. Starts use the 2.0 preparation path: a handle reserves the cast, and
`SCENE_BEGIN` confirms playback. Registered schema-1 scenes retain their apparel and gear defaults.

## Registry and addresses

A registry entry is one node with a globally unique, namespaced ID. A running scene is still a
handle owning participants, playback, preparation and cleanup; it is not a registry container.
The handle's current node ID is its only content address. A stage index addresses a playback
segment inside that node, never another node.

Schema 2 files contain `nodes`, or use the bare `id` plus `clip`/`stages` shorthand for one node.
A file may supply metadata, roles, placement and policy defaults. Each node resolves those defaults
at load: scalar values replace defaults, roles replace the default cast, and tags form a stable
case-insensitive union with file tags first. Priority, weight, visibility and clip availability
belong to the resulting node and are used directly by matchmaking. Pack and folder remain catalog
grouping metadata, not address components inferred by the runtime.

```json
{
  "schema": 2,
  "name": "Example pack",
  "tags": ["example"],
  "roles": [{"name": "player"}],
  "nodes": [
    {
      "id": "example/wave",
      "name": "Wave",
      "stages": [{"clips": ["Example/wave.glb"]}],
      "edges": [
        {"when": "end", "to": "example/idle"},
        {"id": "change", "label": "Change pose", "to": "other/pose", "covered": true}
      ]
    },
    {"id": "example/idle", "loops": 0, "stages": [{"clips": ["Example/idle.glb"]}]}
  ]
}
```

Routes are the edges over these node IDs. They do not own nodes or create a second address space.
An edge may name a node in another file or pack. `$end` retains its terminal meaning. Missing
targets are diagnosed and cannot silently turn into another destination. No route search is added.
The old nested `scenes`/`nodes` container, `entry`, `linearStages`, synthetic `#s` node addresses,
and node `use` splice retire. Prop-template `use` is unrelated and remains supported.

A node's `stages` list remains one timeline, so the short authoring form does not expand into a
chain of hidden nodes. Authors who need a boundary with a choice, policy change, or node-scoped
track write explicit nodes and edges. Existing linear content with stage-scoped tracks migrates
to explicit nodes to preserve its boundary behavior.

## Transitions

Authored edges and exact caller requests use the same destination admission and preparation
path. That path validates the retained source revision, destination, cast, role mapping, placement
and anchor before mutation; it retains the existing equipment ownership and registered commit/release callbacks.
Cover is a boundary requirement, represented by `covered`, not a different executor. Seamless
boundaries do not acquire cover. Covered boundaries retain the wall-clock deadline and stamped-pose
reveal gate. Unavailable cover reports `transition-cover-unavailable` through preparation status.

A refusal before source mutation can resume an untouched manual source. A consumed automatic
boundary cannot be replayed and terminates on refusal. Committed resource claims survive failures
that happen before a new preparation attempt has acquired any provisional reservations.

## ABI and spelling changes

Scene ABI 2.0 and services ABI 1.0 each expose one baseline table. These are the first published
numbers: development builds made against the interim numbers (scene 3.0, services 3.x-6.0) must be rebuilt,
and the special services-3.13 negotiation branch and old prefix table are removed.
Rebuild Animation, Browser, Intimacy and Suit Protocol together. Services 1.0 has none of the development-era scope mutation, resource reservation, JSON equipment result or per-attempt guard slots. Preparers register version 3. See [shared preparation](PREPARATION.md).
A separate published scene-1.2 adapter accepts its 1.0/1.1 prefixes, subject to retired equipment-policy limits.
Services 1.0 includes typed scene controls, preparation state, cast/anchor matches, positioned role audio channels,
transition `blendIn`/`startTime` overrides, and live playback-time queries in the single baseline table.

Authoring uses `playerInputLock`, `placement`, `sceneControls` and `attachmentNode`.
Their retired aliases produce migration diagnostics. Browser records use `sourceKind`; the active
launch event is `osf.animation.activeLaunches`. The `Stage`/`StageData` C++ compatibility aliases
are removed; playback types use `Segment`/`SegmentData`.

Holding is caller navigation policy. `allowManualHold` is no longer a content grant.
`SetSceneAutoAdvance(false)` suppresses automatic boundaries while sampling and cues continue;
explicit navigation still works. Intimacy enforces its own navigation window and preparation state.

## Equipment ownership

Schema-2 and ad-hoc starts apply authored equipment and explicit `osf.equipment` actions.
Intimacy owns automatic apparel, held-item and gear selection for current-format encounters.
Registered schema-1 starts (including tag and Browser starts) retain the
[published apparel defaults, caller overrides and registered gear](#published-14-compatibility).
For these starts, Animation automatically equips carried items registered in `.osfgear.json`
or the user's `scene-gear.json`. A per-actor override in `scene-gear.json` can select an item
or suppress a slot with `"none"`. Animation ignores the former global auto-equip preference.

For current-format encounters, migrate those files using Intimacy’s `tools/MigrateEquipmentPolicy.py`
and `docs/EQUIPMENT_POLICY.md`. Intimacy's public apparel provider handles armor. Its built-in
held-item planner handles weapons. Browser discards its old `launch.strip` preference on the next save.

- `ReadActorInventory` returns a bounded snapshot of base forms, counts, worn state, kinds,
  slots and revision on the frame drain. Overflow or unavailability fails the whole read.
- `RequirePreparedEquipment` accepts `ActorEquipmentOptional` for Equip without AllowAdd.
  Missing or conflicting optional items may be skipped. Write and availability failures veto the start.
- Version-3 preparers receive their own typed equipment outcomes during ready, commit and
  release. Retain outcomes only on Committed. Animation owns the equipment lanes and restores
  their original state if application fails. Intimacy owns tentative and committed reservations.

See the [preparer contract](PREPARATION.md) and [equipment ownership rules](ACTOR_STATE.md).

## Layers and verification

Animation 2.0 plays one OSF graph per actor. Simultaneous layers are a proposed extension.

Builds and pure suites establish the offline implementation boundary. Subsequent live runs are
recorded separately in [candidate acceptance](internal/RELEASE_2.0.0_ACCEPTANCE.md) and qualify only their
recorded binaries. Visual, audio/controller, upgrade and current-candidate live gates remain open.
