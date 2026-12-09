#pragma once

#include "Animation/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace OSF::Scene
{
	struct WorldAnchor
	{
		bool set = false;
		RE::NiPoint3 pos{};
		float heading = 0.0f;
	};

	using ActorBaseline = std::vector<std::pair<RE::Actor*, std::pair<RE::NiPoint3, float>>>;

	inline WorldAnchor ComposeSceneAnchor(const WorldAnchor& base, const Animation::ParticipantPlacement& offset)
	{
		return { base.set, Animation::PlacementToWorld(base.pos, base.heading, offset), base.heading + offset.heading };
	}

	struct SceneSpeed
	{
		float value = 1.0f;
		float prePause = 0.0f;
		bool Set(float a_speed)
		{
			if (!std::isfinite(a_speed)) return false;
			if (a_speed <= 0.0f && value > 0.0f) prePause = value;
			value = std::clamp(a_speed, 0.0f, 100.0f);
			return true;
		}
		float ToggleValue() const { return value > 0.0f ? 0.0f : (prePause > 0.0f ? prePause : 1.0f); }
		void Apply(Animation::PlaybackPlan& a_plan) const { a_plan.speed = value; }
	};

	// Frame-clocked linear speed ramp; zero allocations per frame and hitch-bounded via Util::FrameTime.
	struct SceneSpeedRamp
	{
		bool          active = false;
		float         from = 1.0f;
		float         to = 1.0f;
		std::uint64_t startMs = 0;
		std::uint64_t durationMs = 0;

		void Cancel() noexcept { active = false; }

		bool Start(float a_current, float a_target, std::uint64_t a_nowMs, float a_durationSec) noexcept
		{
			if (!std::isfinite(a_current) || !std::isfinite(a_target) || a_target < 0.0f ||
				!std::isfinite(a_durationSec) || a_durationSec < 0.0f) {
				return false;
			}
			const float clampedFrom = std::clamp(a_current, 0.0f, 100.0f);
			const float clampedTo = std::clamp(a_target, 0.0f, 100.0f);
			const double rawMs = static_cast<double>(a_durationSec) * 1000.0;
			const auto durMs = rawMs >= static_cast<double>(std::numeric_limits<std::uint64_t>::max())
				? std::numeric_limits<std::uint64_t>::max()
				: static_cast<std::uint64_t>(std::llround(rawMs));
			from = clampedFrom;
			to = clampedTo;
			startMs = a_nowMs;
			durationMs = durMs;
			active = durMs > 0 && clampedFrom != clampedTo;
			return true;
		}

		struct Step
		{
			float speed = 1.0f;
			bool  finished = true;
		};

		Step Advance(std::uint64_t a_nowMs) noexcept
		{
			if (!active) {
				return { to, true };
			}
			if (a_nowMs <= startMs) {
				return { from, false };
			}
			const std::uint64_t elapsed = a_nowMs - startMs;
			if (elapsed >= durationMs || durationMs == 0) {
				active = false;
				return { to, true };
			}
			const float t = static_cast<float>(static_cast<double>(elapsed) / static_cast<double>(durationMs));
			return { from + (to - from) * t, false };
		}
	};

	// One-shot dynamic destination taken instead of ending the scene on the next terminal completion
	// (authored "$end" auto-edge or finite node with no matching auto-edge). Non-terminal authored
	// edges continue normally first; interrupts, single-stage emotes, and explicit clears drop it.
	template <class Target>
	struct PendingFollowUp
	{
		std::optional<Target> target;

		void Set(Target a_target) { target = std::move(a_target); }
		void Clear() noexcept { target.reset(); }
		[[nodiscard]] bool Active() const noexcept { return target.has_value(); }

		[[nodiscard]] std::optional<Target> ConsumeOnCompletion(
			bool a_wouldEnd, bool a_interrupted, bool a_singleStage)
		{
			if (a_interrupted) {
				target.reset();
				return std::nullopt;
			}
			if (!a_wouldEnd || a_singleStage || !target) {
				return std::nullopt;
			}
			auto out = std::move(target);
			target.reset();
			return out;
		}
	};

	// Identity, rather than role position, owns the original transform across role swaps.
	inline void ApplyScenePlacement(Animation::PlaybackPlan& a_plan, const WorldAnchor& a_explicit,
		const WorldAnchor& a_frozen, const ActorBaseline& a_baseline, const std::vector<RE::Actor*>& a_cast)
	{
		const auto& anchor = a_explicit.set ? a_explicit : a_frozen;
		a_plan.anchorResolved = anchor.set;
		a_plan.restoreTransformsOnEnd = a_explicit.set;
		if (anchor.set) {
			a_plan.anchorPos = anchor.pos;
			a_plan.anchorHeading = anchor.heading;
		}
		a_plan.baselineTransforms.clear();
		for (auto* actor : a_cast) {
			const auto it = std::ranges::find(a_baseline, actor, &ActorBaseline::value_type::first);
			if (it == a_baseline.end()) {
				a_plan.baselineTransforms.clear();
				return;
			}
			a_plan.baselineTransforms.push_back(it->second);
		}
	}
}
