#pragma once

#include "Animation/Scene.h"
#include <span>

namespace OSF::Animation
{
	// Apply the very same sampled locals used by StampPose, from the source joint up to its
	// authored root. No live actor scale, live transform or manual alignment enters this path.
	inline std::optional<RE::NiPoint3> ClipContactPoint(std::span<const ozz::math::Float4x4> locals,
		std::span<const std::int16_t> parents, int joint, const RE::NiPoint3& offset, const ParticipantPlacement& placement)
	{
		if (parents.size() != locals.size() || joint < 0 || static_cast<std::size_t>(joint) >= locals.size()) return {};
		auto point = ozz::math::simd_float4::Load(offset.x, offset.y, offset.z, 1.0f);
		while (joint >= 0) {
			point = ozz::math::TransformPoint(locals[joint], point);
			const int parent = parents[joint];
			if (parent >= joint || parent < -1) return {};  // Ozz skeletons are topologically ordered
			joint = parent;
		}
		float p[3];
		ozz::math::Store3PtrU(point, p);
		auto result = PlacementToWorld({placement.x, placement.y, placement.z}, placement.heading, {p[0], p[1], p[2]});
		if (!std::isfinite(result.x) || !std::isfinite(result.y) || !std::isfinite(result.z)) return {};
		return result;
	}
}
