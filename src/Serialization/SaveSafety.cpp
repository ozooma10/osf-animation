#include "Serialization/SaveSafety.h"
#include "Profiling/Profile.h"
#include "Profiling/ProfilerHost.h"

#include "API/EngineServices.h"
#include "Animation/GraphManager.h"
#include "Audio/SoundService.h"
#include "Camera/CameraService.h"
#include "Input/InputService.h"
#include "Player/PlayerInputLockService.h"
#include "Scene/FacePerformance.h"
#include "Scene/SceneEventRelay.h"
#include "Scene/SceneRuntime.h"
#include "Serialization/PersistenceHost.h"
#include "UI/FadeService.h"
#include "UI/Subtitle.h"
#include "Util/Hooking.h"
#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/OptionalRelocation.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"
#ifdef OSF_ANIMATION_SMOKE
#include "Testing/AnimationSmoke.h"
#endif

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

namespace OSF::Serialization::SaveSafety
{
	namespace
	{
		using RequestedSave = bool(RE::BGSSaveLoadManager*, const char*, std::int32_t, std::uint32_t);
		using RequestedSaveHook = REL::THook<RequestedSave>;
		std::optional<RequestedSaveHook>& RequestedSaveHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<RequestedSaveHook> hook;
			return hook;
		}

		// A save runs within a few frames; one this long without its end event is treated as ended.
		// Frame time, not wall time: a save that blocks the game thread, or focus loss, counts one step.
		constexpr std::uint64_t kMaxSaveWindowMs = 30000;
		std::atomic<bool>          g_saveOpen{};
		std::atomic<std::uint64_t> g_saveBegan{};

		void BeginSave()
		{
			OSF_PROFILE_SCOPE("Save.Begin");
			// Active frame time stands still for the window: no preparation, cover or held-fade
			// deadline counts the save.
			if (!g_saveOpen.exchange(true)) g_saveBegan = Util::FrameTime::Get().Now();
			Util::FrameTime::Get().SetSuspended(true);
			Animation::GraphManager::GetSingleton().OnSaveBegin();
			Scene::SceneRuntime::GetSingleton().OnSaveBegin();
			Player::PlayerInputLockService::GetSingleton().OnSaveBegin();
		}

		void EndSave()
		{
			if (!g_saveOpen.exchange(false)) {
				return;
			}
			OSF_PROFILE_SCOPE("Save.End");
			Util::FrameTime::Get().SetSuspended(false);
			Scene::SceneRuntime::GetSingleton().OnSaveEnd();
			Player::PlayerInputLockService::GetSingleton().OnSaveEnd();
			Animation::GraphManager::GetSingleton().OnSaveEnd();
		}

		bool RequestedSaveThunk(RE::BGSSaveLoadManager* manager, const char* name,
			std::int32_t slot, std::uint32_t flags)
		{
			// Game.RequestSave's bit-1 path omits SaveLoadEvent Begin. This call is
			// synchronous on the main request pump, before serialization starts.
			// Do not move inventory mutations into the persistence writer's worker hook.
			BeginSave();
			struct ResumeOnReturn { ~ResumeOnReturn() { EndSave(); } } resume;
			return (*RequestedSaveHookSlot())(manager, name, slot, flags);
		}

		bool InstallRequestedSaveHook()
		{
			// 1.16.244: 98691+0x5E2 -> 98622. Gate the CALL5 destination before patching.
			// Canonical evidence: OSF RE engine.save_load, Haters save-timeout run.
			constexpr REL::ID pump{ 98691 }, save{ 98622 };
			constexpr std::ptrdiff_t offset = 0x5E2;
			const auto base = Util::CodeAddress(pump, offset + 5);
			const auto expected = Util::CodeAddress(save);
			const auto site = base + offset;
			if (!base || !expected || *reinterpret_cast<const std::uint8_t*>(site) != 0xE8 ||
				REL::ASM::CALL5::TARGET(site) != expected) {
				REX::ERROR("[Save] requested-save hook rejected: native dispatch differs from verified 1.16.244");
				return false;
			}
			auto& hook = RequestedSaveHookSlot();
			hook.emplace("[Save] RequestSave", pump, offset, &RequestedSaveThunk);
			if (!hook->Init() || !hook->Enable()) {
				hook.reset();
				return false;
			}
			return true;
		}

		bool IsWorldReplacingLoadOp(RE::SaveLoadEvent::OpType a_opType)
		{
			using OpType = RE::SaveLoadEvent::OpType;
			return a_opType == OpType::kLoadMostRecent ||
			       a_opType == OpType::kQuickload ||
			       a_opType == OpType::kLoad ||
			       a_opType == OpType::kLoadNamedFile;
		}

		// Ops that reset the Papyrus VM. Quit-to-menu matters too: New Game fires no SaveLoadEvent of its own.
		bool IsVMEndingOp(RE::SaveLoadEvent::OpType a_opType)
		{
			using OpType = RE::SaveLoadEvent::OpType;
			return IsWorldReplacingLoadOp(a_opType) ||
			       a_opType == OpType::kExitSaveToMainMenu ||
			       a_opType == OpType::kExitSaveToDesktop;
		}

		bool IsSaveOp(RE::SaveLoadEvent::OpType a_opType)
		{
			using OpType = RE::SaveLoadEvent::OpType;
			return a_opType == OpType::kAutosave ||
			       a_opType == OpType::kQuicksave ||
			       a_opType == OpType::kManualSave ||
			       a_opType == OpType::kExitSaveToMainMenu ||
			       a_opType == OpType::kExitSaveToDesktop;
		}

		class SaveLoadSink : public RE::BSTEventSink<RE::SaveLoadEvent>
		{
		public:
			static SaveLoadSink* GetSingleton()
			{
				// Process lifetime: registered with RE::SaveLoadEvent source and never unregistered.
				static auto* const instance = new SaveLoadSink();
				return instance;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::SaveLoadEvent& a_event,
				RE::BSTEventSource<RE::SaveLoadEvent>*) override
			{
				if (a_event.status == RE::SaveLoadEvent::Status::kBegin) {
					// Strip NPC kAnimationDriven before actor state serializes so a mid-scene save can't bake it in.
					// Must run first so exit saves write the scrubbed state too.
					if (IsSaveOp(a_event.opType)) {
						BeginSave();
					}
					// Cached Papyrus receivers dangle after VM teardown; kBegin is the last safe point to drop them.
					if (IsVMEndingOp(a_event.opType)) {
						Scene::SceneEventRelay::GetSingleton().Clear();
					}
					// Loads only: saving must retain live scene ownership, including exit saves.
					if (IsWorldReplacingLoadOp(a_event.opType)) {
						// The request pump sends Begin on the main thread while the old controllers are live,
						// including a quickload that will be refused before it reaches the loader.
						Scene::FacePerformance::ReleaseBeforeLoad();
						PersistenceHost::BeginLoad("SaveLoadEvent begin");
					}
				} else {
					if ((a_event.opType == RE::SaveLoadEvent::OpType::kExitSaveToMainMenu ||
					     a_event.opType == RE::SaveLoadEvent::OpType::kExitSaveToDesktop) &&
						a_event.status == RE::SaveLoadEvent::Status::kSaveCompleted) {
						// Exit save completed; drop live world state before Main Menu / New Game / Desktop teardown.
						OnWorldReset(a_event.opType == RE::SaveLoadEvent::OpType::kExitSaveToDesktop
							? "exit to desktop"
							: "exit to main menu");
					} else {
						// Any terminal status closes the save window; no-op when none is open.
						EndSave();
						if (IsWorldReplacingLoadOp(a_event.opType)) {
							PersistenceHost::AbortLoad();
						}
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		class LoadGameSink : public RE::BSTEventSink<RE::TESLoadGameEvent>
		{
		public:
			static LoadGameSink* GetSingleton()
			{
				// Process lifetime: registered with RE::TESLoadGameEvent source and never unregistered.
				static auto* const instance = new LoadGameSink();
				return instance;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESLoadGameEvent&,
				RE::BSTEventSource<RE::TESLoadGameEvent>*) override
			{
				PersistenceHost::OnLoadBackstop();
				// The save itself may carry the AI-driven flag (free-camera saves), leaving the player stuck.
				// No full StopAll here: it would discard scenes persistence clients just restored.
				Player::PlayerInputLockService::GetSingleton().ClearAIDriven();
				// Recovers a camera left in an OSF alt state with its driver stopped.
				Camera::CameraService::GetSingleton().OnPostLoad();
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// Verified on 1.16.244.0: Main::ResetWorld (ID 99468, RVA 0x1896280) fires
		// BSTGlobalEvent::EventSource<GameResetEvent> synchronously at +0x69 (RVA 0x18962E9),
		// strictly before tearing down dynamic forms, GameVM, and replacing PlayerCharacter.
		// Covers Unity/NG+ (CreateStarbornGame, 0x86), New Game (0x85), quit-to-menu without
		// exitsave (0x84), and death-with-no-saves — all paths that bypass BGSSaveLoadGame::LoadGame.
		struct GameResetEvent
		{
			bool fullReset{};
		};
		static_assert(sizeof(GameResetEvent) == 1);

		RE::BSTEventSource<GameResetEvent>* ResolveGameResetEventSource()
		{
			constexpr REL::ID kGetEventSource{ 99638 };
			constexpr REL::ID kStaticSource{ 939772 };
			constexpr std::array<std::uint8_t, 24> kPrologue{
				0x48, 0x83, 0xEC, 0x28,
				0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
				0xBA, 0xB8, 0x00, 0x00, 0x00,
				0x48, 0x8B, 0x08,
				0x8B, 0x04, 0x0A
			};
			const auto fnAddr = Util::CodeAddress(kGetEventSource, kPrologue.size());
			if (!Util::Hooking::PrologueMatches(fnAddr, kPrologue)) {
				REX::WARN("[Save] GameResetEvent::GetEventSource (ID {}) prologue mismatch; sink unavailable",
					kGetEventSource.id());
				return nullptr;
			}
			using GetSourceFn = RE::BSTEventSource<GameResetEvent>* (*)();
			auto* source = reinterpret_cast<GetSourceFn>(fnAddr)();
			if (!source) {
				REX::WARN("[Save] GameResetEvent::GetEventSource returned null");
				return nullptr;
			}
			const auto& mod = REX::FModule::GetExecutingModule();
			const auto expectedStatic = Util::MappedAddress(kStaticSource, mod.GetSection(".data"), sizeof(std::uintptr_t));
			const auto expectedVtbl = Util::MappedAddress(
				RE::VTABLE::BSTGlobalEvent__EventSource_GameResetEvent_[0], mod.GetSection(".rdata"), sizeof(std::uintptr_t));
			const auto liveVtbl = *reinterpret_cast<const std::uintptr_t*>(source);
			if (!expectedStatic || !expectedVtbl ||
				reinterpret_cast<std::uintptr_t>(source) != expectedStatic ||
				liveVtbl != expectedVtbl) {
				REX::WARN("[Save] GameResetEvent source verification failed (ptr={:#x} expected={:#x}, vtbl={:#x} expected={:#x})",
					reinterpret_cast<std::uintptr_t>(source), expectedStatic, liveVtbl, expectedVtbl);
				return nullptr;
			}
			return source;
		}

		class GameResetSink : public RE::BSTEventSink<GameResetEvent>
		{
		public:
			static GameResetSink* GetSingleton()
			{
				// Process lifetime: registered with GameResetEvent source and never unregistered.
				static auto* const instance = new GameResetSink();
				return instance;
			}

			RE::BSEventNotifyControl ProcessEvent(const GameResetEvent& a_event,
				RE::BSTEventSource<GameResetEvent>*) override
			{
				REX::INFO("[Save] GameResetEvent (fullReset={}) — reverting world state before engine reset",
					a_event.fullReset);
				// Main::ResetWorld tears down the Papyrus VM, dynamic forms, and replaces PlayerCharacter.
				// Drop cached Papyrus receivers and revert persistence + Layer A/B/C state synchronously
				// before PlayerCharacter is DecRef'd so retained actor NiPointers cannot keep the old
				// PlayerCharacter alive across Unity/NG+ or New Game.
				Scene::SceneEventRelay::GetSingleton().Clear();
				if (!PersistenceHost::RevertForWorldReset("game reset")) {
					OnWorldReset("game reset");
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	void OnWorldReset(const char* a_reason)
	{
		// A load can begin mid-save (or after an exit save); never leave active frame time frozen in the new world.
		g_saveOpen.store(false, std::memory_order_relaxed);
		Util::FrameTime::Get().SetSuspended(false);
#ifdef OSF_ANIMATION_SMOKE
		Testing::AnimationSmoke::OnWorldReset();
#endif
		// Bump the world epoch first so already-queued tasks from the discarded world no-op.
		auto& gm = Animation::GraphManager::GetSingleton();
		gm.BeginWorldReset();
		OSF_PROFILE_HOST_WORLD_RESET(a_reason ? a_reason : "unknown");
		API::EngineServices::WorldReset();
		// Clear Layer-B playback sinks (SceneRuntime slots, retiredParticipantRefs, props) and
		// Layer-A sessions/graphs (Graph::target) BEFORE discarding world tasks, so any in-flight
		// animation hook finishes under stateLock and cannot post a late actor NiPointer afterwards.
		gm.StopAll(a_reason);
		// Drop queued old-world tasks now so captured NiPointers/sessions release before teardown.
		Util::NativeMainThreadQueue::DiscardWorldTasks();

		// The AI-driven flag is serialized into saves, so clear it on every load even with no live lock.
		Camera::CameraService::GetSingleton().OnStopAll();
		Player::PlayerInputLockService::GetSingleton().OnStopAll();
		Input::InputService::GetSingleton().OnStopAll();

		// Release held fades before the load (the stay-faded latch crashes the load path).
		UI::FadeService::GetSingleton().OnStopAll();
		UI::Subtitle::OnStopAll();
		Audio::SoundService::GetSingleton().StopAll();
	}

	void Tick()
	{
		if (!g_saveOpen.load(std::memory_order_relaxed) || Util::FrameTime::Get().Now() - g_saveBegan < kMaxSaveWindowMs)
			return;
		REX::WARN("[Save] save window still open after {} s with no end event; closing it", kMaxSaveWindowMs / 1000);
		EndSave();
	}

	void RegisterLoadEventSinks()
	{
		PersistenceHost::RegisterEventSinks();
		REX::INFO("[Feature] Requested-Save Safety Hook {}", InstallRequestedSaveHook() ? "INSTALLED" : "UNAVAILABLE");
		if (auto* saveLoadSrc = RE::SaveLoadEvent::GetEventSource()) {
			saveLoadSrc->RegisterSink(SaveLoadSink::GetSingleton());
			REX::DEBUG("[Save] registered SaveLoadEvent begin sink");
		} else {
			REX::WARN("[Save] SaveLoadEvent source null; relying on TESLoadGameEvent backstop");
		}

		bool gameResetRegistered = false;
		if (auto* gameResetSrc = ResolveGameResetEventSource()) {
			gameResetSrc->RegisterSink(GameResetSink::GetSingleton());
			gameResetRegistered = true;
			REX::DEBUG("[Save] registered GameResetEvent pre-teardown sink");
		}
		REX::INFO("[Feature] Game-Reset Safety Sink {}", gameResetRegistered ? "REGISTERED" : "UNAVAILABLE");

		if (auto* src = RE::TESLoadGameEvent::GetEventSource()) {
			src->RegisterSink(LoadGameSink::GetSingleton());
			REX::DEBUG("[Save] registered TESLoadGameEvent backstop sink");
		} else {
			REX::ERROR("[Save] TESLoadGameEvent source null; Something very wrong");
		}
	}
}
