#pragma once
// Private fixture ABI shared only by instrumented Animation and Intimacy.
#include "API/OSFActorState.h"

namespace OSF::API {
	inline constexpr std::uint32_t ActorEquipmentReplaceGroup = 2;
	struct TestEquipmentRequest : ActorEquipmentRequest {
		TestEquipmentRequest() { size = sizeof(TestEquipmentRequest); }
		std::uint32_t group{};
	};
	struct EngineTestAPI {
		std::uint64_t (*CreateActorStateScope)(std::int32_t scene);
		ActorStateStatus (*AcquireActorEquipment)(std::uint64_t scope, const TestEquipmentRequest*, std::uint64_t* claim);
		ActorStateStatus (*ReleaseActorStateClaim)(std::uint64_t scope, std::uint64_t claim);
		ActorStateStatus (*ReleaseActorStateGroup)(std::uint64_t scope, std::uint32_t group);
		ActorStateStatus (*CloseActorStateScope)(std::uint64_t scope);
		ActorStateStatus (*ReadActorStateRevision)(std::uint32_t actor, ActorStateRevision*);
	};
}
