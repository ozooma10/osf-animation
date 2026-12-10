#include "API/HostRequirements.h"
#include "Check.h"

void RunHostRequirementsTests()
{
	using namespace OSF::API::HostRequirements;
	const Host missing{};
	const Host oldSettings{ true, REL::Version{ 1, 1, 2 } };
	const Host oldUI{ true, REL::Version{ 2, 0, 0 } };
	const Host settingsOK{ true, kSettingsMinimum };
	const Host uiOK{ true, kUIMinimum };

	for (auto settings : { missing, oldSettings, settingsOK }) {
		for (auto ui : { missing, oldUI, uiOK }) {
			for (bool browser : { false, true }) {
				const bool needsSettings = settings.version != settingsOK.version;
				const bool needsUI = browser && ui.version != uiOK.version;
				// Both older releases can expose usable base APIs.
				const auto result = Evaluate(settings, browser ? std::optional{ ui } : std::nullopt, true);
				CHECK(result.hud.contains("OSF Settings") == needsSettings);
				CHECK(result.hud.contains("OSF UI") == needsUI);
				CHECK(result.detail.contains("OSF Settings") == needsSettings);
				CHECK(result.detail.contains("OSF UI") == needsUI);
				CHECK(result.hud.contains("Restart Starfield") == (needsSettings || needsUI));
			}
		}
	}

	CHECK(Evaluate(oldSettings, oldUI, true).detail.contains("loaded 1.1.2"));
	CHECK(Evaluate(settingsOK, uiOK, false).detail.contains("UI API 2.0"));
	CHECK(Evaluate({ true, {} }, uiOK, true).detail.contains("no readable release version"));
	CHECK(Evaluate(settingsOK, Host{ true, {} }, true).hud.contains("reinstall OSF UI"));
	CHECK(Evaluate({ true, REL::Version{ 1, 10, 0 } }, Host{ true, REL::Version{ 3, 0, 0 } }, true).hud.empty());
}
