# Scene equipment ownership

OSF restores temporary equipment changes when a scene ends. If it equips a helmet, OSF remembers
what the actor wore beforehand. If the player puts on a different helmet during the scene, cleanup
leaves that helmet in place.

## Requesting equipment from a native plugin

Declare equipment in your preparer's `plan` callback. Each destination replaces your plugin's
previous requests. OSF handles equipping and restoration. Your plugin owns any reservation that
needs to outlast the scene. See [scene preparation](PREPARATION.md).

| Request | What OSF does |
|---|---|
| `Equip` | Equip the item. Set `ActorEquipmentAllowAdd` to supply one copy if the actor has none. |
| `Preserve` | Keep the item worn. A missing item blocks preparation. |
| `Hide` | Take the item off. Preparation fails if another request requires it worn. |
| `HideOptional` | Take the item off unless another request requires it worn. |

Use `ActorEquipmentOptional` for gear the scene can run without. An optional equip skips missing
items and slot conflicts. It can only use existing inventory. Your `ready` callback receives a
result for each request in submission order.

## What gets restored

At scene end OSF restores displaced gear where the slot is still available and honors any remaining
requests. If inventory is temporarily unreadable, OSF retries cleanup. Saving suspends scene
equipment and reapplies it afterward. Loading another world discards the old scene's claims.

OSF tracks counts and worn state by base form. Two modified copies of the same helmet look identical
to it. If OSF supplied a copy and an outside count change makes its ownership uncertain, it leaves
the copy in inventory.

## Reading inventory

Call `ReadActorEquipment` for one base form or `ReadActorInventory` for a snapshot from the engine's
`Post` callback. For a single item, a successful read with count zero means the item is absent.
`Unavailable` means OSF couldn't read it.

If you cache inventory, call `ReadActorStateChanges` with cursor zero, then keep the cursor it
returns. Refresh your snapshots on `resnapshot` or a world reset. The journal holds 256 entries. An
equipment revision can advance after an attempted write even if the actor ends up wearing the same
gear. See [OSFActorState.h](../src/API/OSFActorState.h) for result types and limits.
