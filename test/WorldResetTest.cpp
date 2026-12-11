// Verifies GameResetEvent pre-teardown safety (Unity/NG+, New Game, quit-to-menu without exitsave)
// against the real production SaveSafety, PersistenceHost, PersistenceBroker, and NativeMainThreadQueue.
#include "Check.h"

#include "API/EngineServices.h"
#include "Animation/GraphManager.h"
#include "Audio/SoundService.h"
#include "Camera/CameraService.h"
#include "Input/InputService.h"
#include "Papyrus/OSFScript.h"
#include "Player/PlayerInputLockService.h"
#include "Scene/FacePerformance.h"
#include "Scene/SceneEventRelay.h"
#include "Scene/SceneRuntime.h"
#include "Serialization/PersistenceHost.h"
#include "Serialization/SaveSafety.h"
#include "UI/FadeService.h"
#include "UI/Subtitle.h"
#include "Util/NativeMainThreadQueue.h"

#include "RE/B/BSTEvent.h"
#include "RE/E/Events.h"
#include "RE/IDs.h"
#include "RE/IDs_VTABLE.h"
#include "RE/N/NiSmartPointer.h"
#include "RE/T/TESFormRefCount.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using OSF::Test::Check;
using OSF::Test::Finish;

namespace
{
	struct GameResetEvent
	{
		bool fullReset{};
	};

	struct FakeGameResetSource : RE::BSTEventSource<GameResetEvent>
	{
		~FakeGameResetSource() override = default;
	};

	struct FakeSaveLoadSource : RE::BSTEventSource<RE::SaveLoadEvent>
	{
		~FakeSaveLoadSource() override = default;
	};

	struct FakeLoadGameSource : RE::BSTEventSource<RE::TESLoadGameEvent>
	{
		~FakeLoadGameSource() override = default;
	};

	struct FakeRemapSource : RE::BSTEventSource<RE::TESFormIDRemapEvent>
	{
		~FakeRemapSource() override = default;
	};

	struct FakeDeleteSource : RE::BSTEventSource<RE::TESFormDeleteEvent>
	{
		~FakeDeleteSource() override = default;
	};

	FakeGameResetSource g_gameResetSource;
	FakeGameResetSource g_wrongAddrGameResetSource;
	FakeSaveLoadSource  g_saveLoadSource;
	FakeLoadGameSource  g_loadGameSource;
	FakeRemapSource     g_remapSource;
	FakeDeleteSource    g_deleteSource;

	RE::BSTEventSource<GameResetEvent>* g_gameResetReturnPtr = &g_gameResetSource;
	int                                 g_gameResetGetterCalls = 0;
	const std::uintptr_t                kBogusVtblStorage[2]{ 1, 2 };

	// Sorted by ID for REL::IDDB::m_v0 lookup via Util::CodeAddress / Util::MappedAddress.
	// GameResetEvent's raw IDs intentionally live ONLY here (not in IDDB::offset) so any
	// regression back to aborting REL::ID::address() fails this test immediately.
	std::array<REL::IDDB::MAPPING, 3> g_optionalMappings{ {
		{ 99638, 0 },
		{ RE::VTABLE::BSTGlobalEvent__EventSource_GameResetEvent_[0].id(), 0 },
		{ 939772, 0 },
	} };

	std::uint64_t OffsetOf(const void* a_ptr)
	{
		return reinterpret_cast<std::uintptr_t>(a_ptr) - REX::FModule::GetExecutingModule().GetBaseAddress();
	}

	std::uint64_t OffsetOfAddr(std::uintptr_t a_addr)
	{
		return a_addr ? a_addr - REX::FModule::GetExecutingModule().GetBaseAddress() : 0;
	}

	struct SinkEntry
	{
		void*                         source{};
		RE::BSTEventDetail::SinkBase* sink{};
	};
	std::vector<SinkEntry> g_registeredSinks;

	void FakeRegisterSink(void* a_source, RE::BSTEventDetail::SinkBase* a_sink)
	{
		for (const auto& entry : g_registeredSinks) {
			if (entry.source == a_source && entry.sink == a_sink) {
				return;
			}
		}
		g_registeredSinks.push_back({ a_source, a_sink });
	}

	void FakeNotify(void* a_source, void* a_visitor)
	{
		using InvokeFn = RE::BSEventNotifyControl (*)(void*, RE::BSTEventDetail::SinkBase*);
		auto* const vtbl = *reinterpret_cast<void***>(a_visitor);
		const auto  invoke = reinterpret_cast<InvokeFn>(vtbl[2]);
		const auto  snapshot = g_registeredSinks;
		for (const auto& entry : snapshot) {
			if (entry.source == a_source && entry.sink) {
				(void)invoke(a_visitor, entry.sink);
			}
		}
	}

	std::size_t CountSinks(void* a_source)
	{
		return static_cast<std::size_t>(std::ranges::count_if(
			g_registeredSinks, [a_source](const SinkEntry& e) { return e.source == a_source; }));
	}

	RE::BSTEventSource<GameResetEvent>* GetFakeGameResetSource()
	{
		++g_gameResetGetterCalls;
		return g_gameResetReturnPtr;
	}
	RE::BSTEventSource<RE::SaveLoadEvent>* GetFakeSaveLoadSource() { return &g_saveLoadSource; }
	RE::BSTEventSource<RE::TESLoadGameEvent>* GetFakeLoadGameSource() { return &g_loadGameSource; }
	RE::BSTEventSource<RE::TESFormIDRemapEvent>* GetFakeRemapSource() { return &g_remapSource; }
	RE::BSTEventSource<RE::TESFormDeleteEvent>* GetFakeDeleteSource() { return &g_deleteSource; }

	std::vector<std::string> g_trace;
	std::function<void()>    g_onStopAllHook;
	int                      g_relayClears = 0;
	int                      g_stopAllCalls = 0;
	int                      g_saveBegins = 0;
	int                      g_saveEnds = 0;
	bool                     g_bindHookInstalled = true;
	int                      g_papyrusRegisterCalls = 0;

	void ResetTrace()
	{
		g_trace.clear();
		g_onStopAllHook = nullptr;
		g_relayClears = 0;
		g_stopAllCalls = 0;
		g_saveBegins = 0;
		g_saveEnds = 0;
		g_papyrusRegisterCalls = 0;
	}
}

namespace REL
{
	IDDB::IDDB()
	{
		m_v0 = g_optionalMappings;
	}

	std::uint64_t IDDB::offset(std::uint64_t a_id) const
	{
		std::uintptr_t address{};
		if (a_id == RE::ID::BSTEventSource::RegisterSink.id()) {
			address = reinterpret_cast<std::uintptr_t>(&FakeRegisterSink);
		} else if (a_id == RE::ID::BSTEventSource::Notify.id()) {
			address = reinterpret_cast<std::uintptr_t>(&FakeNotify);
		} else if (a_id == RE::ID::SaveLoadEvent::GetEventSource.id()) {
			address = reinterpret_cast<std::uintptr_t>(&GetFakeSaveLoadSource);
		} else if (a_id == RE::ID::TESLoadGameEvent::GetEventSource.id()) {
			address = reinterpret_cast<std::uintptr_t>(&GetFakeLoadGameSource);
		} else if (a_id == RE::ID::TESFormIDRemapEvent::GetEventSource.id()) {
			address = reinterpret_cast<std::uintptr_t>(&GetFakeRemapSource);
		} else if (a_id == RE::ID::TESFormDeleteEvent::GetEventSource.id()) {
			address = reinterpret_cast<std::uintptr_t>(&GetFakeDeleteSource);
		} else {
			throw std::runtime_error("Unexpected REL::ID in WorldResetTest: " + std::to_string(a_id));
		}
		return address - REX::FModule::GetExecutingModule().GetBaseAddress();
	}
}

namespace OSF::Papyrus
{
	bool BindHookInstalled() { return g_bindHookInstalled; }
	bool RegisterFunctions()
	{
		++g_papyrusRegisterCalls;
		return true;
	}
}

namespace OSF::API::EngineServices
{
	void WorldReset() { g_trace.push_back("EngineServices::WorldReset"); }
}

namespace OSF::Animation
{
	GraphManager& GraphManager::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(GraphManager)]{};
		return *reinterpret_cast<GraphManager*>(storage);
	}
	void GraphManager::BeginWorldReset() { g_trace.push_back("GraphManager::BeginWorldReset"); }
	void GraphManager::StopAll(const char*)
	{
		++g_stopAllCalls;
		g_trace.push_back("GraphManager::StopAll");
		if (g_onStopAllHook) {
			g_onStopAllHook();
		}
	}
	void GraphManager::OnSaveBegin() { ++g_saveBegins; }
	void GraphManager::OnSaveEnd() { ++g_saveEnds; }
}

namespace OSF::Scene
{
	SceneEventRelay& SceneEventRelay::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(SceneEventRelay)]{};
		return *reinterpret_cast<SceneEventRelay*>(storage);
	}
	void SceneEventRelay::Clear()
	{
		++g_relayClears;
		g_trace.push_back("SceneEventRelay::Clear");
	}

	SceneRuntime& SceneRuntime::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(SceneRuntime)]{};
		return *reinterpret_cast<SceneRuntime*>(storage);
	}
	void SceneRuntime::OnSaveBegin() {}
	void SceneRuntime::OnSaveEnd() {}

	namespace FacePerformance
	{
		void ReleaseBeforeLoad() { g_trace.push_back("FacePerformance::ReleaseBeforeLoad"); }
	}
}

namespace OSF::Camera
{
	CameraService& CameraService::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(CameraService)]{};
		return *reinterpret_cast<CameraService*>(storage);
	}
	void CameraService::OnStopAll() { g_trace.push_back("CameraService::OnStopAll"); }
	void CameraService::OnPostLoad() {}
}

namespace OSF::Player
{
	PlayerInputLockService& PlayerInputLockService::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(PlayerInputLockService)]{};
		return *reinterpret_cast<PlayerInputLockService*>(storage);
	}
	void PlayerInputLockService::OnStopAll() { g_trace.push_back("PlayerInputLockService::OnStopAll"); }
	void PlayerInputLockService::OnSaveBegin() {}
	void PlayerInputLockService::OnSaveEnd() {}
	void PlayerInputLockService::ClearAIDriven() {}
}

namespace OSF::Input
{
	InputService& InputService::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(InputService)]{};
		return *reinterpret_cast<InputService*>(storage);
	}
	void InputService::OnStopAll() { g_trace.push_back("InputService::OnStopAll"); }
}

namespace OSF::UI
{
	FadeService& FadeService::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(FadeService)]{};
		return *reinterpret_cast<FadeService*>(storage);
	}
	void FadeService::OnStopAll() { g_trace.push_back("FadeService::OnStopAll"); }

	namespace Subtitle
	{
		void OnStopAll() { g_trace.push_back("Subtitle::OnStopAll"); }
	}
}

namespace OSF::Audio
{
	SoundService& SoundService::GetSingleton()
	{
		alignas(16) static std::byte storage[sizeof(SoundService)]{};
		return *reinterpret_cast<SoundService*>(storage);
	}
	void SoundService::StopAll() { g_trace.push_back("SoundService::StopAll"); }
}

int main()
{
	using namespace OSF::Serialization;
	using namespace OSF::Util;

	std::uintptr_t realVtbl = 0;
	std::memcpy(&realVtbl, &g_gameResetSource, sizeof(realVtbl));

	// 1. Fail-closed verification: unverified game version, missing AddressLib IDs,
	//    mismatched vtable, and mismatched static source address must all refuse registration
	//    without calling aborting REL::ID::address() or invoking an unverified getter.
	g_optionalMappings[0].offset = OffsetOf(reinterpret_cast<const void*>(&GetFakeGameResetSource));
	g_optionalMappings[1].offset = OffsetOfAddr(realVtbl);
	g_optionalMappings[2].offset = OffsetOf(&g_gameResetSource);
	g_gameResetReturnPtr = &g_gameResetSource;

	g_gameResetGetterCalls = 0;
	SaveSafety::RegisterLoadEventSinks(/*a_verifiedGameVersion*/ false);
	Check(g_gameResetGetterCalls == 0 && CountSinks(&g_gameResetSource) == 0,
		"GameResetEvent skips getter and refuses registration on unverified game version");

	g_optionalMappings[0].offset = 0;
	SaveSafety::RegisterLoadEventSinks(/*a_verifiedGameVersion*/ true);
	Check(g_gameResetGetterCalls == 0 && CountSinks(&g_gameResetSource) == 0,
		"GameResetEvent fails closed without calling getter when AddressLib getter ID is absent");

	g_optionalMappings[0].offset = OffsetOf(reinterpret_cast<const void*>(&GetFakeGameResetSource));
	g_optionalMappings[1].offset = OffsetOf(kBogusVtblStorage);
	SaveSafety::RegisterLoadEventSinks(/*a_verifiedGameVersion*/ true);
	Check(g_gameResetGetterCalls == 1 && CountSinks(&g_gameResetSource) == 0,
		"GameResetEvent rejects mismatched vtable in .rdata");

	g_optionalMappings[1].offset = OffsetOfAddr(realVtbl);
	g_gameResetReturnPtr = &g_wrongAddrGameResetSource;
	SaveSafety::RegisterLoadEventSinks(/*a_verifiedGameVersion*/ true);
	Check(CountSinks(&g_gameResetSource) == 0 && CountSinks(&g_wrongAddrGameResetSource) == 0,
		"GameResetEvent rejects mismatched static source address");

	// 2. Valid source binding registers GameResetSink cleanly.
	g_gameResetReturnPtr = &g_gameResetSource;
	SaveSafety::RegisterLoadEventSinks(/*a_verifiedGameVersion*/ true);
	Check(CountSinks(&g_gameResetSource) == 1, "GameResetEvent registers sink on verified source");

	// 3. GameResetEvent synchronously tears down world state (before PersistenceHost::Initialize):
	//    - SceneEventRelay::Clear() runs first
	//    - GraphManager::StopAll() runs BEFORE NativeMainThreadQueue::DiscardWorldTasks()
	//    - Actor refs captured in queued AND late StopAll()-queued world tasks release synchronously
	//    - PostPersistent tasks (such as Outcome::WorldReset preparation cancels) survive DiscardWorldTasks
	{
		ResetTrace();
		auto actorPinBefore = std::make_shared<int>(42);
		auto actorPinDuringStop = std::make_shared<int>(99);
		const std::weak_ptr<int> weakBefore = actorPinBefore;
		const std::weak_ptr<int> weakDuringStop = actorPinDuringStop;

		int worldTaskRuns = 0;
		int persistentRuns = 0;

		NativeMainThreadQueue::Post([pin = std::move(actorPinBefore), &worldTaskRuns] {
			(void)pin;
			++worldTaskRuns;
		});
		Check(!weakBefore.expired(), "queued world task pins actor reference before GameResetEvent");

		g_onStopAllHook = [pin = std::move(actorPinDuringStop), &worldTaskRuns, &persistentRuns]() mutable {
			NativeMainThreadQueue::Post([p = std::move(pin), &worldTaskRuns] {
				(void)p;
				++worldTaskRuns;
			});
			NativeMainThreadQueue::PostPersistent([&persistentRuns] {
				++persistentRuns;
			});
		};

		g_gameResetSource.Notify(GameResetEvent{ .fullReset = true });

		Check(g_relayClears == 1, "GameResetEvent clears SceneEventRelay");
		Check(g_stopAllCalls == 1, "GameResetEvent triggers OnWorldReset even before PersistenceHost::Initialize");
		Check(weakBefore.expired(), "pre-reset queued world task released actor ref synchronously on GameResetEvent");
		Check(weakDuringStop.expired(), "world task posted during StopAll was also discarded synchronously (StopAll precedes DiscardWorldTasks)");

		// Verify strict teardown ordering.
		const auto idxOf = [](const char* name) -> std::ptrdiff_t {
			const auto it = std::ranges::find(g_trace, std::string(name));
			return it == g_trace.end() ? -1 : std::distance(g_trace.begin(), it);
		};
		Check(idxOf("SceneEventRelay::Clear") >= 0 &&
			  idxOf("SceneEventRelay::Clear") < idxOf("GraphManager::BeginWorldReset") &&
			  idxOf("GraphManager::BeginWorldReset") < idxOf("EngineServices::WorldReset") &&
			  idxOf("EngineServices::WorldReset") < idxOf("GraphManager::StopAll") &&
			  idxOf("GraphManager::StopAll") < idxOf("CameraService::OnStopAll"),
			"GameResetEvent runs Clear -> BeginWorldReset -> WorldReset -> StopAll -> Layer-C teardown in order");

		NativeMainThreadQueue::Drain();
		Check(worldTaskRuns == 0, "discarded world tasks never execute on next drain");
		Check(persistentRuns == 1, "PostPersistent task queued during StopAll survives DiscardWorldTasks and executes");
	}

	// 4. After PersistenceHost::Initialize() (even with hooks unavailable offline -> _ready == false),
	//    OSFA is registered in PersistenceBroker; GameResetEvent clears an undispatched load window and reverts.
	{
		(void)PersistenceHost::Initialize();
		ResetTrace();

		RE::SaveLoadEvent loadBegin{};
		loadBegin.opType = RE::SaveLoadEvent::OpType::kQuickload;
		loadBegin.status = RE::SaveLoadEvent::Status::kBegin;
		g_saveLoadSource.Notify(loadBegin);
		Check(g_stopAllCalls == 1, "SaveLoadEvent(kQuickload, kBegin) triggers initial persistence revert");

		// Duplicate Begin while load window is open must remain idempotent.
		g_saveLoadSource.Notify(loadBegin);
		Check(g_stopAllCalls == 1, "duplicate BeginLoad while load window is open does not double-revert");

		// GameResetEvent must clear an undispatched latched load window and revert immediately.
		g_gameResetSource.Notify(GameResetEvent{ .fullReset = true });
		Check(g_stopAllCalls == 2, "GameResetEvent reverts via PersistenceHost even when _ready is false");
		Check(g_relayClears == 3, "GameResetEvent clears SceneEventRelay (2 from load begins + 1 from reset)");

		// Subsequent BeginLoad must not be blocked by a stale load-in-progress latch.
		g_saveLoadSource.Notify(loadBegin);
		Check(g_stopAllCalls == 3, "GameResetEvent cleared load-in-progress latch so next BeginLoad still reverts");

		RE::SaveLoadEvent loadFailed{};
		loadFailed.opType = RE::SaveLoadEvent::OpType::kQuickload;
		loadFailed.status = RE::SaveLoadEvent::Status::kFailed;
		g_saveLoadSource.Notify(loadFailed);
	}

	// 5. Mid-load GameResetEvent after MarkLoadDispatched must NOT close the load window,
	//    wipe accumulated FormID remaps, or trigger a redundant RevertAll.
	{
		ResetTrace();
		RE::SaveLoadEvent loadBegin{};
		loadBegin.opType = RE::SaveLoadEvent::OpType::kQuickload;
		loadBegin.status = RE::SaveLoadEvent::Status::kBegin;
		g_saveLoadSource.Notify(loadBegin);
		PersistenceHost::detail::MarkLoadDispatched();
		Check(g_stopAllCalls == 1, "dispatched keyed load reverts once on BeginLoad");

		RE::TESFormIDRemapEvent preResetRemap{};
		preResetRemap.oldFormID = 0x0010;
		preResetRemap.newFormID = 0x0020;
		g_remapSource.Notify(preResetRemap);

		g_gameResetSource.Notify(GameResetEvent{ .fullReset = false });
		Check(g_stopAllCalls == 1, "mid-load GameResetEvent does not double-revert while keyed load is dispatched");

		RE::TESFormIDRemapEvent postResetRemap{};
		postResetRemap.oldFormID = 0x0030;
		postResetRemap.newFormID = 0x0040;
		g_remapSource.Notify(postResetRemap);

		std::uint32_t resolved1 = 0;
		std::uint32_t resolved2 = 0;
		Check(PersistenceHost::detail::ResolveFormID(0x0010, resolved1) && resolved1 == 0x0020 &&
			  PersistenceHost::detail::ResolveFormID(0x0030, resolved2) && resolved2 == 0x0040,
			"mid-load GameResetEvent preserves load window and both pre- and post-reset FormID remaps");

		PersistenceHost::detail::FinishLoad("", true);
		Check(g_stopAllCalls == 1, "FinishLoad does not re-revert when dispatched load window remained open");

		g_gameResetSource.Notify(GameResetEvent{ .fullReset = true });
		Check(g_stopAllCalls == 2, "GameResetEvent reverts normally again once FinishLoad closes the dispatched load");
	}

	// 6. Exit save completion (quit to main menu / desktop) goes through RevertForWorldReset cleanly.
	{
		ResetTrace();
		RE::SaveLoadEvent exitBegin{};
		exitBegin.opType = RE::SaveLoadEvent::OpType::kExitSaveToMainMenu;
		exitBegin.status = RE::SaveLoadEvent::Status::kBegin;
		g_saveLoadSource.Notify(exitBegin);
		Check(g_saveBegins == 1 && g_relayClears == 1, "exit save begin opens save window and clears SceneEventRelay");

		RE::SaveLoadEvent exitDone{};
		exitDone.opType = RE::SaveLoadEvent::OpType::kExitSaveToMainMenu;
		exitDone.status = RE::SaveLoadEvent::Status::kSaveCompleted;
		g_saveLoadSource.Notify(exitDone);
		Check(g_stopAllCalls == 1 && g_saveEnds == 0,
			"exit save completion reverts world state directly without resuming mid-scene save state");
	}

	// 7. TESLoadGameEvent Papyrus binding fallback runs only when the GameVM bind hook is not installed.
	{
		ResetTrace();
		g_bindHookInstalled = true;
		g_loadGameSource.Notify(RE::TESLoadGameEvent{});
		Check(g_papyrusRegisterCalls == 0, "TESLoadGameEvent skips Papyrus fallback when GameVM bind hook is installed");

		g_bindHookInstalled = false;
		g_loadGameSource.Notify(RE::TESLoadGameEvent{});
		Check(g_papyrusRegisterCalls == 1, "TESLoadGameEvent falls back to Papyrus::RegisterFunctions when bind hook is unavailable");
	}

	// 8. TESFormRefCount packed 21-bit refcount arithmetic must match Starfield 1.16.244
	//    DecRefCount (ID 38742) and DecExternalRefCount (ID 38743), so repeated NiPointer
	//    lifetimes never underflow the upper counters and prevent PlayerCharacter teardown at Unity.
	{
		struct FakeForm
		{
			alignas(RE::TESFormRefCount) std::byte storage[sizeof(RE::TESFormRefCount)]{};
			bool destroyed{};

			RE::TESFormRefCount& Counter() noexcept
			{
				return *reinterpret_cast<RE::TESFormRefCount*>(storage);
			}
			const RE::TESFormRefCount& Counter() const noexcept
			{
				return *reinterpret_cast<const RE::TESFormRefCount*>(storage);
			}

			std::uint64_t IncRefCount() const { return Counter().IncRefCount(); }
			std::uint64_t IncExternalRefCount() const { return Counter().IncExternalRefCount(); }
			std::uint64_t QRefCount() const { return Counter().QRefCount(); }
			std::uint64_t QExternalRefCount() const { return Counter().QExternalRefCount(); }
			std::uint64_t QTotalRefCount() const { return Counter().QTotalRefCount(); }

			// Mirrors Starfield 1.16.244 TESForm::DecRefCount (0x140384600, ID 38742).
			std::uint64_t DecRefCount()
			{
				REX::TAtomicRef rc{ Counter().refCount };
				const auto afterStrong = rc.fetch_add(0xFFFFFFFFFFFFFFFFull) - 1ull;
				if ((afterStrong & 0x1FFFFFull) == 0) {
					rc.fetch_or(1ull << 42);
				}
				constexpr std::uint64_t kSubExtAndTotal = 0xFFFFF7FFFFE00000ull;
				const auto after = rc.fetch_add(kSubExtAndTotal) + kSubExtAndTotal;
				if (after == (1ull << 42)) {
					destroyed = true;
				}
				return after;
			}

			// Mirrors Starfield 1.16.244 TESForm::DecExternalRefCount (0x1403846F0, ID 38743).
			std::uint64_t DecExternalRefCount()
			{
				REX::TAtomicRef rc{ Counter().refCount };
				rc.fetch_add(0xFFFFFFFFFFE00000ull);
				constexpr std::uint64_t kSubTotal = 0xFFFFF80000000000ull;
				const auto after = rc.fetch_add(kSubTotal) + kSubTotal;
				if (after == (1ull << 42)) {
					destroyed = true;
				}
				return after;
			}
		};

		Check(RE::ID::TESForm::DecRefCount.id() == 38742, "TESForm::DecRefCount ID matches 1.16.244 (38742)");
		Check(RE::ID::TESForm::DecExternalRefCount.id() == 38743, "TESForm::DecExternalRefCount ID matches 1.16.244 (38743)");

		FakeForm player{};
		player.Counter().refCount = 0;
		player.IncRefCount();  // Engine singleton ref (CreatePlayer: +0x80000200001).
		Check(player.Counter().refCount == 0x0000080000200001ull,
			"IncRefCount increments strong, external, and total 21-bit counters");

		for (int i = 0; i < 100; ++i) {
			RE::NiPointer<FakeForm> a{ &player };
			RE::NiPointer<FakeForm> b = a;
			b.reset(&player);
			a = std::move(b);
			a.reset();
		}
		Check(!player.destroyed && player.Counter().refCount == 0x0000080000200001ull &&
			  player.QRefCount() == 1 && player.QExternalRefCount() == 1 && player.QTotalRefCount() == 1,
			"100 NiPointer lifetimes preserve exact packed TESFormRefCount without upper-counter underflow");

		// External refcount pair also balances cleanly.
		player.IncExternalRefCount();
		Check(player.QRefCount() == 1 && player.QExternalRefCount() == 2 && player.QTotalRefCount() == 2,
			"IncExternalRefCount increments external and total counters only");
		player.DecExternalRefCount();
		Check(!player.destroyed && player.Counter().refCount == 0x0000080000200001ull,
			"DecExternalRefCount balances IncExternalRefCount");

		// Final singleton DecRefCount (CreatePlayer at Unity) destroys the old form cleanly.
		player.DecRefCount();
		Check(player.destroyed && player.Counter().refCount == (1ull << 42),
			"final engine DecRefCount destroys old PlayerCharacter cleanly once all plugin NiPointers release");

		// NiPointer::reset attaches the new target before detaching the previous one.
		struct OwnedNode
		{
			int        refs{ 0 };
			OwnedNode* child{ nullptr };
			bool       childAlive{ true };
			void IncRefCount() { ++refs; }
			void DecRefCount()
			{
				if (--refs == 0 && child) {
					if (child->refs == 0) {
						childAlive = false;
					}
				}
			}
		};
		OwnedNode child{};
		OwnedNode parent{};
		parent.child = &child;
		RE::NiPointer<OwnedNode> ptr{ &parent };
		ptr.reset(&child);
		Check(parent.childAlive && child.refs == 1 && parent.refs == 0,
			"NiPointer::reset attaches replacement before detaching previous object");
		ptr.reset();
		Check(child.refs == 0, "NiPointer::reset releases replacement cleanly");
	}

	return Finish("WorldReset");
}
