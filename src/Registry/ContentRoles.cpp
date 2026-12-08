#include "Registry/ContentRoles.h"
#include "Registry/ContentParseHelpers.h"

#include "Util/FormRef.h"
#include "Util/JsonField.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <unordered_set>

namespace OSF::Registry::Detail
{
	using json = nlohmann::json;
	using Util::ToLower;

	static ContentForms::Form LookupForm(const std::string& ref)
	{
		ContentForms::Form result;
		result.id = Util::ComposeFormID(ref);
		if (result.id) {
			if (auto* form = RE::TESForm::LookupByID(*result.id)) result.type = form->GetFormType();
		}
		return result;
	}

	ContentForms::Form ContentForms::Resolve(const std::string& ref)
	{
		if (const auto it = known.find(ref); it != known.end()) return it->second;
		Form result;
		auto lookup = [&] { result = LookupForm(ref); };
		if (onFrame) onFrame(lookup);
		else lookup();
		known.emplace(ref, result);
		return result;
	}

	void ContentForms::Prefetch(const json& file)
	{
		if (!onFrame) return;
		// A furniture pack can reference hundreds of forms. Collect distinct authored refs on
		// the worker, so it needs only a few bounded frame visits. Keep ordinary parsing and
		// its rejection/attribution rules authoritative even for malformed documents.
		std::vector<std::pair<const std::string*, Form*>> pending;
		auto collect = [&](const json& object, const char* field) {
			const auto values = object.find(field);
			if (values == object.end() || !(values->is_array() || values->is_string())) return;
			for (const auto& value : *values) {
				// Speculative lookup stays bounded even if this document is later rejected.
				// Remaining actual references still resolve through Resolve during validation.
				if (pending.size() >= 4096) break;
				if (!value.is_string()) continue;
				const auto& ref = value.get_ref<const std::string&>();
				if (known.contains(ref) || !Util::ParseFormRef(ref)) continue;
				if (auto [it, inserted] = known.try_emplace(ref); inserted) {
					// unordered_map references survive rehash.
					pending.emplace_back(&it->first, &it->second);
				}
			}
		};
		auto collectNode = [&](const json& node) {
			if (auto anchor = node.find("anchor"); anchor != node.end()) {
				collect(*anchor, "keyword");
				collect(*anchor, "base");
			}
			if (auto roles = node.find("roles"); roles != node.end()) {
				for (const auto& role : *roles) {
					if (auto filters = role.find("filters"); filters != role.end()) {
						collect(*filters, "keyword");
						collect(*filters, "race");
					}
				}
			}
		};
		collectNode(file);
		if (auto nodes = file.find("nodes"); nodes != file.end() && nodes->is_array()) {
			for (const auto& node : *nodes) collectNode(node);
		}
		std::size_t i = 0;
		while (i < pending.size()) {
			onFrame([&] {
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
				const auto end = std::min(pending.size(), i + 64);
				do {
					auto [ref, value] = pending[i++];
					*value = LookupForm(*ref);
				} while (i < end && std::chrono::steady_clock::now() < deadline);
			});
		}
	}

	namespace
	{
		// "Plugin.esm|0xLOCAL" -> T*; throws (rejecting the scene). LookupByID<T> is null for not-found OR wrong type.
		RE::TESFormID ResolveFormRef(ContentForms& forms, RE::FormType type,
			const std::string& a_ref,
			const std::string& a_sceneId,
			const std::string& a_role,
			const char*        a_field,
			const char*        a_expected)
		{
			const auto result = forms.Resolve(a_ref);
			if (!result.id) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + a_role + "': " + a_field +
					" '" + a_ref + "' is malformed or names an unloaded plugin (use \"Plugin.esm|0xLocalID\")");
			}
			if (result.type != type) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + a_role + "': " + a_field +
					" '" + a_ref + "' did not resolve to a " + a_expected);
			}
			return *result.id;
		}
	}

	SceneRole ParseRole(const json& a_role, const std::string& a_sceneId, ContentForms& forms)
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
				r.keywords.push_back(ResolveFormRef(forms, RE::FormType::kKYWD, ref, a_sceneId, r.name,
					"filters.keyword", "Keyword (KYWD)"));
			}
			for (const auto& ref : filters.StringOrList("race",
				{ .field = "filters.race" }, { .field = "filters.race entries" })) {
				r.races.push_back(ResolveFormRef(forms, RE::FormType::kRACE, ref, a_sceneId, r.name,
					"filters.race", "Race (RACE)"));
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
			if (!bit->is_array()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'preserveBones' must be an array of strings");
			}
			std::unordered_set<std::string> seen;
			for (const auto& entry : *bit) {
				if (!entry.is_string() || entry.get_ref<const std::string&>().empty()) {
					throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
						"': 'preserveBones' entries must be non-empty strings");
				}
				auto bone = entry.get<std::string>();
				if (seen.emplace(ToLower(bone)).second) {
					r.preserveBones.push_back(std::move(bone));
				}
			}
		}
		if (auto oit = a_role.find("offset"); oit != a_role.end()) {
			if (!oit->is_object()) {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'offset' must be an { x, y, z, heading } object");
			}
			r.offset = ParseOffsetField(*oit);
		}
		// Soft: a malformed ref is dropped with a warning, never rejecting the scene.
		if (auto qit = a_role.find("equip"); qit != a_role.end()) {
			auto checkRef = [&](const std::string& a_ref, const char* a_key) -> std::string {
				if (!a_ref.empty() && a_ref.find('|') == std::string::npos) {
					REX::WARN("[Registry] scene '{}': role '{}': equip.{} '{}' is not a "
						"\"Plugin.esm|0xLocalID\" form ref — equip dropped (scene still loads)",
						a_sceneId, r.name, a_key, a_ref);
					return std::string{};
				}
				return a_ref;
			};
			if (qit->is_string()) {
				r.equip.any = checkRef(qit->get_ref<const std::string&>(), "any");
			} else if (qit->is_object()) {
				r.equip.male = checkRef(qit->value("male", std::string{}), "male");
				r.equip.female = checkRef(qit->value("female", std::string{}), "female");
				r.equip.any = checkRef(qit->value("any", std::string{}), "any");
			} else {
				throw std::runtime_error("scene '" + a_sceneId + "': role '" + r.name +
					"': 'equip' must be a form-ref string or an object { male?, female?, any? }");
			}
		}
		return r;
	}

	PendingRole ExpandRoleEntry(const json& a_entry, const std::string& a_sceneId, const RoleRegistry& a_registry, ContentForms& forms)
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
			out.role = ParseRole(a_entry, a_sceneId, forms);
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
		out.role = ParseRole(merged, a_sceneId, forms);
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
