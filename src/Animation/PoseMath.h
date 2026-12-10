#pragma once

// Engine-free local-pose helpers (runtime stamper + additive tests). Matrices are column-major here,
// byte-identical to Starfield's row-vector NiMatrix3 rows.

#include <algorithm>
#include <cmath>
#include <cstring>

namespace OSF::Animation::PoseMath
{
	struct Quat
	{
		float w = 1.0f;
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
	};

	inline Quat Normalize(Quat a_q)
	{
		const float lenSq = a_q.w * a_q.w + a_q.x * a_q.x + a_q.y * a_q.y + a_q.z * a_q.z;
		if (lenSq <= 1e-12f || !std::isfinite(lenSq)) {
			return {};
		}
		const float inv = 1.0f / std::sqrt(lenSq);
		return { a_q.w * inv, a_q.x * inv, a_q.y * inv, a_q.z * inv };
	}

	// Hamilton product; Multiply(a, b) = R(a) * R(b) (b first) in Ozz's column convention.
	inline Quat Multiply(const Quat& a_lhs, const Quat& a_rhs)
	{
		return Normalize({
			a_lhs.w * a_rhs.w - a_lhs.x * a_rhs.x - a_lhs.y * a_rhs.y - a_lhs.z * a_rhs.z,
			a_lhs.w * a_rhs.x + a_lhs.x * a_rhs.w + a_lhs.y * a_rhs.z - a_lhs.z * a_rhs.y,
			a_lhs.w * a_rhs.y - a_lhs.x * a_rhs.z + a_lhs.y * a_rhs.w + a_lhs.z * a_rhs.x,
			a_lhs.w * a_rhs.z + a_lhs.x * a_rhs.y - a_lhs.y * a_rhs.x + a_lhs.z * a_rhs.w
		});
	}

	inline Quat InverseUnit(const Quat& a_q)
	{
		const Quat q = Normalize(a_q);
		return { q.w, -q.x, -q.y, -q.z };
	}

	// a_m = 16 floats; M(r,c) = a_m[c*4 + r]. Leaves the basis unnormalized (override path).
	inline Quat MatrixToQuat(const float* a_m)
	{
		const float m00 = a_m[0], m10 = a_m[1], m20 = a_m[2];
		const float m01 = a_m[4], m11 = a_m[5], m21 = a_m[6];
		const float m02 = a_m[8], m12 = a_m[9], m22 = a_m[10];
		const float trace = m00 + m11 + m22;
		Quat q;
		if (trace > 0.0f) {
			const float s = std::sqrt(trace + 1.0f) * 2.0f;
			q.w = 0.25f * s;
			q.x = (m21 - m12) / s;
			q.y = (m02 - m20) / s;
			q.z = (m10 - m01) / s;
		} else if (m00 > m11 && m00 > m22) {
			const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
			q.w = (m21 - m12) / s;
			q.x = 0.25f * s;
			q.y = (m01 + m10) / s;
			q.z = (m02 + m20) / s;
		} else if (m11 > m22) {
			const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
			q.w = (m02 - m20) / s;
			q.x = (m01 + m10) / s;
			q.y = 0.25f * s;
			q.z = (m12 + m21) / s;
		} else {
			const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
			q.w = (m10 - m01) / s;
			q.x = (m02 + m20) / s;
			q.y = (m12 + m21) / s;
			q.z = 0.25f * s;
		}
		return q;
	}

	// Normalizes basis columns so authored scale can't leak into additive rotation.
	inline Quat MatrixToUnitQuat(const float* a_m)
	{
		float unit[12]{
			a_m[0], a_m[1], a_m[2], 0.0f,
			a_m[4], a_m[5], a_m[6], 0.0f,
			a_m[8], a_m[9], a_m[10], 0.0f
		};
		for (int c = 0; c < 3; ++c) {
			float* axis = unit + c * 4;
			const float lenSq = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
			if (lenSq > 1e-12f && std::isfinite(lenSq)) {
				const float inv = 1.0f / std::sqrt(lenSq);
				axis[0] *= inv;
				axis[1] *= inv;
				axis[2] *= inv;
			}
		}
		return Normalize(MatrixToQuat(unit));
	}

	inline float SmoothStep(float a_t) noexcept
	{
		const float u = std::isfinite(a_t) ? std::clamp(a_t, 0.0f, 1.0f) : 0.0f;
		return u * u * (3.0f - 2.0f * u);
	}

	// Outgoing joint local velocity captured across the previous composed frame for dead-blending.
	// Angular velocity (wx, wy, wz) is a parent-space rotation vector (rad/s) left-multiplied onto q.
	struct PoseVelocity
	{
		float vx = 0.0f, vy = 0.0f, vz = 0.0f;
		float wx = 0.0f, wy = 0.0f, wz = 0.0f;

		[[nodiscard]] bool NonZero() const noexcept
		{
			return vx != 0.0f || vy != 0.0f || vz != 0.0f ||
				wx != 0.0f || wy != 0.0f || wz != 0.0f;
		}
	};

	inline PoseVelocity ComputePoseVelocity(const float* a_prev, const float* a_curr, float a_dt) noexcept
	{
		constexpr float kMinDt = 0.002f;
		constexpr float kMaxDt = 0.100f;
		constexpr float kMaxLinearSpeed = 2.5f;   // m/s
		constexpr float kMaxAngularSpeed = 10.0f; // rad/s
		if (!a_prev || !a_curr || !std::isfinite(a_dt) || a_dt < kMinDt || a_dt > kMaxDt) {
			return {};
		}
		PoseVelocity vel{};
		const float dx = a_curr[12] - a_prev[12];
		const float dy = a_curr[13] - a_prev[13];
		const float dz = a_curr[14] - a_prev[14];
		if (std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz)) {
			const float invDt = 1.0f / a_dt;
			vel.vx = dx * invDt;
			vel.vy = dy * invDt;
			vel.vz = dz * invDt;
			const float linSq = vel.vx * vel.vx + vel.vy * vel.vy + vel.vz * vel.vz;
			if (linSq < 1e-8f || !std::isfinite(linSq)) {
				vel.vx = vel.vy = vel.vz = 0.0f;
			} else if (linSq > kMaxLinearSpeed * kMaxLinearSpeed) {
				const float scale = kMaxLinearSpeed / std::sqrt(linSq);
				vel.vx *= scale;
				vel.vy *= scale;
				vel.vz *= scale;
			}
		}

		const Quat qPrev = MatrixToUnitQuat(a_prev);
		const Quat qCurr = MatrixToUnitQuat(a_curr);
		Quat dq = Multiply(qCurr, InverseUnit(qPrev));
		if (dq.w < 0.0f) {
			dq = { -dq.w, -dq.x, -dq.y, -dq.z };
		}
		const float sinHalf = std::sqrt(dq.x * dq.x + dq.y * dq.y + dq.z * dq.z);
		if (sinHalf > 1e-6f && std::isfinite(sinHalf)) {
			const float angle = 2.0f * std::atan2(sinHalf, dq.w);
			const float angSpeed = std::min(angle / a_dt, kMaxAngularSpeed);
			if (angSpeed > 1e-4f && std::isfinite(angSpeed)) {
				const float scale = angSpeed / sinHalf;
				vel.wx = dq.x * scale;
				vel.wy = dq.y * scale;
				vel.wz = dq.z * scale;
			}
		}
		return vel;
	}

	inline float EffectiveWeight(float a_transitionWeight, float a_poseWeight)
	{
		const float transition = std::isfinite(a_transitionWeight) ? std::clamp(a_transitionWeight, 0.0f, 1.0f) : 0.0f;
		const float pose = std::isfinite(a_poseWeight) ? std::clamp(a_poseWeight, 0.0f, 1.0f) : 1.0f;
		return transition * pose;
	}

	inline void QuatToMatrix3x3(const Quat& a_input, float* a_m)
	{
		const Quat& q = a_input;
		const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
		const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
		const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
		a_m[0] = 1.0f - 2.0f * (yy + zz);   // m00
		a_m[1] = 2.0f * (xy + wz);          // m10
		a_m[2] = 2.0f * (xz - wy);          // m20
		a_m[4] = 2.0f * (xy - wz);          // m01
		a_m[5] = 1.0f - 2.0f * (xx + zz);   // m11
		a_m[6] = 2.0f * (yz + wx);          // m21
		a_m[8] = 2.0f * (xz + wy);          // m02
		a_m[9] = 2.0f * (yz - wx);          // m12
		a_m[10] = 1.0f - 2.0f * (xx + yy);  // m22
	}

	// Coast an outgoing joint pose forward with exponentially damped inertia (dead-blending).
	// Matches exact position and velocity at a_elapsed == 0, with bounded overshoot.
	inline void ExtrapolateDeadBlend(float* a_out, const float* a_pose, const PoseVelocity& a_vel,
		float a_elapsed, float a_blendDuration) noexcept
	{
		if (!a_vel.NonZero() || !std::isfinite(a_elapsed) || a_elapsed <= 0.0f) {
			std::memcpy(a_out, a_pose, 16 * sizeof(float));
			return;
		}
		constexpr float kMaxCoastMeters = 0.06f;
		constexpr float kMaxCoastRadians = 0.35f;
		const float lambda = (std::isfinite(a_blendDuration) && a_blendDuration > 1e-4f)
			? (4.0f / a_blendDuration)
			: 16.0f;
		const float tau = (1.0f - std::exp(-lambda * a_elapsed)) / lambda;

		float dx = a_vel.vx * tau;
		float dy = a_vel.vy * tau;
		float dz = a_vel.vz * tau;
		const float distSq = dx * dx + dy * dy + dz * dz;
		if (distSq > kMaxCoastMeters * kMaxCoastMeters) {
			const float scale = kMaxCoastMeters / std::sqrt(distSq);
			dx *= scale;
			dy *= scale;
			dz *= scale;
		}

		Quat q = MatrixToUnitQuat(a_pose);
		const float angSpeed = std::sqrt(a_vel.wx * a_vel.wx + a_vel.wy * a_vel.wy + a_vel.wz * a_vel.wz);
		if (angSpeed > 1e-6f && std::isfinite(angSpeed)) {
			const float theta = std::min(angSpeed * tau, kMaxCoastRadians);
			if (theta > 1e-6f) {
				const float half = 0.5f * theta;
				const float s = std::sin(half) / angSpeed;
				const Quat qCoast{ std::cos(half), a_vel.wx * s, a_vel.wy * s, a_vel.wz * s };
				q = Multiply(qCoast, q);
			}
		}
		QuatToMatrix3x3(q, a_out);
		a_out[3] = a_pose[3];
		a_out[7] = a_pose[7];
		a_out[11] = a_pose[11];
		a_out[12] = a_pose[12] + dx;
		a_out[13] = a_pose[13] + dy;
		a_out[14] = a_pose[14] + dz;
		a_out[15] = a_pose[15];
	}

	inline Quat Nlerp(const Quat& a_from, Quat a_to, float a_t)
	{
		const float dot = a_from.w * a_to.w + a_from.x * a_to.x +
			a_from.y * a_to.y + a_from.z * a_to.z;
		if (dot < 0.0f) {
			a_to = { -a_to.w, -a_to.x, -a_to.y, -a_to.z };
		}
		Quat q{
			a_from.w + (a_to.w - a_from.w) * a_t,
			a_from.x + (a_to.x - a_from.x) * a_t,
			a_from.y + (a_to.y - a_from.y) * a_t,
			a_from.z + (a_to.z - a_from.z) * a_t
		};
		const float lenSq = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
		if (lenSq > 1e-8f) {
			const float inv = 1.0f / std::sqrt(lenSq);
			q = { q.w * inv, q.x * inv, q.y * inv, q.z * inv };
		} else {
			q = {};
		}
		return q;
	}

	inline Quat Slerp(const Quat& a_fromInput, Quat a_to, float a_t)
	{
		const Quat from = Normalize(a_fromInput);
		a_to = Normalize(a_to);
		float dot = from.w * a_to.w + from.x * a_to.x + from.y * a_to.y + from.z * a_to.z;
		if (dot < 0.0f) {
			a_to = { -a_to.w, -a_to.x, -a_to.y, -a_to.z };
			dot = -dot;
		}
		dot = std::clamp(dot, -1.0f, 1.0f);
		const float t = std::clamp(a_t, 0.0f, 1.0f);
		if (dot > 0.9995f) {
			return Nlerp(from, a_to, t);
		}
		const float angle = std::acos(dot);
		const float sinAngle = std::sin(angle);
		if (std::abs(sinAngle) <= 1e-8f) {
			return from;
		}
		const float fromScale = std::sin((1.0f - t) * angle) / sinAngle;
		const float toScale = std::sin(t * angle) / sinAngle;
		return Normalize({
			from.w * fromScale + a_to.w * toScale,
			from.x * fromScale + a_to.x * toScale,
			from.y * fromScale + a_to.y * toScale,
			from.z * fromScale + a_to.z * toScale
		});
	}

	// Keep continuous quaternion representatives for both endpoints. Re-selecting
	// the shortest arc on every frame jumps when their separation crosses 180 degrees.
	// This preserves the selected arc without filtering motion or changing weights.
	struct RotationBlendState
	{
		Quat from, target;
		bool valid = false;
	};

	struct OverrideBlendState
	{
		RotationBlendState incoming;
		RotationBlendState transition;
	};

	inline Quat NlerpContinuous(Quat a_from, Quat a_to, float a_t, RotationBlendState& a_state)
	{
		const auto dot = [](const Quat& lhs, const Quat& rhs) {
			return lhs.w * rhs.w + lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z;
		};
		const auto negate = [](const Quat& q) { return Quat{ -q.w, -q.x, -q.y, -q.z }; };
		if (a_state.valid) {
			if (dot(a_from, a_state.from) < 0.0f) a_from = negate(a_from);
			if (dot(a_to, a_state.target) < 0.0f) a_to = negate(a_to);
		} else if (dot(a_from, a_to) < 0.0f) {
			a_to = negate(a_to);
		}
		const auto interpolate = [&]() {
			return Quat{
				a_from.w + (a_to.w - a_from.w) * a_t,
				a_from.x + (a_to.x - a_from.x) * a_t,
				a_from.y + (a_to.y - a_from.y) * a_t,
				a_from.z + (a_to.z - a_from.z) * a_t
			};
		};
		Quat result = interpolate();
		// A full relative revolution can make the retained arc singular at half weight.
		// Re-seed that undefined interpolation instead of normalizing a zero quaternion.
		if (dot(result, result) <= 1e-8f) {
			if (dot(a_from, a_to) < 0.0f) a_to = negate(a_to);
			result = interpolate();
		}
		a_state.from = a_from;
		a_state.target = a_to;
		a_state.valid = true;
		return Normalize(result);
	}

	inline void WriteOverrideBlended(float* a_slot, const float* a_from, const float* a_target, float a_weight,
		RotationBlendState* a_continuity = nullptr)
	{
		const Quat from = MatrixToQuat(a_from), target = MatrixToQuat(a_target);
		const Quat q = a_continuity ? NlerpContinuous(from, target, a_weight, *a_continuity) : Nlerp(from, target, a_weight);
		const float tx = a_from[12] + (a_target[12] - a_from[12]) * a_weight;
		const float ty = a_from[13] + (a_target[13] - a_from[13]) * a_weight;
		const float tz = a_from[14] + (a_target[14] - a_from[14]) * a_weight;
		QuatToMatrix3x3(q, a_slot);
		a_slot[3] = a_slot[7] = a_slot[11] = 0.0f;
		a_slot[12] = tx;
		a_slot[13] = ty;
		a_slot[14] = tz;
		a_slot[15] = 1.0f;
	}

	// First compose the incoming layer over the proven engine base, then crossfade from the actual
	// outgoing display. Applying the mask to the crossfade itself double-weights feathered bones and
	// never reaches the incoming layer before the snapshot disappears. A zero incoming strength
	// releases an outgoing bone smoothly; without an outgoing snapshot it remains untouched.
	// A null live base means the new binding has not been engine-evaluated: hold the snapshot until it is.
	inline bool WriteOverrideTransition(float* a_slot, const float* a_live, const float* a_sampled,
		const float* a_displayed, float a_transition, float a_strength, OverrideBlendState* a_continuity = nullptr)
	{
		const float transition = std::clamp(a_transition, 0.0f, 1.0f);
		const float strength = std::clamp(a_strength, 0.0f, 1.0f);
		if (a_displayed) {
			if (transition <= 0.0f || (!a_live && strength < 1.0f)) {
				std::memcpy(a_slot, a_displayed, 16 * sizeof(float));
				return true;
			}
			float incoming[16];
			if (strength >= 1.0f) {
				std::memcpy(incoming, a_sampled, sizeof(incoming));
				incoming[15] = 1.0f;
			} else if (strength <= 0.0f) {
				std::memcpy(incoming, a_live, sizeof(incoming));
			} else {
				WriteOverrideBlended(incoming, a_live, a_sampled, strength, a_continuity ? &a_continuity->incoming : nullptr);
			}
			if (transition >= 1.0f) {
				std::memcpy(a_slot, incoming, sizeof(incoming));
			} else {
				WriteOverrideBlended(a_slot, a_displayed, incoming, transition, a_continuity ? &a_continuity->transition : nullptr);
			}
			return true;
		}

		const float weight = transition * strength;
		if (weight <= 0.0f) {
			if (a_continuity) {
				a_continuity->incoming.valid = false;
			}
			return false;
		}
		if (weight >= 1.0f) {
			if (a_continuity) {
				a_continuity->incoming.valid = false;
			}
			std::memcpy(a_slot, a_sampled, 16 * sizeof(float));
			a_slot[15] = 1.0f;
			return true;
		}
		if (!a_live) {
			return false;
		}
		WriteOverrideBlended(a_slot, a_live, a_sampled, weight, a_continuity ? &a_continuity->incoming : nullptr);
		return true;
	}

	// final = live * slerp(identity, inverse(reference) * sampled, weight), in Ozz column order.
	inline void WriteAdditive(float* a_slot, const float* a_live, const float* a_reference,
		const float* a_sampled, float a_weight)
	{
		const float weight = std::clamp(a_weight, 0.0f, 1.0f);
		const float dx = a_sampled[12] - a_reference[12];
		const float dy = a_sampled[13] - a_reference[13];
		const float dz = a_sampled[14] - a_reference[14];
		const Quat reference = MatrixToUnitQuat(a_reference);
		const Quat sampled = MatrixToUnitQuat(a_sampled);
		const Quat delta = Multiply(InverseUnit(reference), sampled);

		// Exact fast path: weight 0 or a rest-pose sample is a byte-for-byte no-op.
		const float deltaVectorSq = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
		if (weight <= 0.0f ||
			(deltaVectorSq <= 1e-12f && std::abs(delta.w) >= 0.999999f &&
				dx == 0.0f && dy == 0.0f && dz == 0.0f)) {
			std::memcpy(a_slot, a_live, 16 * sizeof(float));
			return;
		}

		const Quat weightedDelta = Slerp({}, delta, weight);
		const Quat finalRotation = Multiply(MatrixToUnitQuat(a_live), weightedDelta);
		const float pad0 = a_live[3], pad1 = a_live[7], pad2 = a_live[11];
		const float liveScale = a_live[15];
		QuatToMatrix3x3(finalRotation, a_slot);
		a_slot[3] = pad0;
		a_slot[7] = pad1;
		a_slot[11] = pad2;
		a_slot[12] = a_live[12] + dx * weight;
		a_slot[13] = a_live[13] + dy * weight;
		a_slot[14] = a_live[14] + dz * weight;
		a_slot[15] = liveScale;
	}

	// Derives a procedural twist bone's local rotation from its driver's rest-relative axial twist
	// around local +X (Starfield's longitudinal bone axis): q_twist = q_ref_twist * rotX(weight * theta).
	// Preserves the twist slot's existing translation, padding, and scale.
	inline void ApplyTwistBone(float* a_twistSlot, const Quat& a_twistRef,
		const Quat& a_driverRefInv, const float* a_driverPose, float a_weight)
	{
		if (!std::isfinite(a_weight) || a_weight == 0.0f) {
			return;
		}
		const Quat driverPose = MatrixToUnitQuat(a_driverPose);
		Quat rel = Multiply(a_driverRefInv, driverPose);
		// Canonicalize hemisphere so the extracted twist stays in [-pi, +pi] before scaling by weight.
		if (rel.w < 0.0f) {
			rel = { -rel.w, -rel.x, -rel.y, -rel.z };
		}
		float twistAngle = 0.0f;
		if (rel.w * rel.w + rel.x * rel.x > 1e-12f) {
			twistAngle = 2.0f * std::atan2(rel.x, rel.w);
		}
		const float half = 0.5f * a_weight * twistAngle;
		const Quat twistDelta{ std::cos(half), std::sin(half), 0.0f, 0.0f };
		const Quat finalRot = Multiply(a_twistRef, twistDelta);
		QuatToMatrix3x3(finalRot, a_twistSlot);
	}

	inline void ApplyTwistBone(float* a_twistSlot, const float* a_twistReference,
		const float* a_driverReference, const float* a_driverPose, float a_weight)
	{
		if (!std::isfinite(a_weight) || a_weight == 0.0f) {
			return;
		}
		ApplyTwistBone(
			a_twistSlot,
			MatrixToUnitQuat(a_twistReference),
			InverseUnit(MatrixToUnitQuat(a_driverReference)),
			a_driverPose,
			a_weight);
	}

	// Anchored NPC teardowns release C_Head immediately so scene-end facial/equipment rebuilds do
	// not cache a half-blended head pose; player and followActor scenes keep C_Head bound to fade out.
	[[nodiscard]] constexpr bool ShouldReleaseHeadOnFadeOut(bool a_anchored, bool a_isPlayer) noexcept
	{
		return a_anchored && !a_isPlayer;
	}
}
