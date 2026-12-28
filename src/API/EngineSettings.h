#pragma once

#include <cstdint>

// Schema: dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.engine.json.
namespace OSF::Input { struct Grant; }

namespace OSF::API
{
	// Initialize once at kPostDataLoad after registries load; callbacks may run on SFSE workers.
	void InstallEngineSettings();
	bool UsesContextualSceneHotkeys();
	void SetSceneHotkeys(const Input::Grant& grant);
	// Optional Settings ABI 1.2. Zero means no permission was acquired.
	std::uint64_t AllowHotkeysForInputLayer(std::uint32_t layerID);
	void ReleaseHotkeyLayer(std::uint64_t token);
}
