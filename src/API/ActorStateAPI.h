#pragma once
#include "API/OSFActorState.h"

namespace OSF::API::ActorStateAPI
{
	ActorStateStatus ReadChanges(std::uint64_t, ActorStateChanges*);
	ActorStateStatus ReadInventory(RE::Actor*, ActorInventory*);
	ActorStateStatus ReadEquipment(RE::Actor*, RE::TESBoundObject*, ActorEquipmentState*);
}
