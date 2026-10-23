#include "API/ActorStateAPI.h"
#include "ActorState/Service.h"
#include "Equipment/EquipmentService.h"
#include "Util/NativeMainThreadQueue.h"
#include "Scene/SceneRuntime.h"

namespace OSF::API::ActorStateAPI
{
	namespace {
		ActorStateStatus Result(ActorState::Status status)
		{
			ActorState::Report(status, "native request");
			return static_cast<ActorStateStatus>(status);
		}
		static_assert(static_cast<unsigned>(ActorState::Status::Failed) == static_cast<unsigned>(ActorStateStatus::Failed));
		static_assert(static_cast<unsigned>(ActorState::Operation::HideOptional) == static_cast<unsigned>(ActorEquipmentOperation::HideOptional));
	}
	std::uint64_t CreateScope(const char* owner, ActorStateLifetime lifetime, std::int32_t scene)
	{
		try {
			if (!owner) return 0;
			if (lifetime == ActorStateLifetime::Session && Scene::SceneRuntime::GetSingleton().GetNode(scene).empty()) return 0;
			return ActorState::Get().CreateScope(owner, static_cast<ActorState::Lifetime>(lifetime), static_cast<std::uint32_t>(scene));
		} catch (...) { return 0; }
	}
	ActorStateStatus AcquireEquipment(std::uint64_t scope, const ActorEquipmentRequest* request, std::uint64_t* claim)
	{
		if (claim) *claim = 0;
		if (!request || !claim || request->size < sizeof(ActorEquipmentRequest) || !request->actor || !request->object ||
			request->operation > ActorEquipmentOperation::HideOptional || (request->flags & ~3u) ||
			(request->flags && request->operation != ActorEquipmentOperation::Equip)) return ActorStateStatus::Invalid;
		try {
			const auto session = ActorState::Get().SessionOf(scope);
			if (!session || (*session && static_cast<std::uint32_t>(Scene::SceneRuntime::GetSingleton().GetSceneForActor(request->actor)) != *session))
				return ActorStateStatus::Invalid;
			const auto result = ActorState::Acquire(scope, request->actor, request->object,
				static_cast<ActorState::Operation>(request->operation), request->group,
				(request->flags & ActorEquipmentAllowAdd) != 0, (request->flags & ActorEquipmentReplaceGroup) != 0);
			*claim = result.handle;
			return static_cast<ActorStateStatus>(result.status);
		} catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReleaseClaim(std::uint64_t scope, std::uint64_t claim)
	{
		try { return Result(ActorState::Get().Release(scope, claim)); } catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReleaseGroup(std::uint64_t scope, std::uint32_t group)
	{
		try { return Result(ActorState::Get().ReleaseGroup(scope, group)); } catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus CloseScope(std::uint64_t scope)
	{
		try { return Result(ActorState::Get().CloseScope(scope)); } catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReadEquipment(RE::Actor* actor, RE::TESBoundObject* object, ActorEquipmentState* out)
	{
		if (!actor || !object || !out || out->size < sizeof(ActorEquipmentState) || !Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try {
			const auto state = ActorState::Get().InspectEquipment(actor->GetFormID(), object->GetFormID());
			if (!state) return ActorStateStatus::Unavailable;
			*out = {sizeof(ActorEquipmentState), state->item.count, state->item.slots, state->conflictingWornSlots, state->item.worn ? 1u : 0u};
			return ActorStateStatus::Ok;
		} catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReadInventory(RE::Actor* actor, ActorInventory* out)
	{
		if (!actor || !out || out->size < sizeof(ActorInventory) || !Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try {
			auto& store = ActorState::Get();
			const auto inventory = store.InspectInventory(actor->GetFormID());
			if (!inventory) return ActorStateStatus::Unavailable;
			if (inventory->size() > kActorInventoryLimit) return ActorStateStatus::Failed;
			auto result = std::make_unique<ActorInventory>();
			const auto revision = store.ReadRevision(actor->GetFormID());
			result->revision = {sizeof(ActorStateRevision),revision.world,revision.ownership,revision.equipment};
			for (const auto& item : *inventory) result->items[result->count++] = {item.object,item.count,item.slots,
				(item.worn ? InventoryWorn : 0u) | (item.skin ? InventorySkin : 0u) |
				(item.armor ? InventoryArmor : 0u) | (item.weapon ? InventoryWeapon : 0u)};
			*out = *result;
			return ActorStateStatus::Ok;
		} catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReadRevision(std::uint32_t actor, ActorStateRevision* out)
	{
		if (!actor || !out || out->size < sizeof(ActorStateRevision) || !Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try {
			const auto revision = ActorState::Get().ReadRevision(actor);
			*out = {sizeof(ActorStateRevision), revision.world, revision.ownership, revision.equipment};
			return ActorStateStatus::Ok;
		} catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReadChanges(std::uint64_t cursor, ActorStateChanges* out)
	{
		if (!out || out->size < sizeof(ActorStateChanges) || !Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try {
			static_assert(ActorState::kNotificationLimit == kActorStateChangeLimit);
			static_assert(static_cast<unsigned>(ActorState::RevisionCause::Reset) == static_cast<unsigned>(ActorStateChangeCause::Reset));
			const auto changes = ActorState::Get().Since(cursor);
			ActorStateChanges result;
			result.world = changes.world; result.cursor = changes.cursor; result.resnapshot = changes.resnapshot ? 1u : 0u;
			for (const auto& event : changes.events) result.events[result.count++] = {
				event.sequence, event.actor, static_cast<ActorStateChangeCause>(event.cause),
				{sizeof(ActorStateRevision), event.revision.world, event.revision.ownership, event.revision.equipment}};
			*out = result;
			return ActorStateStatus::Ok;
		} catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus Reconcile(RE::Actor* actor)
	{
		if (!actor) return ActorStateStatus::Invalid;
		try { return Result(ActorState::Get().Reconcile(actor->GetFormID())); } catch (...) { return ActorStateStatus::Failed; }
	}
}
