#pragma once

#include <cstdint>
#include <functional>

namespace OSF::Content
{
	// Game thread only.
	std::int32_t ReloadAll();
	// Game-thread admission. Each accepted callback runs on a subsequent frame
	// after publication and notification, or receives -1 on failure/cancellation.
	bool RequestReload(std::function<void(std::int32_t)> completion);
	// Any thread at world replacement. Never waits for the worker or the frame.
	void ResetReloadWorld();
	std::uint64_t ReloadWorld();
}

namespace OSF::Packs
{
	inline std::int32_t ReloadAll() { return Content::ReloadAll(); }
}
