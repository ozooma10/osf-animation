#include "API/EngineSettings.h"
#include "API/OSFSettings.h"
#include "Camera/CameraService.h"
#include "Input/SceneKeymap.h"
#include "Input/InputService.h"

#include <spdlog/spdlog.h>
#include <atomic>
#include <mutex>
#include <string_view>

// The pinned release SDK ends at 1.1. Use the two appended slots only after
// negotiation. Switch to Client's helpers when the 1.2 SDK is tagged.
namespace OSFSettings::API
{
	inline constexpr std::uint32_t kHotkeyLayersVersion = 0x00010002u;
	using HotkeyLayer = std::uint64_t;
	struct ISettings12 : ISettings
	{
		virtual Status AllowHotkeysForInputLayer(std::uint32_t layerID, HotkeyLayer* out) noexcept = 0;
		virtual Status ReleaseHotkeyLayer(HotkeyLayer token) noexcept = 0;

	protected:
		~ISettings12() = default;
	};
}

namespace OSF::API
{
	namespace
	{
		using OSFSettings::API::Status;
		constexpr const char* kModId = "osf.animation.engine";
		OSFSettings::API::Client g_settings;
		OSFSettings::API::ISettings12* g_hotkeyLayers{};
		OSFSettings::API::Subscription g_subscription{};
		std::mutex g_refreshMutex;
		Camera::OrbitUserSettings g_cameraSettings{};
		std::atomic_bool g_contextualSceneHotkeys{ false };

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

		// All or nothing: after any failure every scene key stays on the engine input path.
		Status ConnectSceneHotkeys()
		{
			// Ending an idle context changes nothing, so this only checks that the host knows each action.
			for (const auto& key : Input::kSceneKeys) {
				if (key.alternate) continue;
				if (const auto status = g_settings.SetContextHotkeyEnabled(kModId, key.ActionId(), false); status != Status::Ok) return status;
			}
			for (const auto& key : Input::kSceneKeys) {
				if (key.alternate) continue;
				if (const auto status = g_settings.RegisterHotkey(kModId, key.ActionId(), Input::InputService::OnSceneHotkey, nullptr); status != Status::Ok) return status;
			}
			g_contextualSceneHotkeys.store(true);
			return Status::Ok;
		}
	}

	bool UsesContextualSceneHotkeys() { return g_contextualSceneHotkeys.load(); }

	std::uint64_t AllowHotkeysForInputLayer(std::uint32_t layerID)
	{
		if (!g_hotkeyLayers) return 0;
		OSFSettings::API::HotkeyLayer token{};
		const auto status = g_hotkeyLayers->AllowHotkeysForInputLayer(layerID, &token);
		if (status != Status::Ok) {
			REX::WARN("[Input] OSF Settings rejected hotkeys for input layer {} (status {})",
				layerID, static_cast<unsigned>(status));
			return 0;
		}
		return token;
	}

	void ReleaseHotkeyLayer(std::uint64_t token)
	{
		// Settings may already have expired this token on world replacement.
		if (token && g_hotkeyLayers) g_hotkeyLayers->ReleaseHotkeyLayer(token);
	}

	void SetSceneHotkeys(const Input::Grant& grant)
	{
		if (!UsesContextualSceneHotkeys()) return;
		auto failure = Status::Ok;
		for (const auto& key : Input::kSceneKeys) {
			if (key.alternate) continue;
			const auto status = g_settings.SetContextHotkeyEnabled(kModId, key.ActionId(), Input::CanUse(grant, key.verb));
			if (status != Status::Ok) failure = status;
		}
		if (failure != Status::Ok) {
			REX::WARN("[Input] OSF Settings rejected a scene hotkey update for scene {:#010x} (status {})",
				grant.handle, static_cast<unsigned>(failure));
		}
	}

	void InstallEngineSettings()
	{
		if (!g_settings.Init()) {
			REX::WARN("[Config] OSF Settings unavailable; engine settings use defaults");
			return;
		}
		if (g_settings.Has(OSFSettings::API::kHotkeyLayersVersion)) {
			g_hotkeyLayers = static_cast<OSFSettings::API::ISettings12*>(g_settings.Raw());
		} else {
			REX::DEBUG("[Input] OSF Settings predates input layer registration. Regular hotkeys follow vanilla movement restrictions");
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
		const auto hotkeyStatus = ConnectSceneHotkeys();
		if (hotkeyStatus == Status::Ok) {
			REX::INFO("[Feature] Contextual Scene Hotkeys CONNECTED");
		} else {
			REX::WARN("[Config] Contextual scene hotkeys unavailable (status {}); scene keys use the engine input path",
				static_cast<unsigned>(hotkeyStatus));
		}
		OnSetting(nullptr, nullptr, nullptr);
		REX::INFO("[Feature] OSF Settings connected");
	}
}
