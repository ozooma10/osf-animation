#include "Scene/SceneRuntime.h"

#include "Props/PropService.h"
#include "Util/StringUtil.h"

#include <algorithm>

namespace OSF::Scene
{
	void SceneRuntime::AttachSceneProp(
		std::int32_t a_handle, const Registry::ActionEntry& a_action)
	{
		RE::Actor* actor = nullptr;
		Animation::SkeletonTarget skeleton = Animation::SkeletonTarget::kThirdPerson;
		// The copied NiPointers keep a live prop alive while it is reattached outside _lock.
		Props::Instance existing;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (!slot || slot->participants.empty()) {
				return;
			}
			std::size_t roleIndex = 0;
			bool foundRole = false;
			if (a_action.role.empty()) {
				roleIndex = 0;
				foundRole = true;
			} else if (slot->definition) {
				for (std::size_t i = 0; i < slot->definition->roles.size(); ++i) {
					if (Util::IEquals(slot->definition->roles[i].name, a_action.role)) {
						roleIndex = i;
						foundRole = true;
						break;
					}
				}
			}
			if (foundRole && roleIndex < slot->participants.size()) {
				actor = slot->participants[roleIndex];
				if (slot->definition && roleIndex < slot->definition->roles.size()) {
					skeleton = slot->definition->roles[roleIndex].skeleton;
				}
			}
			if (actor) {
				const auto it = std::find_if(
					slot->props.begin(), slot->props.end(),
					[&](const ActiveProp& a_prop) {
						return a_prop.id == a_action.prop;
					});
				if (it != slot->props.end()) {
					existing = it->instance;
				}
			}
		}
		if (!actor) {
			REX::DEBUG("[Scene] scene {:#010x} osf.prop.attach '{}' — role '{}' resolved no actor",
				a_handle, a_action.prop, a_action.role);
			return;
		}

		std::string error;
		auto& service = Props::PropService::GetSingleton();
		if (!existing.Empty()) {
			if (!service.Attach(existing, actor, a_action.propAttachment, &error, skeleton)) {
				REX::WARN("[Scene] scene {:#010x} prop reattach '{}' failed: {}",
					a_handle, a_action.prop, error);
				return;
			}

			bool retained = false;
			{
				std::lock_guard l{ _lock };
				if (Slot* slot = Resolve(a_handle)) {
					const auto it = std::find_if(
						slot->props.begin(), slot->props.end(),
						[&](const ActiveProp& a_prop) {
							return a_prop.id == a_action.prop &&
								a_prop.instance.object.get() == existing.object.get();
						});
					if (it != slot->props.end()) {
						it->instance.actorRoot = existing.actorRoot;
						retained = true;
					}
				}
			}
			if (!retained) {
				if (!service.Destroy(existing, &error)) {
					REX::ERROR("[Scene] scene {:#010x} orphaned prop '{}' cleanup failed: {}",
						a_handle, a_action.prop, error);
				}
			}
			return;
		}

		auto created = service.CreateAttached(
			actor, a_action.propSource, a_action.propAttachment, &error, skeleton);
		if (created.Empty()) {
			REX::WARN("[Scene] scene {:#010x} prop create '{}' failed: {}",
				a_handle, a_action.prop, error);
			return;
		}
		const auto sourceForm = created.sourceForm;

		bool recorded = false;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (slot) {
				const auto duplicate = std::find_if(
					slot->props.begin(), slot->props.end(),
					[&](const ActiveProp& a_prop) {
						return a_prop.id == a_action.prop;
					});
				if (duplicate == slot->props.end()) {
					slot->props.push_back(
						ActiveProp{ a_action.prop, std::move(created) });
					slot->AddLedger(Mechanism::kProps);
					recorded = true;
				}
			}
		}
		if (!recorded) {
			if (!service.Destroy(created, &error)) {
				REX::ERROR("[Scene] scene {:#010x} unrecorded prop '{}' cleanup failed: {}",
					a_handle, a_action.prop, error);
			}
			return;
		}

		REX::DEBUG("[Scene] scene {:#010x} attached prop '{}' (form {:08X}) to '{}'",
			a_handle, a_action.prop, sourceForm, a_action.propAttachment.targetNode);
	}

	void SceneRuntime::DestroySceneProp(
		std::int32_t a_handle, std::string_view a_prop)
	{
		Props::Instance instance;
		{
			std::lock_guard l{ _lock };
			Slot* slot = Resolve(a_handle);
			if (!slot) {
				return;
			}
			const auto it = std::find_if(
				slot->props.begin(), slot->props.end(),
				[&](const ActiveProp& a_live) {
					return a_live.id == a_prop;
				});
			if (it == slot->props.end()) {
				return;
			}
			instance = std::move(it->instance);
			slot->props.erase(it);
			if (slot->props.empty()) {
				const auto ledger = std::find(
					slot->ledger.begin(), slot->ledger.end(),
					Mechanism::kProps);
				if (ledger != slot->ledger.end()) {
					slot->ledger.erase(ledger);
				}
			}
		}

		std::string error;
		if (!Props::PropService::GetSingleton().Destroy(instance, &error)) {
			REX::ERROR("[Scene] scene {:#010x} prop destroy '{}' failed: {}",
				a_handle, a_prop, error);
			return;
		}
		REX::DEBUG("[Scene] scene {:#010x} destroyed prop '{}'", a_handle, a_prop);
	}
}
