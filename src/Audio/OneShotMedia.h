#pragma once

#include "Audio/WwiseBackend.h"

#include <functional>

namespace OSF::Audio::OneShotMedia
{
	// The service lock serializes posts and frame reclamation, including across world resets.
	// Only the Wwise callback runs independently.
	inline constexpr std::size_t kSlots = 64;
	inline constexpr std::size_t kMaxBytes = 128u << 20;

	std::uint32_t Post(Wwise::OwnedMedia& media, std::uint64_t channel, std::uint64_t gameObject);
	void Reap(const std::function<void(std::uint64_t channel, std::uint32_t playing)>& onEnd);
	void EndOfEvent(std::uint32_t type, void* info) noexcept;

#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
	struct Stats
	{
		std::size_t count{}, bytes{};
		std::uint64_t posted{}, reaped{};
	};
	Stats Inspect();
#endif
}
