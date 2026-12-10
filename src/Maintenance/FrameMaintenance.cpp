#include "Maintenance/FrameMaintenance.h"

#include "API/HostRequirements.h"
#include "Animation/GraphManager.h"
#include "Audio/SoundService.h"
#include "Camera/CameraService.h"
#include "Profiling/Profile.h"
#include "Profiling/ProfilerHost.h"
#include "Scene/SceneRuntime.h"
#include "Serialization/SaveSafety.h"
#include "UI/FadeService.h"
#include "UI/Subtitle.h"
#include "Util/MonotonicClock.h"
#include "Util/OptionalRelocation.h"
#include "Util/NativeMainThreadQueue.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"
#ifdef OSF_ANIMATION_SMOKE
#include "Testing/AnimationSmoke.h"
#include "Testing/D3AudioProbe.h"
#endif

#include <array>
#include <optional>

namespace OSF::Maintenance
{
	namespace
	{
		// Verified Main::Update (99488) -> Main::UpdateSub (99406) call sites on 1.16.244:
		// +0x2D6 on Steam, +0x213 on PC Game Pass (no Steamworks prologue block).
		constexpr std::array<std::ptrdiff_t, 2> kMainUpdateCallOffsets{ 0x2D6, 0x213 };
		using FrameHook = REL::THook<void()>;
		std::optional<FrameHook>& FrameHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<FrameHook> hook;
			return hook;
		}

		std::optional<std::ptrdiff_t> ResolveMainUpdateCallOffset(const REL::ID a_mainLoop, const REL::ID a_target)
		{
			const auto base = Util::CodeAddress(a_mainLoop, std::ranges::max(kMainUpdateCallOffsets) + 5);
			const auto expectedTarget = Util::CodeAddress(a_target);
			if (!base || !expectedTarget) return std::nullopt;
			for (const auto offset : kMainUpdateCallOffsets) {
				const auto site = base + offset;
				if (*reinterpret_cast<const std::uint8_t*>(site) == 0xE8 &&
					REL::ASM::CALL5::TARGET(site) == expectedTarget) {
					return offset;
				}
			}
			return std::nullopt;
		}

		void FrameThunk() noexcept
		{
			(*FrameHookSlot())();
			// The profiler's frame boundary: OSF time between consecutive marks is one frame's cost.
			OSF_PROFILE_FRAME();
			{
				OSF_PROFILE_SCOPE("Frame.Maintenance");
#ifdef OSF_ANIMATION_SMOKE
				Testing::D3AudioProbe::FrameDrain();
#endif
				{
					OSF_PROFILE_SCOPE("Frame.Drain");
					// One frame-time step per frame; every deadline below reads the same value.
					Util::FrameTime::Get().Advance();
					Serialization::SaveSafety::Tick();
					// Pending scene preparation and smooth speed ramps advance once per frame, after
					// the queued commands and still on the drain provider callbacks require.
					Util::NativeMainThreadQueue::Drain([] {
						auto& rt = Scene::SceneRuntime::GetSingleton();
						rt.TickPreparation();
						rt.TickSpeedRamps();
					});
					API::HostRequirements::Tick();
					Audio::SoundService::GetSingleton().TickRoleEmitters();
				}
				// Playback time and pose stamping live in the AnimationManager/BGSModelNode::Update hooks.
				{
					OSF_PROFILE_SCOPE("Frame.Camera.Tick");
					Camera::CameraService::GetSingleton().Tick();
				}
				{
					OSF_PROFILE_SCOPE("Frame.Fade.Tick");
					UI::FadeService::GetSingleton().Tick();
				}
				{
					OSF_PROFILE_SCOPE("Frame.Subtitle.Tick");
					UI::Subtitle::Tick();
				}
				{
					OSF_PROFILE_SCOPE("Frame.GraphManager.MaintenanceTick");
					Animation::GraphManager::GetSingleton().MaintenanceTick();
				}
#ifdef OSF_ANIMATION_SMOKE
				Testing::AnimationSmoke::Tick();
#endif
			}
			OSF_PROFILE_HOST_POLL();
		}
	}

	bool InstallFrameMaintenance()
	{
		Util::NativeMainThreadQueue::SetFailureHandler([](const char* a_what) noexcept {
			try {
				REX::ERROR("[Anim] frame task failed and was skipped: {}", a_what ? a_what : "unknown exception");
			} catch (...) {}
		});
		const REL::ID mainLoop{ 99488 };
		const REL::ID mainUpdateTarget{ 99406 };
		const auto callOffset = ResolveMainUpdateCallOffset(mainLoop, mainUpdateTarget);
		if (!callOffset) {
			REX::ERROR("[Boot] Main-loop frame hook call site could not be verified inside 99488 (expected target 99406)");
			return false;
		}
		auto& hook = FrameHookSlot();
		hook.emplace("[Anim] Frame::MainUpdate", mainLoop, *callOffset, &FrameThunk);
		if (!hook->Init() || !hook->Enable()) {
			hook.reset();
			REX::ERROR("[Boot] Main-loop frame hook could not be installed at 99488+0x{:X}", *callOffset);
			return false;
		}
		REX::TRACE("[Boot] installed frame maintenance after Main update at 99488+0x{:X} (native target 99406)", *callOffset);
		return true;
	}
}
