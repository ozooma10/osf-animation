#pragma once

#include "RE/N/NiPoint.h"
#include <algorithm>
#include <cmath>
#include <optional>

namespace OSF::Scene
{
	struct ContactSegmentResult
	{
		RE::NiPoint3 target{};
		float sourceDepth{}, liveDepth{}, lateral{}, segmentMiss{}, weight{};
	};

	// Source positions are in authored anchor coordinates. Live positions are simultaneous
	// world observations; convert only the direction of their segment into anchor axes.
	inline std::optional<ContactSegmentResult> ContactSegmentTarget(const RE::NiPoint3& sourceReference,
		const RE::NiPoint3& sourceBase, const RE::NiPoint3& sourceTip, const RE::NiPoint3& liveReference,
		const RE::NiPoint3& liveBase, const RE::NiPoint3& liveTip, float heading)
	{
		const auto unit = [](const RE::NiPoint3& span, float& length) -> std::optional<RE::NiPoint3> {
			length = span.Length();
			if (!std::isfinite(length) || length <= 0.00001f) return {};
			return span * (1.0f / length);
		};
		const auto dot = [](const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x*b.x + a.y*b.y + a.z*b.z; };
		float sourceLength{}, liveLength{};
		const auto sourceAxis = unit(sourceTip - sourceBase, sourceLength);
		const auto liveAxis = unit(liveTip - liveBase, liveLength);
		if (!sourceAxis || !liveAxis || !std::isfinite(heading)) return {};
		const auto original = sourceTip - sourceReference;
		const auto live = liveTip - liveReference;
		ContactSegmentResult result;
		result.sourceDepth = dot(original, *sourceAxis);
		result.liveDepth = dot(live, *liveAxis);
		result.lateral = (live - *liveAxis * result.liveDepth).Length();
		result.segmentMiss = (live - *liveAxis * std::clamp(result.liveDepth, 0.0f, liveLength)).Length();
		if (!std::isfinite(result.sourceDepth) || !std::isfinite(result.liveDepth) ||
			!std::isfinite(result.lateral) || !std::isfinite(result.segmentMiss)) return {};
		const float sharedLength = std::min(sourceLength, liveLength);
		const float ramp = std::min(0.005f, 0.1f * sharedLength);
		const float t = std::clamp(std::min(result.sourceDepth, sharedLength - result.sourceDepth) / ramp, 0.0f, 1.0f);
		result.weight = t*t*(3.0f-2.0f*t);
		const float c = std::cos(heading), s = std::sin(heading);
		const RE::NiPoint3 axis{liveAxis->x*c - liveAxis->y*s, liveAxis->x*s + liveAxis->y*c, liveAxis->z};
		result.target = original + (axis * result.sourceDepth - original) * result.weight;
		return result;
	}
}
