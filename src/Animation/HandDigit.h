#pragma once

#include "Animation/FootPlant.h"

namespace OSF::Animation::HandDigit
{
	using FootPlant::Float3;
	using FootPlant::Quaternion;
	using FootPlant::Transform;

	// Joint poses from knuckle to tip after flexing each joint towards the palm side.
	// `base` is the knuckle's parent and `curl` the flexion in radians at full closure.
	// The transforms and the palm normal share one space, in practice the wrist's.
	inline std::array<Transform, 3> Curl(const Transform& base, const std::array<Transform, 3>& local, Float3 palmNormal, const std::array<float, 3>& curl, float closure)
	{
		std::array<Transform, 3> joint;
		for (std::size_t i = 0; i < 3; ++i) {
			joint[i] = FootPlant::Compose(i ? joint[i - 1] : base, local[i]);
			const float angle = curl[i] * closure;
			if (std::abs(angle) > 1e-7f) {
				const auto along = i < 2 ? joint[i].Point(local[i + 1].position) - joint[i].position : joint[i].position - joint[i - 1].position;
				const auto axis = Cross(along, palmNormal);
				if (LengthSqr(axis) > 1e-12f)
					joint[i].rotation = Normalize(Quaternion::FromAxisAngle(Normalize(axis), angle) * joint[i].rotation);
			}
		}
		return joint;
	}

	// One bounded secant step towards the closure where `gap` reaches zero. Called once a
	// frame, it follows a moving surface from the previous frame's closure. `gap` returns
	// the distance left to close, positive while the digit floats, or nothing off the surface.
	template <class Gap>
	float Advance(float closure, Gap&& gap)
	{
		constexpr float reach = .05f, stride = .1f;
		const auto      here = gap(closure);
		if (!here)
			return closure;
		const float other = closure + reach <= 1 ? closure + reach : closure - reach;
		const auto  there = gap(other);
		if (!there)
			return closure;
		const float slope = (*there - *here) / (other - closure);
		// Closing has to bring the digit nearer. Otherwise leave it where it is.
		if (!(slope < -1e-4f))
			return closure;
		return std::clamp(closure - *here / slope, std::max(0.f, closure - stride), std::min(1.f, closure + stride));
	}
}
