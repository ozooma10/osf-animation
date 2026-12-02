# OSF Animation glossary

## Scenes and playback

| Term | Meaning |
|---|---|
| **Node** | An authored playback definition with a global ID, roles, a timeline, and optional tracks and edges. Pass its ID to `StartScene`. |
| **Scene** | One running or reserved interaction. Its handle identifies it from the start request through cleanup. The same scene can visit several nodes. |
| **Stage** | One playback segment within a node. Stage indices start at zero. Each stage supplies a clip per role and can have its own timing. |
| **Clip** | An animation played by one actor. A clip spec identifies the file and can select a named animation within a GLB. |
| **Edge** | A route from the current node to another global node ID, or to `$end` to finish the scene. |
| **Role** | A named or inferred part for one actor. Role filters specify which actors can fill it. |
| **Cast and roster** | The cast is the set of actors supplied for a scene. Role binding assigns each actor a part. `GetSceneParticipants` returns the bound actors (the roster) in role order. |

For example, two actors can play a paired greeting. Its node might have an approach stage and a
handshake stage. An edge can then take the same cast to a conversation node while the scene handle
stays the same.

## Placement, controls, and tracks

| Term | Meaning |
|---|---|
| **World anchor** | The point and heading used to place the actors. A node's `anchor` declares which furniture it accepts. A caller can supply the actual reference in `SceneOptions.Anchor`. |
| **Placement** | `"anchorAndPin"` keeps actors at their offsets from the world anchor. `"followActor"` plays the animation where each actor stands. Schema 2 uses `placement`. The schema-1 adapter translates `inPlace: true` to `"followActor"`. |
| **Attachment node** | A named point on an actor's skeleton or render tree where a prop attaches. Use `attachmentNode` in the prop definition. |
| **Player input lock** | `playerInputLock` controls the player's normal movement and combat input during a scene. |
| **Scene controls** | `sceneControls` governs the player's OSF commands, including advance, speed, alignment, free camera, and end. |
| **Track position** | The point where a cue, action, sound, or camera change fires. Use `at` for a clip fraction or a named position such as `"enter"`, and `atFrame` for a frame number. The event field `anchor` carries a named track position. |

Schema-2 scenes leave apparel alone unless the author or caller requests an equipment change.
Use `osf.equipment.hide` in a scene or `OSFAdvanced.HideEquipment` in Papyrus. See
[the scene schema](SCENE_SCHEMA.md) and [equipment ownership](ACTOR_STATE.md).

## Packs and the catalog

- **Content file** — One `*.osf.json` document. Its defaults and role or prop templates apply within that file.
- **Pack** — A group of content files distributed together. The `pack` label groups entries in the Browser. Files that share a label still have their own defaults.
- **Registry and catalog** — The registry holds loaded node definitions. The catalog exposes their IDs, roles, stages, and other metadata to consumers such as the Browser.
- **Library and matchmaking** — File-level `"section": "library"` puts authored nodes in the reference library. Set `"unlisted": true` to exclude a node from ordinary tag matchmaking. You can still request it by ID.
- **Curated animation** — An individual clip the author registers in `clipLibrary`. The Browser can also generate inspection entries from clips used in scenes.
- **Emote** — The Browser recognizes the tag `player.emote.<name>`. For the default wheel, use a listed, single-role node outside the reference library, with available clips and no furniture requirement. Author the gesture to end on its own.

For native catalog readers, `sourceKind` can be `authoredScene`, `curatedAnimation`,
`providedScene`, or `referenceAnimation`. The Browser labels its own generated inspection entries
`derivedDebugAnimation`.

## Scene events

`SCENE_BEGIN` confirms that playback started. A start can reserve a handle and then fail during
preparation, so a caller can receive `SCENE_END` without a begin event.

On `SCENE_END`, read `cause` to distinguish **completed** (the scene reached its end),
**cancelled** (a stop was requested), and **interrupted** (for example, playback failed).
Use a cue if you need to know that a particular authored moment was reached. Loading another world
clears old scenes without sending their end events.

Schema-2 events identify nodes by global ID. Papyrus callbacks for published schema-1 scenes keep
their local node names. See [the API guide](API.md) and [1.4 compatibility](V2_MIGRATION.md#published-14-compatibility).
