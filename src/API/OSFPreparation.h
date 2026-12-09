#pragma once
#include "OSFActorState.h"

namespace OSF::API
{
	inline constexpr std::uint32_t kPreparationVersion = 3;
	enum class PreparationKind : std::uint32_t
	{
		Start,
		Transition,
		Stage,
		Refresh
	};
	enum class PreparationOrigin : std::uint32_t { Caller, ManualEdge, TimedCue, PlaybackCompletion };
	enum class PreparationDecision : std::uint32_t
	{
		Approve,
		Pending,
		Veto
	};
	enum class PreparationOutcome : std::uint32_t
	{
		Committed,
		Vetoed,
		Failed,
		Cancelled,
		TimedOut,
		OwnerWithdrawn,
		WorldReset
	};
	struct PreparedEquipmentResult {
		const ActorEquipmentRequest* request{};
		ActorStateStatus status{};
	};
	struct PreparationContext
	{
		std::uint32_t        size{ sizeof(PreparationContext) }, version{ kPreparationVersion };
		std::uint64_t        attempt{}, provider{};
		std::int32_t         scene{};
		PreparationKind      kind{};
		PreparationOrigin    origin{};
		bool                 covered{};
		const char*          fromNode{};
		const char*          toNode{};
		std::int32_t         fromStage{ -1 }, toStage{ -1 };
		const std::uint32_t* actors{};  // exact destination role order, world-local form IDs
		std::uint32_t        actorCount{};
		// Borrowed for ready, commit and release. Only this preparer's requests, in call order.
		const PreparedEquipmentResult* equipment{};
		std::uint32_t equipmentCount{};
	};
	struct ScenePreparer
	{
		std::uint32_t size{ sizeof(ScenePreparer) }, version{ kPreparationVersion };
		std::int32_t  order{};            // ascending, registration order breaks ties
		std::uint32_t timeoutMs{ 5000 };  // 1..5000, bounds the entire attempt (minimum across providers)
		// Plan runs once. Pending is valid only from ready, which is polled every drain.
		PreparationDecision (*plan)(const PreparationContext*, void*){};
		PreparationDecision (*ready)(const PreparationContext*, void*){};
		// Optional pair. Commit may take a publication lease. Every entered commit
		// gets one reverse-order release before finish, including on refusal or throw.
		bool (*commit)(const PreparationContext*, void*){};
		void (*release)(const PreparationContext*, void*){};
		void (*finish)(const PreparationContext*, PreparationOutcome, void*){};
		void* context{};
	};
}
