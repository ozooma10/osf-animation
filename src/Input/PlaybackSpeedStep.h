#pragma once

#include <algorithm>
#include <atomic>
#include <string_view>

namespace OSF::Input
{
	class PlaybackSpeedStep
	{
	public:
		bool Set(std::string_view a_option)
		{
			float step;
			if (a_option == "0.05") step = 0.05f;
			else if (a_option == "0.10") step = 0.10f;
			else if (a_option == "0.25") step = kDefault;
			else return false;
			_step.store(step, std::memory_order_relaxed);
			return true;
		}

		float Increase(float a_speed) const
		{
			return std::clamp(a_speed + _step.load(std::memory_order_relaxed), kMin, kMax);
		}

		float Decrease(float a_speed) const
		{
			return std::max(a_speed - _step.load(std::memory_order_relaxed), kMin);
		}

	private:
		static constexpr float kDefault = 0.25f;
		static constexpr float kMin = 0.1f;
		static constexpr float kMax = 5.0f;
		std::atomic<float> _step{ kDefault };
	};

	inline PlaybackSpeedStep g_playbackSpeedStep;
}
