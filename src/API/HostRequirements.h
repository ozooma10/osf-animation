#pragma once

#include "REL/Version.h"

#include <optional>
#include <string>

namespace OSF::API::HostRequirements
{
	inline constexpr REL::Version kSettingsMinimum{ 1, 3, 1 };
	inline constexpr REL::Version kUIMinimum{ 2, 1, 1 };

	struct Host
	{
		bool loaded{};
		std::optional<REL::Version> version;
	};

	struct Notice
	{
		std::string hud;
		std::string detail;
	};

	// A disengaged UI host means the optional Browser is absent.
	Notice Evaluate(Host settings, std::optional<Host> ui, bool uiAPI);
	void Check();
	void Tick();  // game thread
}
