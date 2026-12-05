#include "API/ActorStateAPI.h"
#include "ActorState/Service.h"
#include "Util/NativeMainThreadQueue.h"

namespace OSF::API::ActorStateAPI
{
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
}
