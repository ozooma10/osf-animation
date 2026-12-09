#pragma once

#include <atomic>
#include <utility>

namespace OSF::Player
{
	// Writers hold PlayerInputLockService's mutex. Queries observe only completed
	// changes to the game's movement layer, including temporary save suspension.
	struct InputLockState
	{
		bool owned{};
		bool saveSuspended{};
		bool suppressMenu{};
		std::atomic<bool> applied{};
		std::atomic<bool> menuApplied{};

		template<class EnsureLayer, class SetDisabled, class SetMenuDisabled>
		bool Update(bool a_owned, bool a_saving, bool a_suppressMenu,
			EnsureLayer&& a_ensureLayer, SetDisabled&& a_setDisabled, SetMenuDisabled&& a_setMenuDisabled)
		{
			if (a_owned && !owned && !a_ensureLayer()) return false;
			const bool disable = a_owned && !a_saving;
			const bool disableMenu = disable && a_suppressMenu;
			if (disable != applied.load(std::memory_order_relaxed)) {
				a_setDisabled(disable);
				applied.store(disable, std::memory_order_release);
			}
			if (disableMenu != menuApplied.load(std::memory_order_relaxed)) {
				a_setMenuDisabled(disableMenu);
				menuApplied.store(disableMenu, std::memory_order_release);
			}
			owned = a_owned;
			saveSuspended = a_saving;
			suppressMenu = a_suppressMenu;
			return true;
		}

		template<class EnsureLayer, class SetDisabled>
		bool Update(bool a_owned, bool a_saving, EnsureLayer&& a_ensureLayer, SetDisabled&& a_setDisabled)
		{
			return Update(a_owned, a_saving, false, std::forward<EnsureLayer>(a_ensureLayer),
				std::forward<SetDisabled>(a_setDisabled), [](bool) {});
		}
	};
}
