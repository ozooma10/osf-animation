#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

namespace OSF::Camera
{
	enum class ShipLightingMode : std::uint32_t
	{
		kInteriorInSpace = 1
	};

	// FreeWalk::Begin selects flight lighting even when walking inside the ship.
	// Match the engine's on-foot choice for the current ship, once after entry.
	template <class Player, class SetLighting>
	void RestoreFreeWalkLighting(Player* player, SetLighting setLighting)
	{
		auto* ship = player ? player->GetSpaceship() : nullptr;
		if (ship && ship->IsInSpace(false) && ship->GetSpaceshipPilot() != player) {
			setLighting(*ship, ShipLightingMode::kInteriorInSpace);
		}
	}

	// Only one scene can hold the player. Ledger changes and world reset publish
	// intent, while the camera tick owns the process-wide setting and its baseline.
	class ShipOrbitFallback
	{
	public:
		void SetRequested(bool requested) { m_requested.store(requested); }

		template <class InSpace, class FindCollision>
		void Tick(InSpace inSpace, FindCollision findCollision)
		{
			const bool hold = m_requested.load() && inSpace();
			if (!hold && !m_original.has_value()) return;
			auto* collision = findCollision();
			if (!collision) return;

			const bool enabled = collision->GetBool();
			if (hold) {
				if (!m_original.has_value()) m_original = enabled;
				if (enabled) collision->SetBool(false);
			} else {
				// Restore only what we turned off. An already-disabled setting stays disabled.
				if (*m_original && !enabled) collision->SetBool(true);
				m_original.reset();
			}
		}

	private:
		std::atomic_bool    m_requested{};
		std::optional<bool> m_original;
	};
}
