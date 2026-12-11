#include "Equipment/GearRegistry.h"
#include "Scene/AlignmentStore.h"
#include "Scene/FacePerformance.h"
#include "Audio/WwiseBackend.h"
#include "Testing/D3OutputBuffers.h"
#include "API/Health.h"
#include "API/HostRequirements.h"
#include "API/MinimumVersion.h"
#include "API/SceneAPIControl.h"
#include "API/ActorStateAPI.h"
#include "API/EngineSettings.h"
#include "Animation/GraphManager.h"
#include "Camera/CameraService.h"
#include "Input/InputService.h"
#include "Maintenance/FrameMaintenance.h"
#include "Papyrus/OSFScript.h"
#include "Profiling/Profile.h"
#include "Profiling/ProfilerHost.h"
#include "Registry/RequirementRegistry.h"
#include "Registry/ContentRegistry.h"
#include "Registry/SoundRegistry.h"
#include "Scene/SceneRuntime.h"
#include "Serialization/PersistenceHost.h"
#include "Serialization/SaveSafety.h"
#include "Util/Actor3D.h"
#include "Util/CrashHandler.h"
#include <REX/W32/KERNEL32.h>
#include <nlohmann/json.hpp>

namespace
{
	// Last game version whose raw offsets were hand-checked.
	constexpr REL::Version kVerifiedGameVersion{ 1, 16, 244, 0 };
	// Persistence gateways/branches use 101 bytes; main-loop, requested-save, and GameVM bind call hooks add up to 42.
	constexpr std::size_t kTrampolineBytes = 192;
	bool g_verifiedGameVersion{ false };

	void MessageCallback(SFSE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case SFSE::MessagingInterface::kPostDataLoad: {
			OSF_PROFILE_SCOPE("Boot.PostDataLoad");
			// Before the loaders, which are the first health producers; also flushes load-time reports.
			OSF::API::Health::Connect();
			{
				OSF_PROFILE_SCOPE("Boot.RequirementRegistry");
				OSF::Registry::RequirementRegistry::LoadAll();
			}
			OSF::API::MinimumVersion::EnablePrompts();
			{
				OSF_PROFILE_SCOPE("Boot.ContentRegistry");
				OSF::Registry::ContentRegistry::GetSingleton().LoadAll();
			}
			{
				OSF_PROFILE_SCOPE("Boot.SoundRegistry");
				OSF::Registry::SoundRegistry::GetSingleton().LoadAll();
			}
			OSF::API::Health::ReportRegistryLoad();
			{
				OSF_PROFILE_SCOPE("Boot.Gear");
				OSF::Equipment::Gear::LoadAll();
			}
			{
				OSF_PROFILE_SCOPE("Boot.Alignment");
				OSF::Scene::Alignment::Load();
			}
			OSF::Scene::SceneRuntime::GetSingleton().RegisterWithGraphManager();
			{
				OSF_PROFILE_SCOPE("Boot.Papyrus");
				if (!OSF::Papyrus::RegisterFunctionsIfNeeded()) {
					REX::ERROR("[Boot] GameVM not available at kPostDataLoad, papyrus natives not registered");
				}
			}
			OSF::API::MarkReady();
			// After the registries so initial settings apply to loaded services.
			{
				OSF_PROFILE_SCOPE("Boot.EngineSettings");
				OSF::API::InstallEngineSettings();
			}
			OSF::Serialization::SaveSafety::RegisterLoadEventSinks(g_verifiedGameVersion);

			REX::INFO("[Feature] Main Animation Playback Hooks {}", OSF::Animation::GraphManager::GetSingleton().HooksInstalled() ? "INSTALLED" : "UNAVAILABLE");
			REX::INFO("[Feature] Main-Loop Frame Hook INSTALLED");
			REX::INFO("[Feature] Papyrus Reset Hook {}", OSF::Papyrus::BindHookInstalled() ? "INSTALLED" : "UNAVAILABLE");
			REX::INFO("[Feature] Raw-layout Camera Controls {}",
				OSF::Camera::CameraService::GetSingleton().RawLayoutSupport() ? "AVAILABLE" : "UNAVAILABLE");
			REX::INFO("[Feature] First-Person Scene Graph {}",
				OSF::Util::FirstPersonSceneGraphAvailable() ? "AVAILABLE" : "UNAVAILABLE");
			REX::INFO("[Feature] Scene Props AVAILABLE");
			break;
		}
		case SFSE::MessagingInterface::kPostPostDataLoad:
			OSF::API::HostRequirements::Check();
			REX::INFO("[Feature] Input Hook {}", OSF::Input::InputService::GetSingleton().Install() ? "INSTALLED" : "UNAVAILABLE");
			OSF::Camera::CameraService::GetSingleton().InstallHooks();
			OSF::Animation::GraphManager::GetSingleton().RegisterConsolePauseSink();
			break;
		default:
			break;
		}
	}
}

SFSE_PLUGIN_PRELOAD(const SFSE::PreLoadInterface* a_sfse)
{
	OSF::Util::CrashHandler::Install();

	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = kTrampolineBytes });

#ifdef OSF_ANIMATION_SMOKE
	OSF::Testing::D3OutputBuffers::Install(a_sfse->RuntimeVersion());
#endif

	return true;
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = kTrampolineBytes });

	const auto runtime = a_sfse->RuntimeVersion();
	const bool verifiedGameVersion = runtime == kVerifiedGameVersion;
	g_verifiedGameVersion = verifiedGameVersion;
	OSF::Scene::FacePerformance::Initialize(verifiedGameVersion);
	OSF::API::ActorStateAPI::InitializeVisibility(verifiedGameVersion);
	OSF::Audio::Wwise::InitializeRoleEmitters(runtime);
	OSF::Util::InitializeSceneGraphSupport(verifiedGameVersion);
	OSF::Camera::CameraService::GetSingleton().SetRawLayoutSupport(verifiedGameVersion);
	REX::INFO("[Boot] {} v{} loading — supported game version {}, running on {}",
		SFSE::GetPluginName(), SFSE::GetPluginVersion().string(),
		kVerifiedGameVersion.string(), runtime.string());
	OSF_PROFILE_HOST_INIT(runtime.string());
	if (runtime != kVerifiedGameVersion) {
		REX::WARN("[Boot] Unsupported game version: OSF Animation was last tested against Starfield version {} only, but this is {}. "
			"Not all features may be available",
			kVerifiedGameVersion.string(), runtime.string(), kVerifiedGameVersion.string());
		// Buffered until Health::Connect at kPostDataLoad.
		const nlohmann::json context{
			{ "tested", kVerifiedGameVersion.string() },
			{ "running", runtime.string() },
		};
		OSF::API::Health::Report("boot.game-version", "boot.untested-game-version",
			OSF::API::Health::Severity::kWarning, runtime.string(), &context);
	}

	if (!OSF::Maintenance::InstallFrameMaintenance()) {
		return false;
	}
	OSF::Papyrus::InstallBindHook();
	OSF::Animation::GraphManager::GetSingleton().InstallHooks();
	OSF::Serialization::PersistenceHost::Initialize();
	SFSE::GetMessagingInterface()->RegisterListener(MessageCallback);

	return true;
}
