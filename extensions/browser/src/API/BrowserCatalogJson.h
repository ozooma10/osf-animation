#pragma once
#include "OSFCatalog.h"
#include <memory>
#include <string_view>

namespace OSF::API::BrowserCatalogJson
{
	// Caller-owned schema-1 catalog metadata, or null on failure. No borrowed strings survive parsing.
	std::unique_ptr<Catalog::Snapshot> Parse(std::string_view text) noexcept;
	std::unique_ptr<Catalog::ClipSourceSnapshot> ParseClipSources(std::string_view text) noexcept;
	// Engine TextCallback adapter; context is a unique_ptr<Catalog::Snapshot>.
	void Read(const char* text, void* context) noexcept;
}
