#include "API/HostRequirements.h"

#include <format>

namespace OSF::API::HostRequirements
{
	namespace
	{
		std::string VersionText(const REL::Version& version)
		{
			return std::format("{}.{}.{}", version.major(), version.minor(), version.patch());
		}

		void CheckHost(Notice& notice, const char* name, Host host, REL::Version minimum,
			const char* problem = nullptr)
		{
			const auto target = std::format("{} {}+", name, VersionText(minimum));
			std::string instruction;
			std::string detail;
			if (!host.loaded) {
				instruction = "install or enable " + target;
				detail = "DLL did not load";
			} else if (!host.version) {
				instruction = "reinstall " + target;
				detail = "loaded DLL has no readable release version";
			} else if (*host.version < minimum) {
				instruction = "update " + target;
				detail = "loaded " + VersionText(*host.version);
			} else if (problem) {
				instruction = "repair or update " + target;
				detail = "loaded " + VersionText(*host.version) + ", " + problem;
			} else {
				return;
			}
			notice.hud += (notice.hud.empty() ? "OSF Animation: " : " and ") + instruction;
			notice.detail += std::format("{}{} (requires {} or newer): {}.", notice.detail.empty() ? "" : "\n", name, VersionText(minimum), detail);
		}
	}

	Notice Evaluate(Host settings, std::optional<Host> ui, bool uiAPI)
	{
		Notice notice;
		CheckHost(notice, "OSF Settings", settings, kSettingsMinimum);
		if (ui) CheckHost(notice, "OSF UI", *ui, kUIMinimum, uiAPI ? nullptr : "Browser could not acquire UI API 2.0");
		if (!notice.hud.empty()) notice.hud += ". Restart Starfield.";
		return notice;
	}
}
