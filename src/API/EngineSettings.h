#pragma once

// Schema: dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.engine.json.
namespace OSF::Input { struct Grant; }

namespace OSF::API
{
	// Initialize once at kPostDataLoad after registries load; callbacks may run on SFSE workers.
	void InstallEngineSettings();
	bool UsesContextualSceneHotkeys();
	void SetSceneHotkeys(const Input::Grant& grant);
}
