#pragma once
#include "API/BrowserCatalogReplies.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace OSF::Catalog
{
	struct Node;
}

namespace OSF::API::UIBridgeCatalog
{
	bool IsWheelEntryEligible(const Catalog::Node& a_def, std::int32_t a_stage);
	nlohmann::json BuildWheelData(std::string_view a_tagPrefix);
	struct WheelRequest { std::string view, prefix; };
	bool ReplyToWheelWhenReady(std::optional<WheelRequest>& pending,
		const std::function<void(const std::string&, const nlohmann::json&)>& send);
	BrowserCatalogReplies::Queue::Work PrepareCatalogReplies(std::uint64_t revision);
	nlohmann::json BuildFileReport();
	std::optional<std::string> BuildImportTextReport(std::string_view a_path);
}
