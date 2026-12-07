#include "API/EngineSettings.h"
#include "API/OSFSettings.h"
#include "Camera/CameraService.h"
#include "Input/PlaybackSpeedStep.h"
#include "Input/SceneKeymap.h"
#include "Input/InputService.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string_view>
#include <vector>

namespace OSF::API
{
	namespace
	{
		using OSFSettings::API::Status;
		constexpr const char* kModId = "osf.animation.engine";
		OSFSettings::API::Client g_settings;
		OSFSettings::API::Subscription g_subscription{};
		std::mutex g_refreshMutex;
		Camera::OrbitUserSettings g_cameraSettings{};
		using SetContextEnabled = Status (*)(const char*, const char*, bool) noexcept;
		std::atomic<SetContextEnabled> g_contextEnabled{nullptr};
		std::vector<Input::KeyDefinition> g_contextKeys;

		void SetLogLevel(std::string_view a_level)
		{
			spdlog::level::level_enum lvl = spdlog::level::info;
			if (a_level == "trace") {
				lvl = spdlog::level::trace;
			} else if (a_level == "debug") {
				lvl = spdlog::level::debug;
			} else if (a_level == "info") {
				lvl = spdlog::level::info;
			} else if (a_level == "warn") {
				lvl = spdlog::level::warn;
			} else if (a_level == "error") {
				lvl = spdlog::level::err;
			} else {
				REX::ERROR("[Config] logLevel '{}' unrecognized — keeping current", a_level);
				return;
			}
			if (const auto logger = spdlog::default_logger()) {
				logger->set_level(lvl);
				logger->flush_on(lvl);
			}
			REX::DEBUG("[Config] log level set to '{}'", a_level);
		}

		void RefreshSettings(std::string_view a_key)
		{
			// Initial reads and SFSE worker callbacks may overlap. Read after subscribing.
			std::lock_guard lock(g_refreshMutex);
			const bool everyKey = a_key.empty();
			if (everyKey || a_key == "playback.speedStep") {
				std::string option;
				if (g_settings.GetEnum(kModId, "playback.speedStep", option) == Status::Ok &&
					!Input::g_playbackSpeedStep.Set(option)) {
					REX::ERROR("[Config] Invalid playback speed step '{}'", option);
				}
			}
			if (everyKey || a_key == "logLevel") {
				std::string level;
				if (g_settings.GetEnum(kModId, "logLevel", level) == Status::Ok) SetLogLevel(level);
			}
			bool cameraChanged = false;
			if (everyKey || a_key == "camera.orbitSensitivity") {
				double value = g_cameraSettings.sensitivity;
				if (g_settings.GetFloat(kModId, "camera.orbitSensitivity", &value) == Status::Ok) {
					g_cameraSettings.sensitivity = static_cast<float>(value);
					cameraChanged = true;
				}
			}
			if (everyKey || a_key == "camera.orbitSmoothing") {
				std::string option;
				if (g_settings.GetEnum(kModId, "camera.orbitSmoothing", option) == Status::Ok) {
					if (option == "snappy") {
						g_cameraSettings.smoothing = Camera::OrbitSmoothingPreset::kSnappy;
					} else if (option == "silky") {
						g_cameraSettings.smoothing = Camera::OrbitSmoothingPreset::kSilky;
					} else if (option == "cinematic") {
						g_cameraSettings.smoothing = Camera::OrbitSmoothingPreset::kCinematic;
					} else {
						REX::ERROR("[Config] Invalid camera.orbitSmoothing '{}' — keeping current", option);
					}
					cameraChanged = true;
				}
			}
			if (everyKey || a_key == "camera.defaultDistance") {
				double value = g_cameraSettings.defaultDistance;
				if (g_settings.GetFloat(kModId, "camera.defaultDistance", &value) == Status::Ok) {
					g_cameraSettings.defaultDistance = static_cast<float>(value);
					cameraChanged = true;
				}
			}
			if (everyKey || a_key == "camera.wallCollision") {
				bool value = g_cameraSettings.wallCollision;
				if (g_settings.GetBool(kModId, "camera.wallCollision", &value) == Status::Ok) {
					g_cameraSettings.wallCollision = value;
					cameraChanged = true;
				}
			}
			if (everyKey || a_key == "camera.seamlessExit") {
				bool value = g_cameraSettings.seamlessExit;
				if (g_settings.GetBool(kModId, "camera.seamlessExit", &value) == Status::Ok) {
					g_cameraSettings.seamlessExit = value;
					cameraChanged = true;
				}
			}
			if (everyKey || a_key == "camera.invertY") {
				std::string option;
				if (g_settings.GetEnum(kModId, "camera.invertY", option) == Status::Ok) {
					if (option == "normal") {
						g_cameraSettings.invertY = Camera::OrbitInvertYMode::kNormal;
					} else if (option == "inverted") {
						g_cameraSettings.invertY = Camera::OrbitInvertYMode::kInverted;
					} else if (option == "game") {
						g_cameraSettings.invertY = Camera::OrbitInvertYMode::kGameDefault;
					} else {
						REX::ERROR("[Config] Invalid camera.invertY '{}' — keeping current", option);
					}
					cameraChanged = true;
				}
			}
			if (cameraChanged) {
				Camera::CameraService::GetSingleton().ApplySettings(g_cameraSettings);
			}
			for (std::size_t i = 0; i < Input::kSceneKeys.size(); ++i) {
				const auto& key = Input::kSceneKeys[i];
				if (!everyKey && a_key != key.setting) continue;
				std::uint32_t value = key.key;
				if (g_settings.GetKey(kModId, key.setting, &value) == Status::Ok)
					Input::g_sceneKeymap.Set(i, value);
			}
		}

		void OnSetting(const char*, const char* a_key, void*) noexcept
		{
			try { RefreshSettings(a_key ? a_key : ""); }
			catch (...) { REX::ERROR("[Config] Could not refresh OSF Settings values"); }
		}

		void OnTestAnimation(OSFSettings::API::Invocation invocation, const char*, const char*, void*) noexcept
		{
			try {
				auto* ui = RE::UI::GetSingleton();
				if (!ui || ui->IsMenuOpen("MainMenu") || ui->IsMenuOpen("LoadingMenu")) {
					g_settings.CompleteAction(invocation, false, "Load a save before testing animation.");
					return;
				}
				auto* game = RE::GameVM::GetSingleton();
				auto* vm = game ? game->GetVM() : nullptr;
				if (vm && vm->DispatchStaticCall("OSF", "TestAnimationFromSettings",
					[token = std::to_string(invocation)](RE::BSScrapArray<RE::BSScript::Variable>& args) {
						args.resize(1);
						RE::BSScript::PackVariable(args[0], RE::BSFixedString(token));
						return true;
					}, RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor>{}, 0)) return;
			} catch (...) {}
			REX::ERROR("[Config] Could not dispatch the animation test to Papyrus");
			g_settings.CompleteAction(invocation, false, "Could not start the test. Check that OSF.pex is installed and up to date.");
		}

	}

	bool UsesContextualSceneHotkeys() { return g_contextEnabled.load() != nullptr; }

	void SetSceneHotkeys(const Input::Grant& grant)
	{
		if (const auto set = g_contextEnabled.load()) {
			for (const auto& key : g_contextKeys)
				set(kModId, key.ActionId(), Input::CanUse(grant, key.verb));
		}
	}

	void InstallEngineSettings()
	{
		if (!g_settings.Init()) {
			REX::WARN("[Config] OSF Settings unavailable; engine settings use defaults");
			return;
		}
		const auto status = g_settings.Subscribe(kModId, &OnSetting, nullptr, &g_subscription);
		if (status != Status::Ok) {
			REX::ERROR("[Config] OSF Settings subscription failed (status {}); check osf.animation.engine.json", static_cast<unsigned>(status));
			return;
		}
		const auto actionStatus = g_settings.RegisterAction(kModId, "testAnimation", OnTestAnimation, nullptr);
		if (actionStatus != Status::Ok) {
			REX::ERROR("[Config] Test Animation registration failed (status {}); check osf.animation.engine.json", static_cast<unsigned>(actionStatus));
		}
		// Probe the optional extension separately from the released Settings 1.0 ABI.
		const auto module = REX::W32::GetModuleHandleW(OSFSettings::API::kModuleName);
		const auto set = reinterpret_cast<SetContextEnabled>(REX::W32::GetProcAddress(module, "OSFSettings_SetContextHotkeyEnabledV1"));
		if (set) {
			// Keep legacy dispatch until the host recognizes the whole schema. Partial registrations stay inactive.
			std::vector<Input::KeyDefinition> actions;
			const auto declared = std::ranges::all_of(Input::kSceneKeys, [&](const auto& key) {
				const auto result = set(kModId, key.ActionId(), false);
				if (result == Status::Ok) actions.push_back(key);
				return result == Status::Ok || (key.legacyAlternate && result == Status::UnknownHotkey);
			});
			if (declared && std::ranges::all_of(actions, [&](const auto& key) {
				return g_settings.RegisterHotkey(kModId, key.ActionId(), Input::InputService::OnSceneHotkey, nullptr) == Status::Ok;
			})) {
				g_contextKeys = std::move(actions);
				g_contextEnabled.store(set);
			} else {
				REX::WARN("[Config] Contextual scene hotkeys unavailable; using legacy scene input");
			}
		}
		OnSetting(nullptr, nullptr, nullptr);
		REX::INFO("[Feature] OSF Settings connected");
	}
}
