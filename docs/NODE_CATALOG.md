# Node catalog and execution

Animation 2.0 publishes catalog schema **1** with one `nodes` array. Each globally unique,
case-insensitive ID owns its name, tags, priority, weight, visibility, cast, placement, anchor,
source provenance and ordered `stages`. A stage is an actual playback segment, never another node.
Schema-2 authoring publishes no container or synthetic linear ID. The
[1.4 adapter](COMPATIBILITY_1.4.md) publishes unlisted interior nodes and retains legacy stage mappings. File defaults resolve during loading;
tags union case-insensitively and node scalar/role declarations replace defaults.

`clipsAvailable` checks the complete node timeline. Matching ranks the resulting node metadata.
Consumers that only want route entries must select explicit IDs or entry tags; entry is not a
second registry concept. Intimacy's published semantic ID is a separate binding to one motion ID.

Scene ABI **2.0** `StartScene`/`StartSceneRoles` accept the global node ID and an optional initial
stage. `GetNode(handle)` reports that ID; stage getters report the current segment. Services **4.0**
`MatchCast`/`MatchAnchor` return global-ID arrays. Cast matching is positional and includes unlisted
nodes for explicit consumer selection; ordinary tag matchmaking still respects visibility/ranking.

`ReplaceNode(handle, nodeId, roles, count, options)` selects an exact destination and role binding.
`OSFTransitionOptions` supplies stage, optional anchor/heading and `covered`. Authored edges and
exact requests share destination admission, preparation, ownership, rollback and completion.
True means accepted, not committed; observe events and `ReadScenePreparation`.

Authored routes retain their immutable source publication across reload/provider withdrawal.
Exact requests use the current publication. Final publication validation includes generated and
provider nodes, rejects missing targets and dependent routes, and preserves valid cycles.
Provider registration/removal can restore/reject these routes without reparsing files. Existing
NodeRefs remain valid. A provider receives base candidates, never its previous output.

Full catalog source clips use `source` (global node ID), `stage` and `clip` indices. Compact provider input schema
**1** carries the same source addresses and node metadata. Catalog reads and provider callbacks use
cached clip availability and do no resource IO. The Browser's typed/streamed parsers use these new
schemas; the `activeLaunches` web event carries current global node IDs.

New native clients use scene 2.0/services 1.0. The separate published scene-1.2 adapter accepts
its older prefixes; unpublished 1.5 contracts are rejected, and builds made against the interim 2.0
development numbers must be rebuilt. The persistence C ABI remains unchanged.
