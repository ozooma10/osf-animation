#include "Testing/OSFEngineTestAPI.h"
#include "ActorState/Service.h"
#include "Scene/SceneRuntime.h"
#include "Util/NativeMainThreadQueue.h"

namespace {
	using namespace OSF;
	using namespace OSF::API;
	std::uint64_t CreateScope(std::int32_t scene)
	{
		try {
			if (!Util::NativeMainThreadQueue::IsDraining()) return 0;
			if (scene && Scene::SceneRuntime::GetSingleton().GetNode(scene).empty()) return 0;
			// Scene zero simulates a separate owner. Real scene tokens occupy only 32 bits.
			return ActorState::Get().CreateScope(scene ? static_cast<std::uint32_t>(scene) : UINT64_MAX);
		} catch (...) { return 0; }
	}

	ActorStateStatus AcquireEquipment(std::uint64_t scope, const TestEquipmentRequest* request, std::uint64_t* claim)
	{
		if (claim) *claim = 0;
		if (!Util::NativeMainThreadQueue::IsDraining() || !request || !claim || request->size < sizeof(TestEquipmentRequest) || !request->actor || !request->object ||
			request->operation > ActorEquipmentOperation::HideOptional || (request->flags & ~3u) ||
			(request->flags && request->operation != ActorEquipmentOperation::Equip)) return ActorStateStatus::Invalid;
		try {
			const auto session = ActorState::Get().SessionOf(scope);
			if (!session || (*session != UINT64_MAX && static_cast<std::uint32_t>(Scene::SceneRuntime::GetSingleton().GetSceneForActor(request->actor)) != *session))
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
		if (!Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try { return static_cast<ActorStateStatus>(ActorState::Get().Release(scope, claim)); } catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus ReleaseGroup(std::uint64_t scope, std::uint32_t group)
	{
		if (!Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try { return static_cast<ActorStateStatus>(ActorState::Get().ReleaseGroup(scope, group)); } catch (...) { return ActorStateStatus::Failed; }
	}
	ActorStateStatus CloseScope(std::uint64_t scope)
	{
		if (!Util::NativeMainThreadQueue::IsDraining()) return ActorStateStatus::Invalid;
		try { return static_cast<ActorStateStatus>(ActorState::Get().CloseScope(scope)); } catch (...) { return ActorStateStatus::Failed; }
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
}

extern "C" __declspec(dllexport) const OSF::API::EngineTestAPI* OSF_RequestEngineTestAPI(std::uint32_t version)
{
	using namespace OSF::API;
	static const EngineTestAPI table{CreateScope, AcquireEquipment, ReleaseClaim, ReleaseGroup, CloseScope, ReadRevision};
	return version == 1 ? &table : nullptr;
}
