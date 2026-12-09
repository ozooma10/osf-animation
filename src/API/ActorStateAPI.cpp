#include "API/ActorStateAPI.h"
#include "ActorState/Service.h"
#include "Util/NativeMainThreadQueue.h"

#include "RE/B/BGSConditionForm.h"
#include "RE/S/Script.h"
#include "RE/T/TESCondition.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <utility>

namespace OSF::API::ActorStateAPI
{
	namespace
	{
		// Starfield.esm engine default condition forms evaluated on the subject actor:
		//   0x000BEA53 ActorShouldShowSpacesuitHelmet (4 AND items)
		//   0x00194ABF ActorShouldShowSpacesuit (3 AND items + 4 OR items)
		constexpr RE::TESFormID kShowHelmetFormID = 0x000BEA53;
		constexpr RE::TESFormID kShowSuitFormID = 0x00194ABF;

		std::atomic<bool> g_visibilityVerified{ false };

		// 1.16.244 evaluator follows item+8 (RVA E467CF) and copies context through +0x68 (RVA E478E1);
		// the bundled CommonLib declares `next` at +0 and a 0x68-byte ConditionCheckParams.
		struct ConditionContext116244
		{
			RE::ConditionCheckParams params{};
			std::uint64_t            tail{};
		};
		static_assert(sizeof(RE::ConditionCheckParams) == 0x68 && sizeof(ConditionContext116244) == 0x70);

		const RE::TESConditionItem* NextConditionItem(const RE::TESConditionItem* a_item) noexcept
		{
			return *reinterpret_cast<const RE::TESConditionItem* const*>(
				reinterpret_cast<const std::byte*>(a_item) + 8);
		}

		// Forms can be recreated across loads; resolve per call and verify exact vanilla item count.
		template <std::size_t N>
		bool CollectConditionItems(RE::TESFormID a_id, std::array<const RE::TESConditionItem*, N>& a_out)
		{
			const auto* form = RE::TESForm::LookupByID<RE::BGSConditionForm>(a_id);
			const auto* item = form ? form->conditions.head : nullptr;
			for (auto& slot : a_out) {
				if (!item) return false;
				slot = item;
				item = NextConditionItem(item);
			}
			return !item;
		}

		bool ConditionHolds(const RE::TESConditionItem* a_item, RE::Actor* a_actor)
		{
			ConditionContext116244 ctx;
			ctx.params.actionRef.reset(a_actor);
			return a_item->IsTrue(ctx.params);
		}
	}

	void InitializeVisibility(bool a_verifiedRuntime)
	{
		g_visibilityVerified.store(a_verifiedRuntime, std::memory_order_release);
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
	ActorStateStatus ReadEquipmentVisibility(RE::Actor* actor, ActorEquipmentVisibility* out)
	{
		if (!actor || !out || out->size < sizeof(ActorEquipmentVisibility) || !Util::NativeMainThreadQueue::IsDraining())
			return ActorStateStatus::Invalid;
		if (!g_visibilityVerified.load(std::memory_order_acquire))
			return ActorStateStatus::Unavailable;
		try {
			std::array<const RE::TESConditionItem*, 4> helmet{};
			std::array<const RE::TESConditionItem*, 7> suit{};
			if (!CollectConditionItems(kShowHelmetFormID, helmet) || !CollectConditionItems(kShowSuitFormID, suit)) {
				static std::atomic<bool> warned{ false };
				if (!warned.exchange(true, std::memory_order_relaxed)) {
					REX::WARN("[Equip] vanilla spacesuit/helmet visibility conditions missing or reshaped; visibility query unavailable");
				}
				return ActorStateStatus::Unavailable;
			}
			const std::uint32_t flags = detail::EvaluateSpacesuitVisibility(
				[&](std::size_t i) { return ConditionHolds(suit[i], actor); },
				[&](std::size_t i) { return ConditionHolds(helmet[i], actor); });
			*out = { sizeof(ActorEquipmentVisibility), flags };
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
