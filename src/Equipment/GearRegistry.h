#pragma once

// Published schema-1 registrations, with at most one carried armor item selected per logical slot.
// Lanes: Data/OSF/**/*.osfgear.json (read-only) and <Documents>\My Games\Starfield\SFSE\OSF\scene-gear.json (user).

#include <string>
#include <vector>

namespace OSF::Equipment::Gear
{
	// User lane first (wins ref collisions); Data files sorted, first-loaded wins.
	void LoadAll();

	// When off, SelectForActor returns nothing; registrations stay loaded.
	bool AutoEquip();
	void SetAutoEquip(bool a_enabled);

	// Game thread (resolves the form ref on first use). "" if the form isn't registered gear.
	std::string SlotOfForm(RE::TESFormID a_formId);

	// Game thread. One form ID per slot not in a_takenSlots (lowercase): override ("none" suppresses) > worn > ref order.
	std::vector<RE::TESFormID> SelectForActor(RE::Actor* a_actor, const std::vector<std::string>& a_takenSlots);
}
