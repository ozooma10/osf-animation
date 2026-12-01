#pragma once

#include "Animation/FootPlant.h"
#include <cstring>
#include <numbers>

namespace OSF::Animation
{

	struct SegmentRotationEdit
	{
		RE::NiTransform* locals{};
		std::uint16_t index = UINT16_MAX;
		RE::NiMatrix3 original{}, written{};

		void Apply(RE::NiTransform* input, std::uint16_t bone, FootPlant::Quaternion rotation)
		{
			locals = input;
			index = bone;
			auto& slot = input[bone];
			original = slot.rotate;
			FootPlant::WriteRotation(slot, rotation);
			written = slot.rotate;
		}

		// Native compose has already consumed the temporary input. A game/graph write
		// during compose wins. A rebuilt local buffer can have a different layout.
		void Restore(RE::NiTransform* current, std::uint16_t count) const
		{
			if (!locals || current != locals || index >= count) return;
			auto& rotation = current[index].rotate;
			if (std::memcmp(&rotation, &written, sizeof(rotation)) == 0) rotation = original;
		}
	};

	struct SegmentAim
	{
		FootPlant::Quaternion swing = FootPlant::Quaternion::identity();
		float degrees{}, reachableDepth{};
		const char* status = "invalid-segment";
	};

	// All vectors share one parent-space basis and physical units. Rotate the original segment
	// around its own base. The tip displacement and angular sweep are independently limited.
	inline SegmentAim AimSegment(FootPlant::Float3 segment, FootPlant::Float3 toReference, float weight, float maxDistance)
	{
		using namespace FootPlant;
		SegmentAim result;
		const float length = Length(segment), distance = Length(toReference);
		if (!Finite(segment) || !Finite(toReference) || !std::isfinite(length + distance + weight + maxDistance) ||
			std::min(length, distance) <= 0.00001f || maxDistance < 0) return result;
		result.reachableDepth = length - distance;
		if (weight <= 0) { result.status = "disengaged"; return result; }
		if (maxDistance == 0) { result.status = "control"; return result; }
		if (distance > length) { result.status = "out-of-reach"; return result; }
		const auto from = segment / length, toward = toReference / distance;
		const float angle = std::acos(std::clamp(Dot(from, toward), -1.0f, 1.0f));
		result.status = "aimed";
		if (angle < 0.00001f) return result;
		const float cap = std::min(72.0f * std::numbers::pi_v<float> / 180.0f,
			2.0f * std::asin(std::clamp(maxDistance / (2.0f * length), 0.0f, 1.0f)));
		const float applied = std::min(angle, cap) * std::clamp(weight, 0.0f, 1.0f);
		const auto cross = Cross(from, toward);
		if (LengthSqr(cross) < 1e-12f) { result.status = "ambiguous-axis"; return result; }
		result.swing = Quaternion::FromAxisAngle(Normalize(cross), applied);
		result.degrees = applied * 180.0f / std::numbers::pi_v<float>;
		if (angle > cap) result.status = "clamped";
		return result;
	}
}
