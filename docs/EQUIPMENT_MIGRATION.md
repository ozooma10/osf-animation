# Equipment ownership migration

Animation scene ABI 3.0 / services ABI 5.0 / motion schema 3 / catalog schema 5.
Build all native callers and Papyrus scripts together. Earlier development tables
and schema-2 motion are rejected; struct offsets must not be mixed.

Direct, tag-selected, ad-hoc and Browser playback does not automatically strip,
clear held items or select gear. Matchmaking/tag filters are unchanged. Literal
authored equipment and explicit osf.equipment actions remain available.

Intimacy owns the gear registry, global toggle, apparel providers and destination
preparation policy. Animation no longer reads .osfgear.json or scene-gear.json.
Use Intimacy's tools/MigrateEquipmentPolicy.py and docs/EQUIPMENT_POLICY.md.

Generic services added by this migration:

- ReadActorInventory returns a bounded copied base-form/count/worn/kind/slot
  observation, with revision, on the verified drain. Overflow/unavailability fails
  without returning a partial list. Skin classification remains backend-owned.
- ActorEquipmentOptional is accepted only by RequirePreparedEquipment for Equip
  without AllowAdd. Missing/Conflict may skip; write or availability failures veto.
- ReadPreparedEquipment returns this provider's per-request status in its Ready
  or Validate callback. Retain outcomes only after Committed. It is unavailable
  after Finish and never promises mesh readiness.

H3 processes required claims and authored equipment, optional equips, then optional
hides. Each provider's previous scope is replaced transactionally; this is not a
public per-group replacement API. H2 keeps ownership, conservative provenance,
rollback, save suspension and selective restoration. External claims remain intact.

The public apparel provider in Intimacy remains armor-only; held-item policy is a
separate built-in planner. The Browser's launch.strip preference is retired and is
discarded on its next preference save; it does not become a global adult preference.
