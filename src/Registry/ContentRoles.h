#pragma once

#include "Registry/ContentRegistry.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Detail
{
	// Object form of a file's top-level `roles`: exact, case-sensitive id -> template. File-local only.
	struct RoleTemplate
	{
		nlohmann::json raw;     // `name` defaulted to the id; merge base for object overrides
		SceneRole      parsed;  // copied directly by plain-string references
	};
	using RoleRegistry = std::map<std::string, RoleTemplate>;

	// Per load. Only copied ids/types cross the frame boundary during worker preparation.
	struct ContentForms
	{
		struct Form {
			std::optional<RE::TESFormID> id;
			std::optional<RE::FormType> type;
		};
		const ContentRegistry::FrameDispatch& onFrame;
		std::unordered_map<std::string, Form> known;
		Form Resolve(const std::string& ref);
		void Prefetch(const nlohmann::json& file);
	};

	enum class RoleNameKind : std::uint8_t
	{
		kAutomatic,  // template name, numbered on collision
		kExplicit,   // kept exactly; duplicates reject the scene
		kAnonymous   // never numbered
	};

	struct PendingRole
	{
		SceneRole    role;
		RoleNameKind nameKind = RoleNameKind::kAnonymous;
		std::string  autoBase;  // kAutomatic: template name; "" = stays anonymous
	};

	SceneRole ParseRole(const nlohmann::json& a_role, const std::string& a_sceneId, ContentForms& forms);

	// "m" -> template copy; { "id": "m", ... } -> template merge-patched (RFC 7386) by the other keys;
	// no `id` -> inline role. Bad references reject only this scene.
	PendingRole ExpandRoleEntry(
		const nlohmann::json& a_entry,
		const std::string&    a_sceneId,
		const RoleRegistry&   a_registry, ContentForms& forms);

	// Explicit names reserved first; automatic ones numbered past collisions (["m","m","f"] -> m, m2, f).
	void AssignRoleNames(NodeDef& a_def, std::vector<PendingRole>& a_pending);
}
