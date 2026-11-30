#pragma once

#include "RE/N/NiPoint.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

namespace OSF::Animation
{
	// Bound to a single playback session. Each graph publishes only its own completed compose.
	struct ContactTracking
	{
		using Clock = std::chrono::steady_clock;
		struct Observation
		{
			RE::NiPoint3 world{}, applied{};
			float phase{};
			std::uint32_t actor{};
			bool midpoint{};
			Clock::time_point measured{};
			unsigned feet{};
			float footMaxError{};
		};
		std::mutex lock;
		std::uint32_t stage = UINT32_MAX;
		std::array<std::uint64_t, 2> bindings{};
		std::array<bool, 2> manual{};
		std::array<std::optional<Observation>, 2> samples{};
		std::optional<RE::NiPoint3> solution;
		Clock::time_point acquired{};
		bool reported = false;
	};

	struct ContactBones
	{
		std::uint64_t binding{};
		std::uint32_t stage = UINT32_MAX;
		std::array<std::uint16_t, 3> indices{};
	};
}
