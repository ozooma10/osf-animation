#include "Scene/SceneRuntime.h"

#include "Props/PropService.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <cmath>

namespace OSF::Scene
{
	namespace
	{
		bool ValidAttachment(const Props::Attachment& a_attachment) noexcept
		{
			if (a_attachment.targetNode.empty() || !std::isfinite(a_attachment.scale) || a_attachment.scale <= 0.0f) {
				return false;
			}
			for (float v : a_attachment.position) {
				if (!std::isfinite(v)) return false;
			}
			for (float v : a_attachment.rotation) {
				if (!std::isfinite(v)) return false;
			}
			return true;
		}

		bool HasSource(const Props::Source& a_source) noexcept
		{
			switch (a_source.kind) {
			case Props::SourceKind::kObject:
				return a_source.object != nullptr;
			case Props::SourceKind::kForm:
				return !a_source.form.empty();
			case Props::SourceKind::kEquippedArmor:
				return !a_source.keywords.empty();
			default:
				return false;
			}
		}
	}

	bool SceneRuntime::AttachSceneProp(std::int32_t a_handle, std::string_view a_prop, RE::Actor* a_actor,
		const Props::Source& a_source, const Props::Attachment& a_attachment,
		std::optional<Animation::SkeletonTarget> a_skeletonOverride)
	{
		if (a_prop.empty() || !a_actor || !ValidAttachment(a_attachment)) {
			return false;
		}

		Animation::SkeletonTarget skeleton = Animation::SkeletonTarget::kThirdPerson;
		// The copied NiPointers keep a live prop alive while it is reattached outside _lock.
		Props::Instance existing;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (!slot || slot->ending || slot->participants.empty()) {
				return false;
			}
			const auto actorIt = std::ranges::find(slot->participants, a_actor);
			if (actorIt == slot->participants.end()) {
				return false;
			}
			const auto roleIndex = static_cast<std::size_t>(std::distance(slot->participants.begin(), actorIt));
			if (a_skeletonOverride) {
				skeleton = *a_skeletonOverride;
			} else if (slot->definition && roleIndex < slot->definition->roles.size()) {
				skeleton = slot->definition->roles[roleIndex].skeleton;
			}
			const auto it = std::find_if(
				slot->props.begin(), slot->props.end(),
				[&](const ActiveProp& a_live) {
					return a_live.id == a_prop;
				});
			if (it != slot->props.end()) {
				existing = it->instance;
			}
		}

		std::string error;
		auto& service = Props::PropService::GetSingleton();
		if (!existing.Empty()) {
			if (!service.Attach(existing, a_actor, a_attachment, &error, skeleton)) {
				REX::WARN("[Scene] scene {:#010x} prop reattach '{}' failed: {}",
					a_handle, a_prop, error);
				return false;
			}

			bool retained = false;
			{
				std::lock_guard l{ _lock };
				if (Slot* slot = Resolve(a_handle)) {
					const auto it = std::find_if(
						slot->props.begin(), slot->props.end(),
						[&](const ActiveProp& a_live) {
							return a_live.id == a_prop &&
								a_live.instance.object.get() == existing.object.get();
						});
					if (it != slot->props.end()) {
						it->instance = std::move(existing);
						retained = true;
					}
				}
			}
			if (!retained) {
				if (!service.Destroy(existing, &error)) {
					REX::ERROR("[Scene] scene {:#010x} orphaned prop '{}' cleanup failed: {}",
						a_handle, a_prop, error);
				}
				return false;
			}
			return true;
		}

		if (!HasSource(a_source)) {
			return false;
		}
		auto created = service.CreateAttached(
			a_actor, a_source, a_attachment, &error, skeleton);
		if (created.Empty()) {
			REX::WARN("[Scene] scene {:#010x} prop create '{}' failed: {}",
				a_handle, a_prop, error);
			return false;
		}
		const auto sourceForm = created.sourceForm;

		bool recorded = false;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (slot && !slot->ending) {
				const auto duplicate = std::find_if(
					slot->props.begin(), slot->props.end(),
					[&](const ActiveProp& a_live) {
						return a_live.id == a_prop;
					});
				if (duplicate == slot->props.end()) {
					slot->props.push_back(
						ActiveProp{ std::string(a_prop), std::move(created) });
					slot->AddLedger(Mechanism::kProps);
					recorded = true;
				}
			}
		}
		if (!recorded) {
			if (!service.Destroy(created, &error)) {
				REX::ERROR("[Scene] scene {:#010x} unrecorded prop '{}' cleanup failed: {}",
					a_handle, a_prop, error);
			}
			return false;
		}

		REX::DEBUG("[Scene] scene {:#010x} attached prop '{}' (form {:08X}) to '{}'",
			a_handle, a_prop, sourceForm, a_attachment.targetNode);
		return true;
	}

	bool SceneRuntime::DetachSceneProp(std::int32_t a_handle, std::string_view a_prop)
	{
		std::vector<ActiveProp> doomed;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (!slot) {
				return false;
			}
			if (a_prop.empty()) {
				doomed.swap(slot->props);
			} else {
				const auto it = std::find_if(
					slot->props.begin(), slot->props.end(),
					[&](const ActiveProp& a_live) {
						return a_live.id == a_prop;
					});
				if (it == slot->props.end()) {
					return false;
				}
				doomed.push_back(std::move(*it));
				slot->props.erase(it);
			}
			if (slot->props.empty()) {
				const auto ledger = std::find(
					slot->ledger.begin(), slot->ledger.end(),
					Mechanism::kProps);
				if (ledger != slot->ledger.end()) {
					slot->ledger.erase(ledger);
				}
			}
		}

		bool ok = true;
		for (auto& entry : doomed) {
			std::string error;
			if (!Props::PropService::GetSingleton().Destroy(entry.instance, &error)) {
				REX::ERROR("[Scene] scene {:#010x} prop destroy '{}' failed: {}",
					a_handle, entry.id, error);
				ok = false;
			} else {
				REX::DEBUG("[Scene] scene {:#010x} destroyed prop '{}'", a_handle, entry.id);
			}
		}
		return ok;
	}

	void SceneRuntime::AttachSceneProp(
		std::int32_t a_handle, const Registry::ActionEntry& a_action)
	{
		RE::Actor* actor = nullptr;
		Animation::SkeletonTarget skeleton = Animation::SkeletonTarget::kThirdPerson;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (!slot || slot->participants.empty()) {
				return;
			}
			const auto roleIndex = FindRoleIndex(slot->definition.get(), a_action.role);
			if (roleIndex && *roleIndex < slot->participants.size()) {
				actor = slot->participants[*roleIndex];
				if (slot->definition && *roleIndex < slot->definition->roles.size()) {
					skeleton = slot->definition->roles[*roleIndex].skeleton;
				}
			}
		}
		if (!actor) {
			REX::DEBUG("[Scene] scene {:#010x} osf.prop.attach '{}' — role '{}' resolved no actor",
				a_handle, a_action.prop, a_action.role);
			return;
		}
		(void)AttachSceneProp(a_handle, a_action.prop, actor, a_action.propSource, a_action.propAttachment, skeleton);
	}

	void SceneRuntime::DestroySceneProp(
		std::int32_t a_handle, std::string_view a_prop)
	{
		if (a_prop.empty()) {
			return;
		}
		(void)DetachSceneProp(a_handle, a_prop);
	}
}
