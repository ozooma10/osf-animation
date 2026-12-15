#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <optional>
#include <vector>
#include "RE/N/NiPoint.h"

namespace OSF::Animation
{
	struct ContactMarker
	{
		std::size_t role = 0;
		std::string bone;
		RE::NiPoint3 offset{};  // bone-local fallback when the optional midpoint cannot be resolved
		std::array<std::string, 2> midpointBones{};
		std::string landmark;  // named source marker requests a body-qualified live point at publication
	};

	inline constexpr std::size_t kMaxHandContacts = 2, kMaxHandDigits = 5, kMaxDigitProbes = 16;

	// A thumb or finger that closes onto the worn surface once the hand is seated.
	struct HandDigitSpec
	{
		std::array<std::string, 3> chain;   // knuckle to tip
		std::array<float, 3>       curl{};  // flexion in radians at full closure
		std::vector<RE::NiPoint3>  probes;  // wrist-local skin points in the authored hand pose
	};

	// All offsets and directions are in their named bone's local space.
	struct HandContactSpec
	{
		std::size_t                handRole{}, surfaceRole{};
		std::array<std::string, 3> chain;
		std::string                surfaceBone;
		RE::NiPoint3               palm{}, palmNormal{}, center{}, normal{};
		std::vector<RE::NiPoint3>  handProbes;
		std::vector<HandDigitSpec> digits;
		float                      patchRadius{}, fallbackDepth{}, clearance{}, maxDistance{};
		float                      start{}, end{ 1 };
		bool                       clearanceOnly{};
	};

	struct PlantedFoot
	{
		std::string thigh, calf, foot;
	};

	struct ContactAlignmentSpec
	{
		ContactMarker reference;
		ContactMarker moving;
		float start = 0.0f, end = 1.0f;  // normalized phase in the stage
		RE::NiPoint3 targetOffset{};     // desired moving minus reference, in anchor-local game units
		float maxDistance = 0.0f;
		std::vector<RE::NiPoint3> targetSamples;  // equally spaced from phase 0 to 1, including both endpoints
		std::vector<std::string> movingSupportBones; // optional independent same-pose displacement probes
		std::optional<ContactMarker> movingAxisBase;  // proximal endpoint for a declared finite-segment contact
		bool UsesClipTargets() const { return !reference.landmark.empty() && !moving.landmark.empty(); }
		std::vector<PlantedFoot> plantedFeet;     // named leg chains on the moving participant

		RE::NiPoint3 TargetAt(float phase) const
		{
			if (targetSamples.empty() || !std::isfinite(phase)) return targetOffset;
			if (phase <= 0.0f) return targetSamples.front();
			if (phase >= 1.0f) return targetSamples.back();
			const double index = static_cast<double>(phase) * (targetSamples.size() - 1);
			const auto left = static_cast<std::size_t>(index);
			const auto& a = targetSamples[left];
			const auto& b = targetSamples[std::min(left + 1, targetSamples.size() - 1)];
			const float t = static_cast<float>(index - left);
			return { std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t) };
		}
	};
}
