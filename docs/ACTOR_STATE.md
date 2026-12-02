# Scene equipment ownership

Animation owns temporary equipment for each scene. Authored actions and registered preparers share one session scope, with separate lanes for apparel, held items, authored equips and each preparer. Each destination replaces its provider lanes. Ending the scene releases the scope. Device policy and cross-scene reservations belong to the consumer.

## Equipment demands

| Operation | Effect |
|---|---|
| Equip | Wears the item. An explicit AllowAdd may create one missing copy. |
| Preserve | Keeps an existing item worn. A missing item refuses admission. |
| Hide | Requires the item to be unworn. A conflicting positive demand refuses admission. |
| HideOptional | Yields to a positive demand for the same item. |

A preparer declares these operations during plan. Optional Equip requires existing inventory and can skip a missing item or a slot conflict. Required equips, including authored defaults, take precedence. Each preparer receives its own per-request statuses during ready, commit and release. See [scene preparation](PREPARATION.md).

## Observation and revisions

On the verified frame drain, `ReadActorEquipment` observes a single base form and `ReadActorInventory` copies bounded actor inventory and its revision. Reads report unavailability explicitly. `ReadActorStateChanges` copies up to 256 journal entries. Start at cursor zero and carry the returned cursor forward. On a gap or world reset, discard cached snapshots and observe again. Ownership and equipment revisions track changes separately. An attempted write or a lost inventory observation can advance a revision even if the actor eventually returns to the same visible state.

## Reconciliation and cleanup

The service records the first observed worn baseline, its own changes, displaced equipment,
and whether it added a missing copy. It re-reads inventory after each mutation. A pending
operation survives a lost readback so a later read can distinguish its result from an
external change. Cleanup keeps surviving owners' demands and restores only still-owned
deltas. Removed items are not resurrected; newly worn conflicting items are not displaced
by cleanup.

The backend identifies items by **actor form ID and base-form ID**, with total count and
worn state. It does not identify individual inventory stacks, modifications, or instances.
When an observed external count change makes ownership ambiguous, destructive removal is
relinquished. This can retain a service-added copy rather than risk deleting someone else's.
An external replacement that preserves the same count and worn state cannot be detected.
Mods needing exact-instance guarantees must not treat this API as that guarantee.

Every acquiring scope remembers the actors it touched before writing. Closing a scope reconciles those actors even when a failed write already retired the last claim. If inventory remains unavailable, the store retains pending records for a later reconciliation. Closing one scene preserves other live demands.

During a save, all session demands suspend. Resume reapplies them against the observed inventory and respects intervening equipment changes. World replacement clears scopes, records and observations without writing to old actors. Handles never recycle during the process.
