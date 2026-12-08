#pragma once

// Ozz wrapper types and SoA/AoS conversion helpers.
// Ported in reduced form from NativeAnimationFrameworkSF (Animation/Ozz.h, Util/Ozz.h) 
// https://github.com/Deweh/NativeAnimationFrameworkSF

#include "Animation/PoseMath.h"

#include <cctype>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ozz/animation/runtime/animation.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/soa_float4x4.h"
#include "ozz/base/maths/soa_transform.h"
#include "ozz/base/memory/unique_ptr.h"

namespace OSF::Animation
{
	// converts SoaTransforms to local-space Float4x4s without any hierarchy math.
	inline void UnpackSoaTransforms(const std::span<const ozz::math::SoaTransform>& a_input,
		const std::span<ozz::math::Float4x4>& a_output,
		const ozz::animation::Skeleton* a_skeleton)
	{
		const int end = a_skeleton->num_joints();
		if (a_input.size() != static_cast<size_t>(a_skeleton->num_soa_joints()) ||
			a_output.size() != static_cast<size_t>(end)) {
			return;
		}

		for (int i = 0, process = i < end; process;) {
			const ozz::math::SoaTransform& transform = a_input[i / 4];
			const ozz::math::SoaFloat4x4 local_soa_matrices = ozz::math::SoaFloat4x4::FromAffine(
				transform.translation, transform.rotation, transform.scale);

			ozz::math::Float4x4 local_aos_matrices[4];
			ozz::math::Transpose16x16(&local_soa_matrices.cols[0].x,
				local_aos_matrices->cols);

			for (const int soa_end = (i + 4) & ~3; i < soa_end && process; ++i, process = i < end) {
				a_output[i] = local_aos_matrices[i & 3];
			}
		}
	}

	struct TwistDriver
	{
		std::uint16_t  twistJoint = 0;   // ozz joint index (e.g. R_Biceps_Twist)
		std::uint16_t  driverJoint = 0;  // ozz joint index (e.g. R_Biceps)
		float          weight = 0.0f;    // signed twist multiplier from skeleton.rig (e.g. -0.80, +0.30)
		PoseMath::Quat twistRef{};       // precomputed unit rest rotation of twistJoint
		PoseMath::Quat driverRefInv{};   // precomputed inverse unit rest rotation of driverJoint
		bool           hasPrecomputedRefs = false;
	};

	struct OzzSkeleton
	{
		ozz::unique_ptr<ozz::animation::Skeleton>     data;
		std::vector<TwistDriver>                      twistDrivers;
		// Immutable per-skeleton caches built once at import so Graphs share them without per-start rebuilds.
		std::vector<ozz::math::Float4x4>              referencePose;
		std::unordered_map<std::string, std::uint16_t> jointMap;
		bool flatHumanExport = false;

		void BuildCaches()
		{
			referencePose.clear();
			jointMap.clear();
			if (!data) {
				return;
			}
			const auto numJoints = static_cast<std::size_t>(data->num_joints());
			referencePose.assign(numJoints, ozz::math::Float4x4::identity());
			const auto restPose = data->joint_rest_poses();
			UnpackSoaTransforms({ restPose.data(), restPose.size() },
				{ referencePose.data(), referencePose.size() }, data.get());

			const auto jointNames = data->joint_names();
			jointMap.reserve(jointNames.size());
			for (std::size_t i = 0; i < jointNames.size(); ++i) {
				std::string lower(jointNames[i]);
				for (auto& ch : lower) {
					ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				}
				jointMap[std::move(lower)] = static_cast<std::uint16_t>(i);
			}
		}

		bool IsNonBodyRigNode(std::string_view a_lowerName) const
		{
			if (a_lowerName.starts_with("facebone") || a_lowerName.starts_with("morph") ||
				a_lowerName == "l_eye" || a_lowerName == "r_eye" || a_lowerName == "eye_target") {
				return true;
			}
			if (!flatHumanExport) {
				return false;
			}
			// Flat SAF exports can key the extended ears and tongue far outside head-local space.
			// They can also contain the rendered head and eyes as numbered mesh nodes.
			return a_lowerName == "l_ear1" || a_lowerName == "l_ear2" ||
			       a_lowerName == "r_ear1" || a_lowerName == "r_ear2" ||
			       a_lowerName == "c_tongue1" || a_lowerName == "c_tongue2" ||
			       a_lowerName == "c_tongue3" || a_lowerName == "c_tongue4" ||
			       a_lowerName.starts_with("malehead_facebones:") || a_lowerName.starts_with("femalehead_facebones:") ||
			       a_lowerName.starts_with("lefteye:") || a_lowerName.starts_with("righteye:");
		}
	};

	struct OzzAnimation
	{
		ozz::unique_ptr<ozz::animation::Animation> data;
	};
}
