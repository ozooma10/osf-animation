#include "API/EngineSettings.h"
#include "Util/NativeMainThreadQueue.h"
#include "Player/PlayerInputLockService.h"

namespace OSF::Player
{
	namespace
	{
		// POVSwitch stays enabled: the mouse wheel rides the POV control, so blocking it kills scroll-zoom.
		// CameraService::Tick bounces a full zoom-in back to third person.
		constexpr auto kSceneUserEvents =
			RE::USER_EVENT_FLAG::Movement |
			RE::USER_EVENT_FLAG::Fighting |
			RE::USER_EVENT_FLAG::Sneaking |
			RE::USER_EVENT_FLAG::Activation;

		constexpr auto kSceneOtherEvents =
			RE::OTHER_EVENT_FLAG::Activate |
			RE::OTHER_EVENT_FLAG::Running |
			RE::OTHER_EVENT_FLAG::Sprinting |
			RE::OTHER_EVENT_FLAG::HandScanner |
			RE::OTHER_EVENT_FLAG::Favorites;

		// Optional menu suppression (Tab/DataMenu + Inventory); intentionally excludes Journal (PauseMenu/Esc).
		constexpr auto kMenuUserEvents = RE::USER_EVENT_FLAG::Menu;
		constexpr auto kMenuOtherEvents = RE::OTHER_EVENT_FLAG::Inventory;

		// AI-driven persists in saves; only cleared here, never set (it blocks camera look). Via the Papyrus VM, any thread.
		void SetPlayerAIDriven(bool a_driven)
		{
			Util::NativeMainThreadQueue::Post([a_driven]() {
				auto* game = RE::GameVM::GetSingleton();
				auto* vm = game ? game->GetVM() : nullptr;
				if (!vm) {
					return;
				}
				const bool dispatched = vm->DispatchStaticCall(
					"Game", "SetPlayerAIDriven",
					[&](RE::BSScrapArray<RE::BSScript::Variable>& a_args) {
						a_args.clear();
						a_args.resize(1);
						RE::BSScript::PackVariable(a_args[0], a_driven);
						return true;
					},
					RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>(), 0);
				if (!dispatched) {
					REX::TRACE("[Player] Game.SetPlayerAIDriven({}) dispatch failed (VM rebuilding mid-load?) -- player AI-driven state may lag until the next load", a_driven);
				}
			});
		}
	}

	PlayerInputLockService::PlayerInputLockService() :
		userMask(static_cast<uint32_t>(kSceneUserEvents)),
		otherMask(static_cast<uint32_t>(kSceneOtherEvents))
	{}

	PlayerInputLockService& PlayerInputLockService::GetSingleton()
	{
		static PlayerInputLockService instance;
		return instance;
	}

	void PlayerInputLockService::OnStopAll()
	{
		std::scoped_lock requestGuard{ requestLock };
		const auto epoch = taskEpoch.fetch_add(1, std::memory_order_acq_rel) + 1;
		// OnStopAll runs only on a load; clear a persisted AI-driven flag.
		SetPlayerAIDriven(false);

		Util::NativeMainThreadQueue::Post([this, epoch]() {
			std::scoped_lock guard{ lock };
			if (taskEpoch.load(std::memory_order_acquire) != epoch) {
				return;
			}
			const bool wasOwned = state.owned;
			UpdateLayer(false, false, false);
			if (wasOwned) {
				REX::DEBUG("[Player] input lock restored for StopAll");
			}
		});
	}

	void PlayerInputLockService::OnSaveBegin()
	{
		std::scoped_lock guard{ lock };
		UpdateLayer(state.owned, true, state.suppressMenu);
	}

	void PlayerInputLockService::OnSaveEnd()
	{
		std::scoped_lock guard{ lock };
		UpdateLayer(state.owned, false, state.suppressMenu);
	}

	void PlayerInputLockService::ClearAIDriven()
	{
		SetPlayerAIDriven(false);
	}

	void PlayerInputLockService::SetPlayerInputLock(bool a_enable)
	{
		std::scoped_lock requestGuard{ requestLock };
		const auto epoch = taskEpoch.load(std::memory_order_acquire);
		Util::NativeMainThreadQueue::Post([this, a_enable, epoch]() {
			std::scoped_lock guard{ lock };
			if (taskEpoch.load(std::memory_order_acquire) != epoch || a_enable == state.owned) {
				return;
			}
			if (!UpdateLayer(a_enable, state.saveSuspended, state.suppressMenu)) {
				REX::WARN("[Player] input lock: failed to allocate input-disable layer");
				return;
			}
			if (a_enable) {
				REX::DEBUG("[Player] input lock engaged (movement only -- camera look stays free)");
			} else {
				// tfc can leave AI-driven set on a pinned participant after toggling off.
				SetPlayerAIDriven(false);
				REX::DEBUG("[Player] input lock released");
			}
		});
	}

	void PlayerInputLockService::SetSuppressSceneMenu(bool a_suppress)
	{
		std::scoped_lock requestGuard{ requestLock };
		const auto epoch = taskEpoch.load(std::memory_order_acquire);
		Util::NativeMainThreadQueue::Post([this, a_suppress, epoch]() {
			std::scoped_lock guard{ lock };
			if (taskEpoch.load(std::memory_order_acquire) != epoch || a_suppress == state.suppressMenu) {
				return;
			}
			(void)UpdateLayer(state.owned, state.saveSuspended, a_suppress);
		});
	}

	bool PlayerInputLockService::EnsureLayer()
	{
		if (inputLayer) {
			return true;
		}

		auto* manager = RE::BSInputEnableManager::GetSingleton();
		if (!manager) {
			return false;
		}

		RE::BSInputEnableLayer* layer = nullptr;
		if (!manager->AllocateNewLayer(&layer, "OSF player input lock")) {
			return false;
		}

		inputLayer = layer;
		return inputLayer != nullptr;
	}

	bool PlayerInputLockService::UpdateLayer(bool a_owned, bool a_saving, bool a_suppressMenu)
	{
		return state.Update(
			a_owned, a_saving, a_suppressMenu,
			[this] { return EnsureLayer(); },
			[this](bool disabled) {
				// Scope permission to the applied lock, including temporary suspension during a save.
				if (!disabled) API::ReleaseHotkeyLayer(std::exchange(m_hotkeyLayerToken, 0));
				inputLayer->EnableUserEvent(static_cast<RE::USER_EVENT_FLAG>(userMask), !disabled, RE::USER_EVENT_SENDER_ID::Script);
				inputLayer->EnableOtherEvent(static_cast<RE::OTHER_EVENT_FLAG>(otherMask), !disabled, RE::USER_EVENT_SENDER_ID::Script);
				if (disabled) m_hotkeyLayerToken = API::AllowHotkeysForInputLayer(inputLayer->GetLayerID());
			},
			[this](bool menuDisabled) {
				inputLayer->EnableUserEvent(kMenuUserEvents, !menuDisabled, RE::USER_EVENT_SENDER_ID::Script);
				inputLayer->EnableOtherEvent(kMenuOtherEvents, !menuDisabled, RE::USER_EVENT_SENDER_ID::Script);
			});
	}
}
