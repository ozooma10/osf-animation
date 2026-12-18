#include "Registry/ContentRoles.h"
#include "Registry/ContentParseHelpers.h"

#include "Util/FormRef.h"
#include "Util/JsonField.h"
#include "Util/StringUtil.h"

#include <optional>
#include <stdexcept>
#include <unordered_set>

namespace OSF::Registry::Detail
{
	using json = nlohmann::json;
	using Util::ToLower;

	namespace
	{
		// "Plugin.esm|0xLOCAL" -> T*; throws (rejecting the scene). LookupByID<T> is null for not-found OR wrong type.
		template <class T>
		T* ResolveFormRef(
			const std::string& a_ref,
			const std::string& a_sceneId,
			const std::string& a_role,
			const char*        a_field,
			const char*        a_expected)
		{
			const auto id = Util::ComposeFormID(a_ref);
			if (!id) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + a_role + "': " + a_field +
					" '" + a_ref + "' is malformed or names an unloaded plugin (use \"Plugin.esm|0xLocalID\")");
			}
			T* form = RE::TESForm::LookupByID<T>(*id);
			if (!form) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + a_role + "': " + a_field +
					" '" + a_ref + "' did not resolve to a " + a_expected);
			}
			return form;
		}
	}

	std::vector<std::string> ParsePreserveBones(const json& a_value, const std::string& a_subject)
	{
		if (!a_value.is_array()) {
			throw std::runtime_error(a_subject + ": 'preserveBones' must be an array of strings");
		}
		std::vector<std::string> out;
		std::unordered_set<std::string> seen;
		for (const auto& entry : a_value) {
			if (!entry.is_string() || entry.get_ref<const std::string&>().empty()) {
				throw std::runtime_error(a_subject + ": 'preserveBones' entries must be non-empty strings");
			}
			auto bone = entry.get<std::string>();
			if (seen.emplace(ToLower(bone)).second) {
				out.push_back(std::move(bone));
			}
		}
		return out;
	}

	SceneRole ParseRole(const json& a_role, const std::string& a_sceneId)
	{
		SceneRole r;
		r.name = a_role.value("name", std::string{});

		std::optional<RoleGender> shorthand;
		if (auto git = a_role.find("gender"); git != a_role.end()) {
			if (!git->is_string()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name + "': 'gender' must be a string");
			}
			shorthand = ParseRoleGender(git->get_ref<const std::string&>());
		}
		std::optional<RoleGender> fromFilter;

		if (auto fit = a_role.find("filters"); fit != a_role.end()) {
			if (!fit->is_object()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name + "': 'filters' must be an object");
			}
			const Util::JsonView filters{ *fit, "scene '" + a_sceneId + "': role '" + r.name + "'" };
			if (std::string gender; filters.Read("gender", gender, { .field = "filters.gender" })) {
				fromFilter = ParseRoleGender(gender);
			}
			for (const auto& ref : filters.StringOrList("keyword",
				{ .field = "filters.keyword" }, { .field = "filters.keyword entries" })) {
				r.keywords.push_back(ResolveFormRef<RE::BGSKeyword>(ref, a_sceneId, r.name,
					"filters.keyword", "Keyword (KYWD)")->GetFormID());
			}
			for (const auto& ref : filters.StringOrList("race",
				{ .field = "filters.race" }, { .field = "filters.race entries" })) {
				r.races.push_back(ResolveFormRef<RE::TESRace>(ref, a_sceneId, r.name,
					"filters.race", "Race (RACE)")->GetFormID());
			}
		}

		if (shorthand && fromFilter && *shorthand != *fromFilter) {
			throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name + "': 'gender' and filters.gender disagree");
		}
		r.gender = shorthand ? *shorthand : (fromFilter ? *fromFilter : RoleGender::kAny);

		if (auto pit = a_role.find("poseMode"); pit != a_role.end()) {
			if (!pit->is_string()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'poseMode' must be a string ('override' or 'additive')");
			}
			const auto& rawMode = pit->get_ref<const std::string&>();
			const auto  mode = ToLower(rawMode);
			if (mode == "override") {
				r.poseMode = Animation::PoseMode::kOverride;
			} else if (mode == "additive") {
				r.poseMode = Animation::PoseMode::kAdditive;
			} else {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': unknown 'poseMode' value '" + rawMode +
					"' (expected 'override' or 'additive')");
			}
		}
		if (auto wit = a_role.find("poseWeight"); wit != a_role.end()) {
			if (!wit->is_number()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'poseWeight' must be a finite number");
			}
			const auto normalized = Animation::NormalizePoseWeight(wit->get<double>());
			if (!normalized) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'poseWeight' must be finite");
			}
			r.poseWeight = *normalized;
		}
		// Only the mask's bones are stamped; the rest stay engine-driven.
		if (auto mit = a_role.find("mask"); mit != a_role.end()) {
			if (!mit->is_string()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'mask' must be a string naming a bone mask (" + Animation::BoneMask::KnownList() + ")");
			}
			const auto& rawMask = mit->get_ref<const std::string&>();
			const auto* named = Animation::BoneMask::Find(rawMask);
			if (!named) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': unknown 'mask' value '" + rawMask +
					"' (expected one of: " + Animation::BoneMask::KnownList() + ")");
			}
			r.mask = named->id;  // canonical casing
		}
		if (auto sit = a_role.find("skeleton"); sit != a_role.end()) {
			if (!sit->is_string()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'skeleton' must be a string ('thirdPerson' or 'firstPerson')");
			}
			const auto& rawSkel = sit->get_ref<const std::string&>();
			const auto  skel = ToLower(rawSkel);
			if (skel == "thirdperson") {
				r.skeleton = Animation::SkeletonTarget::kThirdPerson;
			} else if (skel == "firstperson") {
				r.skeleton = Animation::SkeletonTarget::kFirstPerson;
			} else {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': unknown 'skeleton' value '" + rawSkel +
					"' (expected 'thirdPerson' or 'firstPerson')");
			}
		}
		if (auto bit = a_role.find("preserveBones"); bit != a_role.end()) {
			r.preserveBones = ParsePreserveBones(*bit, "scene '" + a_sceneId + "': role '" + r.name + "'");
		}
		if (auto oit = a_role.find("offset"); oit != a_role.end()) {
			const std::string offsetSubject = "scene '" + a_sceneId + "': role '" + r.name + "': 'offset'";
			if (!oit->is_object()) {
				throw std::runtime_error(offsetSubject + " must be an { x, y, z, heading } object");
			}
			r.offset = ParseOffsetField(*oit, offsetSubject);
		}
		// Soft: a malformed ref is dropped with a warning, never rejecting the scene.
		if (auto qit = a_role.find("equip"); qit != a_role.end()) {
			auto parseEquipRefs = [&](const json& a_value, const char* a_key) -> std::vector<std::string> {
				std::vector<std::string> out;
				std::unordered_set<std::string> seen;
				auto pushRef = [&](const std::string& a_ref) {
					if (a_ref.empty()) {
						return;
					}
					if (a_ref.find('|') == std::string::npos) {
						REX::WARN("[Registry] scene '{}': role '{}': equip.{} '{}' is not a "
							"\"Plugin.esm|0xLocalID\" form ref — equip dropped (scene still loads)",
							a_sceneId, r.name, a_key, a_ref);
						return;
					}
					if (seen.emplace(ToLower(a_ref)).second) {
						out.push_back(a_ref);
					}
				};
				if (a_value.is_string()) {
					pushRef(a_value.get_ref<const std::string&>());
				} else if (a_value.is_array()) {
					for (const auto& entry : a_value) {
						if (!entry.is_string() || entry.get_ref<const std::string&>().empty()) {
							throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
								"': equip." + a_key + " array entries must be non-empty form-ref strings");
						}
						pushRef(entry.get_ref<const std::string&>());
					}
				} else {
					throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
						"': equip." + a_key + " must be a form-ref string or an array of form-ref strings");
				}
				return out;
			};
			if (qit->is_string() || qit->is_array()) {
				r.equip.any = parseEquipRefs(*qit, "any");
			} else if (qit->is_object()) {
				for (const auto& [key, val] : qit->items()) {
					if (key == "male") {
						r.equip.male = parseEquipRefs(val, "male");
					} else if (key == "female") {
						r.equip.female = parseEquipRefs(val, "female");
					} else if (key == "any") {
						r.equip.any = parseEquipRefs(val, "any");
					} else if (key == "optional") {
						if (!val.is_boolean()) {
							throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
								"': equip.optional must be a boolean");
						}
						r.equip.optional = val.get<bool>();
					} else {
						throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
							"': unknown equip key '" + key + "' (expected male, female, any, or optional)");
					}
				}
			} else {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'equip' must be a form-ref string, an array of form-ref strings, or an object { male?, female?, any?, optional? }");
			}
		}
		return r;
	}

	PendingRole ExpandRoleEntry(const json& a_entry, const std::string& a_sceneId, const RoleRegistry& a_registry)
	{
		if (a_entry.is_string()) {
			const auto& refId = a_entry.get_ref<const std::string&>();
			const auto ref = a_registry.find(refId);
			if (ref == a_registry.end()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role reference '" + refId +
					"' is not defined in this file's top-level 'roles' registry");
			}
			return PendingRole{ ref->second.parsed, RoleNameKind::kAutomatic, ref->second.parsed.name };
		}
		if (!a_entry.is_object()) {
			throw std::runtime_error("scene '" + a_sceneId +
				"': 'roles' entries must be role objects or registry id strings");
		}
		const auto idIt = a_entry.find("id");
		if (idIt == a_entry.end()) {
			PendingRole out;
			out.role = ParseRole(a_entry, a_sceneId);
			out.nameKind = out.role.name.empty() ? RoleNameKind::kAnonymous : RoleNameKind::kExplicit;
			return out;
		}
		if (!idIt->is_string() || idIt->get_ref<const std::string&>().empty()) {
			throw std::runtime_error("scene '" + a_sceneId +
				"': a role object's 'id' must be a non-empty string naming a roles-registry definition");
		}
		const auto& refId = idIt->get_ref<const std::string&>();
		const auto ref = a_registry.find(refId);
		if (ref == a_registry.end()) {
			throw std::runtime_error("scene '" + a_sceneId + "': role reference '" + refId +
				"' is not defined in this file's top-level 'roles' registry");
		}
		json merged = ref->second.raw;
		merged.merge_patch(a_entry);
		merged.erase("id");
		// `gender`/`filters.gender` are one constraint: an override on one path drops the inherited
		// other, so ParseRole's disagreement check doesn't trip.
		const bool topGender = a_entry.contains("gender");
		bool nestedGender = false;
		if (const auto fit = a_entry.find("filters"); fit != a_entry.end() && fit->is_object()) {
			nestedGender = fit->contains("gender");
		}
		if (topGender && !nestedGender) {
			if (auto fit = merged.find("filters"); fit != merged.end() && fit->is_object()) {
				fit->erase("gender");
			}
		} else if (nestedGender && !topGender) {
			merged.erase("gender");
		}
		PendingRole out;
		out.role = ParseRole(merged, a_sceneId);
		if (const auto nit = a_entry.find("name"); nit != a_entry.end()) {
			out.nameKind = (nit->is_string() && !nit->get_ref<const std::string&>().empty()) ?
				RoleNameKind::kExplicit : RoleNameKind::kAnonymous;
		} else {
			out.nameKind = RoleNameKind::kAutomatic;
			out.autoBase = ref->second.parsed.name;
		}
		return out;
	}

	void AssignRoleNames(NodeDef& a_def, std::vector<PendingRole>& a_pending)
	{
		std::unordered_set<std::string> used;
		for (const auto& p : a_pending) {
			if (p.nameKind == RoleNameKind::kExplicit && !used.insert(ToLower(p.role.name)).second) {
				throw std::runtime_error("scene '" + a_def.id + "': duplicate role name '" + p.role.name +
					"' (role names must be unique within a scene)");
			}
		}
		a_def.roles.reserve(a_pending.size());
		for (auto& p : a_pending) {
			if (p.nameKind == RoleNameKind::kAutomatic && !p.autoBase.empty()) {
				std::string name = p.autoBase;
				for (std::int32_t n = 2; !used.insert(ToLower(name)).second; ++n) {
					name = p.autoBase + std::to_string(n);
				}
				p.role.name = std::move(name);
			}
			a_def.roles.push_back(std::move(p.role));
		}
	}
}
