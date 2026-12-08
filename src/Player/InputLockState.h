#pragma once

#include <atomic>

namespace OSF::Player
{
	// Writers hold PlayerInputLockService's mutex. Queries observe only completed
	// changes to the game's movement layer, including temporary save suspension.
	struct InputLockState
	{
		bool owned{};
		bool saveSuspended{};
		std::atomic<bool> applied{};

		template<class EnsureLayer, class SetDisabled>
		bool Update(bool a_owned, bool a_saving, EnsureLayer&& a_ensureLayer, SetDisabled&& a_setDisabled)
		{
			if (a_owned && !owned && !a_ensureLayer()) return false;
			const bool disable = a_owned && !a_saving;
			if (disable != applied.load(std::memory_order_relaxed)) {
				a_setDisabled(disable);
				applied.store(disable, std::memory_order_release);
			}
			owned = a_owned;
			saveSuspended = a_saving;
			return true;
		}
	};
}
