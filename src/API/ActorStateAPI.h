#pragma once
#include "API/OSFActorState.h"

namespace OSF::API::ActorStateAPI
{
	void             InitializeVisibility(bool a_verifiedRuntime);
	ActorStateStatus ReadChanges(std::uint64_t, ActorStateChanges*);
	ActorStateStatus ReadInventory(RE::Actor*, ActorInventory*);
	ActorStateStatus ReadEquipment(RE::Actor*, RE::TESBoundObject*, ActorEquipmentState*);
	ActorStateStatus ReadEquipmentVisibility(RE::Actor*, ActorEquipmentVisibility*);

	namespace detail
	{
		// Evaluates Starfield.esm's ActorShouldShowSpacesuit (7 items: 0 && 1 && 2 && (3 || 4 || 5 || 6))
		// and ActorShouldShowSpacesuitHelmet (4 items: 0 && 1 && 2 && 3).
		template <class EvalSuit, class EvalHelmet>
		[[nodiscard]] std::uint32_t EvaluateSpacesuitVisibility(EvalSuit&& a_evalSuit, EvalHelmet&& a_evalHelmet)
		{
			const bool suitShown =
				a_evalSuit(0) && a_evalSuit(1) && a_evalSuit(2) &&
				(a_evalSuit(3) || a_evalSuit(4) || a_evalSuit(5) || a_evalSuit(6));
			if (!suitShown) {
				return 0u;
			}
			const bool helmetShown =
				a_evalHelmet(0) && a_evalHelmet(1) && a_evalHelmet(2) && a_evalHelmet(3);
			return VisibilitySpacesuitDrawn | (helmetShown ? VisibilityHelmetDrawn : 0u);
		}
	}
}
