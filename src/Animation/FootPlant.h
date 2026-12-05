#pragma once

#include "Animation/PoseMath.h"
#include "RE/N/NiTransform.h"
#include "ozz/base/maths/quaternion.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace OSF::Animation::FootPlant
{
	using ozz::math::Float3;
	using ozz::math::Quaternion;

	struct Transform
	{
		Quaternion rotation = Quaternion::identity();
		Float3 position = Float3::zero();
		float scale = 1.0f;

		Float3 Point(Float3 value) const
		{
			return position + TransformVector(rotation, value * scale);
		}

		Float3 InverseDirection(Float3 value) const
		{
			return TransformVector(Conjugate(rotation), value) / scale;
		}
	};

	inline bool Finite(Float3 p)
	{
		return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
	}

	// NiTransform rows are the columns of the equivalent ozz rotation. Only rigid
	// bases with positive uniform scale admit this length-preserving two-link solve.
	inline std::optional<Transform> Read(const RE::NiTransform& slot)
	{
		const auto& rows = slot.rotate.entry;
		const Float3 x{rows[0].x, rows[0].y, rows[0].z};
		const Float3 y{rows[1].x, rows[1].y, rows[1].z};
		const Float3 z{rows[2].x, rows[2].y, rows[2].z};
		const Float3 p{slot.translate.x, slot.translate.y, slot.translate.z};
		if (!Finite(x) || !Finite(y) || !Finite(z) || !Finite(p) ||
			!std::isfinite(slot.scale) || slot.scale < 1e-5f ||
			std::abs(LengthSqr(x) - 1) > 0.003f || std::abs(LengthSqr(y) - 1) > 0.003f ||
			std::abs(LengthSqr(z) - 1) > 0.003f || LengthSqr(Cross(x, y) - z) > 0.00001f) return {};
		const auto q = PoseMath::MatrixToUnitQuat(reinterpret_cast<const float*>(&slot));
		return Transform{{q.x, q.y, q.z, q.w}, p, slot.scale};
	}

	inline Transform Compose(const Transform& parent, const Transform& local)
	{
		return {Normalize(parent.rotation * local.rotation), parent.Point(local.position), parent.scale * local.scale};
	}

	inline void WriteRotation(RE::NiTransform& slot, Quaternion q)
	{
		PoseMath::QuatToMatrix3x3({q.w, q.x, q.y, q.z}, reinterpret_cast<float*>(&slot));
	}

	struct Result
	{
		std::array<Quaternion, 3> rotations;
		Float3 authoredAnkle;
	};

	// Solve in thigh-parent space from this frame's stamped pose. The original
	// bend plane controls the knee, including during reach clamping. A straight
	// leg uses the actor's forward direction as a pole. If the selected pole is
	// collinear with the request, keep the authored pose for this chain.
	inline std::optional<Result> Solve(const Transform& thigh, const Transform& calf, const Transform& foot,
		Float3 ankleShift, Float3 forward)
	{
		if (!Finite(ankleShift) || LengthSqr(ankleShift) < 1e-12f) return {};
		const auto knee = Compose(thigh, calf);
		const auto ankle = Compose(knee, foot);
		const auto upper = knee.position - thigh.position;
		const auto lower = ankle.position - knee.position;
		const auto original = upper + lower;
		const auto target = original + ankleShift;
		const float a = Length(upper), b = Length(lower), d = Length(target);
		if (!std::isfinite(a + b + d) || std::min({a, b, d, Length(original)}) < 1e-5f) return {};
		const auto direction = target / d;
		const auto authoredAxis = Normalize(original);
		auto bend = upper - authoredAxis * Dot(upper, authoredAxis);
		if (LengthSqr(bend) < a * a * 1e-6f) bend = forward;
		bend = bend - direction * Dot(bend, direction);
		if (!Finite(bend) || LengthSqr(bend) < 1e-12f) return {};
		const float reach = std::clamp(d, std::max(1e-5f, std::abs(a - b)), a + b);
		const float along = std::clamp((a * a - b * b + reach * reach) / (2 * reach), -a, a);
		const float height = std::sqrt(std::max(0.0f, (a - along) * (a + along)));
		const auto newUpper = direction * along + Normalize(bend) * height;
		const auto newLower = direction * reach - newUpper;
		const auto swing = Quaternion::FromVectors(upper, newUpper);
		const auto thighRotation = Normalize(swing * thigh.rotation);
		const auto swungKnee = Normalize(swing * knee.rotation);
		const auto kneeRotation = Normalize(Quaternion::FromVectors(TransformVector(swing, lower), newLower) * swungKnee);
		return Result{{thighRotation, Normalize(Conjugate(thighRotation) * kneeRotation),
			Normalize(Conjugate(kneeRotation) * ankle.rotation)}, ankle.position};
	}
}
