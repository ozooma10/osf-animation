#pragma once

#include "Player/InputLockState.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace OSF::Player
{
	// Vanilla-input suppression via an input-enable layer; SceneControls governs OSF commands.
	class PlayerInputLockService
	{
	public:
		static PlayerInputLockService& GetSingleton();

		// Also clears the AI-driven flag unconditionally after world replacement.
		void OnStopAll();

		// Game-thread save events: keep this layer's disabled bits out of the vanilla save.
		void OnSaveBegin();
		void OnSaveEnd();

		// Idempotent; released by the matching false call or OnStopAll.
		void SetPlayerInputLock(bool a_enable);

		void SetStandaloneLock(bool a_enable) { SetPlayerInputLock(a_enable); }

		// Opt-in Menu/Inventory suppression while the scene player input lock is active
		// (blocks Tab/DataMenu and Inventory while leaving Esc/PauseMenu enabled).
		void SetSuppressSceneMenu(bool a_suppress);

		// Lock-free, any-thread snapshot of whether the OSF player input lock is engaged.
		[[nodiscard]] bool IsPlayerInputLocked() const noexcept
		{
			return state.applied.load(std::memory_order_acquire);
		}

		// Needed after a load and after tfc, which can leave it set.
		void ClearAIDriven();

	private:
		PlayerInputLockService();

		bool EnsureLayer();
		bool UpdateLayer(bool a_owned, bool a_saving, bool a_suppressMenu);

		std::mutex lock;
		// Submission order keeps a new-world request behind the corresponding reset.
		std::mutex requestLock;
		std::atomic<std::uint64_t> taskEpoch{ 1 };
		InputLockState state;
		RE::BSInputEnableLayer* inputLayer = nullptr;
		std::uint64_t m_hotkeyLayerToken{};
		// kSceneUserEvents / kSceneOtherEvents, fixed at construction.
		const uint32_t userMask;
		const uint32_t otherMask;
	};
}
