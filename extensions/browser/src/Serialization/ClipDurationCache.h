#pragma once
#include "OSFCatalog.h"
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace OSF::Browser::ClipDurationCache
{
	// Browser-owned enrichment. The public catalog provides canonical keys; no private engine includes.
	std::optional<float> Lookup(std::string_view key);
	// Memory-only merge of newly decoded engine durations; safe during a scan.
	void RefreshDecoded();
	// Pin immutable metadata. One worker coalesces requests using the latest snapshot.
	void Scan(std::shared_ptr<const Catalog::Snapshot> snapshot, std::function<void()> onChanged);
}
