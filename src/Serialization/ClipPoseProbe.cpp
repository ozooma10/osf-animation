#include "Serialization/ClipPoseProbe.h"

#include "ozz/animation/runtime/local_to_model_job.h"
#include "ozz/animation/runtime/sampling_job.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/simd_quaternion.h"
#include "ozz/base/maths/soa_transform.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace OSF::Serialization::ClipPoseProbe
{
	namespace
	{
		std::string ToLowerAscii(std::string_view a_text)
		{
			std::string out(a_text);
			for (auto& ch : out) {
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			}
			return out;
		}

		std::optional<int> FindJoint(const Animation::OzzSkeleton& a_skeleton, std::string_view a_lowerName)
		{
			const auto it = a_skeleton.jointMap.find(std::string(a_lowerName));
			if (it == a_skeleton.jointMap.end()) {
				return std::nullopt;
			}
			return static_cast<int>(it->second);
		}

		bool IsPelvisName(std::string_view a_lower) noexcept
		{
			return a_lower == "c_hips" || a_lower == "c_pelvis" || a_lower == "pelvis" || a_lower == "com";
		}

		ozz::math::Float4x4 ComposeFlatTarget(const Animation::OzzSkeleton& a_skeleton,
			const std::vector<ozz::math::Float4x4>& a_models, int a_targetIdx, std::string_view a_lowerTarget)
		{
			ozz::math::Float4x4 m = a_models[static_cast<std::size_t>(a_targetIdx)];
			if (!a_skeleton.flatHumanExport) {
				return m;
			}
			const auto parents = a_skeleton.data->joint_parents();
			if (parents[static_cast<std::size_t>(a_targetIdx)] != ozz::animation::Skeleton::kNoParent) {
				return m;
			}
			// Flat HumanExportRoot GLBs store every joint as a direct root; compose HumanExportRoot -> COM -> pelvis.
			const bool isHip = a_lowerTarget == "c_hips" || a_lowerTarget == "c_pelvis" || a_lowerTarget == "pelvis";
			if (isHip) {
				if (const auto com = FindJoint(a_skeleton, "com"); com && *com != a_targetIdx) {
					m = a_models[static_cast<std::size_t>(*com)] * m;
				}
			}
			if (isHip || a_lowerTarget == "com") {
				if (const auto root = FindJoint(a_skeleton, "humanexportroot"); root && *root != a_targetIdx) {
					m = a_models[static_cast<std::size_t>(*root)] * m;
				}
			}
			return m;
		}

		bool NormalizeQuat(std::array<float, 4>& a_q) noexcept
		{
			const float lenSq = a_q[0] * a_q[0] + a_q[1] * a_q[1] + a_q[2] * a_q[2] + a_q[3] * a_q[3];
			if (!std::isfinite(lenSq) || lenSq <= 1e-12f) {
				return false;
			}
			const float inv = 1.0f / std::sqrt(lenSq);
			for (float& c : a_q) c *= inv;
			return true;
		}

		std::array<float, 4> MulQuat(const std::array<float, 4>& a, const std::array<float, 4>& b) noexcept
		{
			return {
				a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
				a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
				a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
				a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]
			};
		}
	}

	SampledPose Sample(const Animation::OzzSkeleton& a_skeleton,
		const Animation::OzzAnimation& a_anim, float a_timeSec, std::string_view a_boneName)
	{
		SampledPose out;
		if (!a_skeleton.data || !a_anim.data || !std::isfinite(a_timeSec)) {
			return out;
		}
		const int numJoints = a_skeleton.data->num_joints();
		const int numSoaJoints = a_skeleton.data->num_soa_joints();
		if (numJoints <= 0 || numSoaJoints <= 0 || a_anim.data->num_tracks() != numJoints) {
			return out;
		}

		const float duration = a_anim.data->duration();
		if (!std::isfinite(duration) || duration < 0.0f) {
			return out;
		}

		int         targetIdx = -1;
		std::string targetLower;
		bool        hasPelvis = false;
		if (!a_boneName.empty()) {
			targetLower = ToLowerAscii(a_boneName);
			const auto found = FindJoint(a_skeleton, targetLower);
			if (!found) {
				return out;
			}
			targetIdx = *found;
			hasPelvis = IsPelvisName(targetLower);
		} else {
			constexpr std::string_view kPreferred[] = {
				"c_hips", "c_pelvis", "pelvis", "com", "root", "humanexportroot"
			};
			for (const auto name : kPreferred) {
				if (const auto found = FindJoint(a_skeleton, name)) {
					targetIdx = *found;
					targetLower = name;
					hasPelvis = IsPelvisName(name);
					break;
				}
			}
			if (targetIdx < 0) {
				targetIdx = 0;
				targetLower = ToLowerAscii(a_skeleton.data->joint_names()[0]);
				hasPelvis = IsPelvisName(targetLower);
			}
		}

		float ratio = 0.0f;
		if (a_timeSec < 0.0f) {
			ratio = 1.0f;
		} else if (duration > 0.0f) {
			ratio = std::clamp(a_timeSec / duration, 0.0f, 1.0f);
		}

		std::vector<ozz::math::SoaTransform> locals(static_cast<std::size_t>(numSoaJoints));
		ozz::animation::SamplingJob::Context context(numJoints);
		ozz::animation::SamplingJob          sampleJob;
		sampleJob.animation = a_anim.data.get();
		sampleJob.context = &context;
		sampleJob.ratio = ratio;
		sampleJob.output = ozz::make_span(locals);
		if (!sampleJob.Run()) {
			return out;
		}

		std::vector<ozz::math::Float4x4> models(static_cast<std::size_t>(numJoints));
		ozz::animation::LocalToModelJob  l2m;
		l2m.skeleton = a_skeleton.data.get();
		l2m.input = ozz::make_span(locals);
		l2m.output = ozz::make_span(models);
		if (!l2m.Run()) {
			return out;
		}

		std::vector<ozz::math::Float4x4> bindModels(static_cast<std::size_t>(numJoints));
		ozz::animation::LocalToModelJob  bindL2m;
		bindL2m.skeleton = a_skeleton.data.get();
		bindL2m.input = a_skeleton.data->joint_rest_poses();
		bindL2m.output = ozz::make_span(bindModels);
		const bool hasBind = bindL2m.Run();

		const auto targetModel = ComposeFlatTarget(a_skeleton, models, targetIdx, targetLower);
		ozz::math::SimdFloat4 posV, rotV, scaleV;
		if (!ozz::math::ToAffine(targetModel, &posV, &rotV, &scaleV)) {
			return out;
		}

		alignas(16) float posBuf[4]{};
		alignas(16) float rotBuf[4]{};
		ozz::math::StorePtr(posV, posBuf);
		ozz::math::StorePtr(rotV, rotBuf);
		for (int i = 0; i < 3; ++i) {
			if (!std::isfinite(posBuf[i])) return out;
		}
		std::array<float, 4> q{ rotBuf[0], rotBuf[1], rotBuf[2], rotBuf[3] };
		if (!NormalizeQuat(q)) {
			return out;
		}

		std::array<float, 4> bindQ{ 0.0f, 0.0f, 0.0f, 1.0f };
		if (hasBind) {
			const auto bindModel = ComposeFlatTarget(a_skeleton, bindModels, targetIdx, targetLower);
			ozz::math::SimdFloat4 bPos, bRot, bScale;
			if (ozz::math::ToAffine(bindModel, &bPos, &bRot, &bScale)) {
				alignas(16) float bBuf[4]{};
				ozz::math::StorePtr(bRot, bBuf);
				std::array<float, 4> cand{ bBuf[0], bBuf[1], bBuf[2], bBuf[3] };
				if (NormalizeQuat(cand)) bindQ = cand;
			}
		}

		// Delta rotation from bind pose: delta = q * conj(bindQ). Rotate Starfield forward (+Y) to read planar yaw.
		const std::array<float, 4> bindInv{ -bindQ[0], -bindQ[1], -bindQ[2], bindQ[3] };
		const auto                 delta = MulQuat(q, bindInv);
		const float                fwdX = 2.0f * (delta[0] * delta[1] - delta[3] * delta[2]);
		const float                fwdY = 1.0f - 2.0f * (delta[0] * delta[0] + delta[2] * delta[2]);
		const float                heading = std::hypot(fwdX, fwdY) > 1e-4f ? std::atan2(-fwdX, fwdY) : 0.0f;

		out.valid = true;
		out.hasPelvis = hasPelvis;
		out.duration = duration;
		out.position = { posBuf[0], posBuf[1], posBuf[2] };
		out.rotation = q;
		out.heading = std::isfinite(heading) ? heading : 0.0f;
		return out;
	}
}
