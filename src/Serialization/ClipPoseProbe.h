#pragma once

#include "Animation/OzzTypes.h"

#include <array>
#include <string_view>

namespace OSF::Serialization::ClipPoseProbe
{
	struct SampledPose
	{
		bool                 valid = false;
		bool                 hasPelvis = false;
		float                duration = 0.0f;
		std::array<float, 3> position{};
		std::array<float, 4> rotation{ 0.0f, 0.0f, 0.0f, 1.0f };  // xyzw in actor-local space
		float                heading = 0.0f;                      // bind-relative planar yaw (radians, +Y forward, +Z up)
	};

	// Engine-free pose sampling at a_timeSec (0 = first frame; < 0 = last frame).
	// When a_boneName is empty, resolves C_Hips -> C_Pelvis -> Pelvis -> COM -> Root -> HumanExportRoot -> joint 0.
	SampledPose Sample(const Animation::OzzSkeleton& a_skeleton,
		const Animation::OzzAnimation& a_anim,
		float a_timeSec = 0.0f,
		std::string_view a_boneName = {});
}
