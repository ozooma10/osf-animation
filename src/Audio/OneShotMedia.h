#pragma once

#include "Audio/WwiseBackend.h"

#include <functional>

namespace OSF::Audio::OneShotMedia
{
	// The service lock serializes posts and frame reclamation, including across world resets.
	// Only the Wwise callback runs independently.
	inline constexpr std::size_t kSlots = 64;
	inline constexpr std::size_t kMaxBytes = 128u << 20;

	enum class State : std::int32_t { Cancelled = -2, Failed = -1, Unknown, Pending, Playing, Finished, Interrupted };
	struct Result {
		std::int32_t handle{};
		State state{};
		float seconds{ -1.0f };
	};
	// Pending requests live on their speaker until the service posts or retires them.
	void Record(Result result);
	Result Lookup(std::int32_t handle);
	std::uint32_t Post(Wwise::OwnedMedia& media, std::uint64_t channel, std::uint64_t gameObject, std::int32_t handle = 0);
	// Called under the service lock. Stop records intent, only EndOfEvent releases the bytes.
	bool Interrupt(std::int32_t handle);
	void InterruptEmitter(std::uint64_t gameObject);
	void Reap(const std::function<void(std::uint64_t channel, std::uint32_t playing, std::int32_t handle)>& onEnd);
	void Callback(std::uint32_t type, void* info) noexcept;

#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
	struct Stats
	{
		std::size_t count{}, bytes{};
		std::uint64_t posted{}, reaped{};
	};
	Stats Inspect();
#endif
}
