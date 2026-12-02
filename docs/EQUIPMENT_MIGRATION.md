# Equipment ownership migration

Animation scene ABI 2.0 / services ABI 1.0 / motion schema 2 / catalog schema 1.
Build all native callers and Papyrus scripts together. Builds and content made against
the interim development numbers must be rebuilt; struct offsets must not be mixed.

Current-format and ad-hoc playback does not automatically strip,
clear held items or select gear. Matchmaking/tag filters are unchanged. Literal
authored equipment and explicit osf.equipment actions remain available.

Published schema-1 scenes retain their [1.4 apparel policy](COMPATIBILITY_1.4.md) on registered starts, including tag-selected and Browser starts.

Animation reads the published .osfgear.json registrations and scene-gear.json overrides for
registered schema-1 scenes. Intimacy owns gear selection, apparel providers and destination
preparation for current-format encounters.
Use Intimacy's tools/MigrateEquipmentPolicy.py and docs/EQUIPMENT_POLICY.md.

Generic services added by this migration:

- ReadActorInventory returns a bounded copied base-form/count/worn/kind/slot
  observation, with revision, on the verified drain. Overflow/unavailability fails
  without returning a partial list. Skin classification remains backend-owned.
- ActorEquipmentOptional is accepted only by RequirePreparedEquipment for Equip
  without AllowAdd. Missing/Conflict may skip; write or availability failures veto.
- The version-3 preparation context supplies a typed, borrowed array of this provider's requests and outcomes during ready, commit and release. Retain gear outcomes only on Committed.

Animation previews and applies destination requirements in scene-owned equipment lanes. A failure after application terminates the scene and its scope restores the original equipment. Intimacy owns tentative and committed resource reservations.

The public apparel provider in Intimacy remains armor-only; held-item policy is a
separate built-in planner. The Browser's launch.strip preference is retired and is
discarded on its next preference save; it does not become a global adult preference.
