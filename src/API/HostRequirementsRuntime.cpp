#include "API/HostRequirements.h"

#include "API/Health.h"
#include "API/OSFSettings.h"
#include "UI/HudMessage.h"
#include "Util/NativeMainThreadQueue.h"

namespace OSF::API::HostRequirements
{
	namespace
	{
		std::string g_pendingHUD;  // accessed only on the verified frame drain / tick

		Host ReadHost(const wchar_t* name)
		{
			const auto module = REX::W32::GetModuleHandleW(name);
			if (!module) return {};
			Host host{ .loaded = true };
			const auto* metadata = reinterpret_cast<const SFSE::PluginVersionData*>(
				REX::W32::GetProcAddress(module, "SFSEPlugin_Version"));
			if (metadata && metadata->dataVersion == SFSE::PluginVersionData::kVersion && metadata->pluginVersion)
				host.version = metadata->GetPluginVersion();
			return host;
		}
	}

	void Check()
	{
		std::optional<Host> ui;
		bool uiAPI = true;
		if (const auto browser = REX::W32::GetModuleHandleW(L"OSF Animation Browser.dll")) {
			ui = ReadHost(L"OSFUI.dll");
			// Older Browser builds lack the probe. The release check still applies to them.
			using Probe = bool (*)() noexcept;
			const auto probe = reinterpret_cast<Probe>(REX::W32::GetProcAddress(browser, "OSFBrowser_SupportsUIHost"));
			if (probe && ui->version && *ui->version >= kUIMinimum) uiAPI = probe();
		}
		auto notice = Evaluate(ReadHost(OSFSettings::API::kModuleName), ui, uiAPI);
		if (notice.hud.empty()) return;

		REX::WARN("[Config] {} {}", notice.hud, notice.detail);
		Health::Report("boot.host-requirements", "boot.host-requirements", Health::Severity::kWarning, notice.detail);
		Util::NativeMainThreadQueue::PostPersistent([message = std::move(notice.hud)] { g_pendingHUD = message; });
	}

	void Tick()
	{
		if (g_pendingHUD.empty()) return;
		auto* ui = RE::UI::GetSingleton();
		auto* main = RE::Main::GetSingleton();
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!ui || !ui->IsMenusVisible() || !main || main->isGameMenuPaused || !player || !player->parentCell ||
			ui->IsMenuOpen(RE::BSFixedString("MainMenu")) || ui->IsMenuOpen(RE::BSFixedString("LoadingMenu"))) return;
		if (!ui->IsMenuOpen(RE::BSFixedString("HUDMessagesMenu"))) return;

		if (UI::HudMessage::TryUnthrottledWarning(g_pendingHUD)) {
			REX::DEBUG("[UI] Sent the host update warning to the gameplay HUD");
			g_pendingHUD.clear();
		}
	}
}
