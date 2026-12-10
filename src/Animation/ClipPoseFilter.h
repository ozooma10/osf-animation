#pragma once

#include "API/OSFClipPose.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace OSF::Animation
{
	// One graph's binding to a registered clip pose callback; guarded by the graph's stateLock.
	class ClipPoseFilter
	{
	public:
		// a_file is the clip spec; a_joints maps the skeleton's lowercase joint names to indices.
		void Bind(std::string_view a_file, const std::unordered_map<std::string, std::uint16_t>& a_joints);
		bool Bound() const noexcept { return callback != nullptr; }
		// Requires Bound(). a_matrices is the sampled local pose, 16 floats per joint. False means the
		// callback left a non-finite transform: the binding is dropped and the caller restores the pose.
		bool Apply(std::uint32_t a_actor, float a_seconds, float* a_matrices) noexcept;

	private:
		API::ClipPoseCallbackV1 callback{};
		std::array<std::int16_t, API::kClipPoseMaxJoints> indices{};  // -1 = joint absent from this skeleton
		std::array<float*, API::kClipPoseMaxJoints> slots{};          // into the pose at `base`; null = absent joint
		float* base{};                                                // pose buffer the slots were built for
		std::uint32_t count{};
	};
}
