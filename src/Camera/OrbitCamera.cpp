#include "Camera/OrbitCamera.h"

#include <algorithm>
#include <cmath>

namespace OSF::Camera
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kTwoPi = 2.0f * kPi;

		bool IsFiniteVec(const Vec3& a_v)
		{
			return std::isfinite(a_v.x) && std::isfinite(a_v.y) && std::isfinite(a_v.z);
		}

		float SanitizeFinite(float a_value, float a_fallback = 0.0f) noexcept
		{
			return std::isfinite(a_value) ? a_value : a_fallback;
		}

		float LengthSqr(const Vec3& a_v) noexcept
		{
			return a_v.x * a_v.x + a_v.y * a_v.y + a_v.z * a_v.z;
		}

		float Length(const Vec3& a_v)
		{
			return std::sqrt(LengthSqr(a_v));
		}

		float DistanceSqr(const Vec3& a_a, const Vec3& a_b) noexcept
		{
			const float dx = a_a.x - a_b.x;
			const float dy = a_a.y - a_b.y;
			const float dz = a_a.z - a_b.z;
			return dx * dx + dy * dy + dz * dz;
		}

		float Distance(const Vec3& a_a, const Vec3& a_b)
		{
			return std::sqrt(DistanceSqr(a_a, a_b));
		}

		Vec3 LerpVec3(const Vec3& a_a, const Vec3& a_b, float a_t)
		{
			return {
				a_a.x + (a_b.x - a_a.x) * a_t,
				a_a.y + (a_b.y - a_a.y) * a_t,
				a_a.z + (a_b.z - a_a.z) * a_t
			};
		}

		bool ResolveFocusAnchor(
			const std::array<OrbitActorAnchor, kMaxOrbitActors>& a_actors,
			std::uint8_t                                         a_actorCount,
			std::uint32_t&                                       a_focusActorId,
			float                                                a_focusBodyT,
			Vec3&                                                a_outPoint)
		{
			const std::size_t count = std::min<std::size_t>(a_actorCount, kMaxOrbitActors);
			if (count == 0) {
				return false;
			}
			const float t = std::clamp(a_focusBodyT, 0.0f, 1.0f);
			if (a_focusActorId != 0) {
				for (std::size_t i = 0; i < count; ++i) {
					const auto& a = a_actors[i];
					if (a.id == a_focusActorId && IsFiniteVec(a.hips) && IsFiniteVec(a.head)) {
						a_outPoint = LerpVec3(a.hips, a.head, t);
						return true;
					}
				}
				// Locked actor is no longer present in the cast; fall back smoothly to cast center.
				a_focusActorId = 0;
			}

			float sx = 0.0f, sy = 0.0f, sz = 0.0f;
			std::size_t valid = 0;
			for (std::size_t i = 0; i < count; ++i) {
				const auto& a = a_actors[i];
				if (IsFiniteVec(a.hips) && IsFiniteVec(a.head)) {
					const Vec3 p = LerpVec3(a.hips, a.head, t);
					sx += p.x;
					sy += p.y;
					sz += p.z;
					++valid;
				}
			}
			if (valid == 0) {
				return false;
			}
			const float inv = 1.0f / static_cast<float>(valid);
			a_outPoint = { sx * inv, sy * inv, sz * inv };
			return true;
		}

		// Steps focus across [screen-left actors ... Center(0) ... screen-right actors].
		bool StepActorFocusTarget(
			const std::array<OrbitActorAnchor, kMaxOrbitActors>& a_actors,
			std::uint8_t                                         a_actorCount,
			float                                                a_azimuth,
			float                                                a_focusBodyT,
			float                                                a_minSpan,
			int                                                  a_step,
			std::uint32_t&                                       a_focusActorId)
		{
			const std::size_t count = std::min<std::size_t>(a_actorCount, kMaxOrbitActors);
			if (a_step == 0 || count < 2) {
				return false;
			}
			const float t = std::clamp(a_focusBodyT, 0.0f, 1.0f);
			struct Entry
			{
				std::uint32_t id;
				Vec3          pt;
				float         proj;
			};
			std::array<Entry, kMaxOrbitActors> entries{};
			std::size_t valid = 0;
			float cx = 0.0f, cy = 0.0f;
			for (std::size_t i = 0; i < count; ++i) {
				const auto& a = a_actors[i];
				if (a.id != 0 && IsFiniteVec(a.hips) && IsFiniteVec(a.head)) {
					const Vec3 p = LerpVec3(a.hips, a.head, t);
					entries[valid++] = { a.id, p, 0.0f };
					cx += p.x;
					cy += p.y;
				}
			}
			if (valid < 2) {
				return false;
			}
			cx /= static_cast<float>(valid);
			cy /= static_cast<float>(valid);

			const float rx = std::cos(a_azimuth);
			const float ry = std::sin(a_azimuth);
			float minProj = 1e30f;
			float maxProj = -1e30f;
			for (std::size_t i = 0; i < valid; ++i) {
				entries[i].proj = (entries[i].pt.x - cx) * rx + (entries[i].pt.y - cy) * ry;
				minProj = std::min(minProj, entries[i].proj);
				maxProj = std::max(maxProj, entries[i].proj);
			}
			if (maxProj - minProj >= a_minSpan) {
				std::stable_sort(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(valid),
					[](const Entry& a_lhs, const Entry& a_rhs) { return a_lhs.proj < a_rhs.proj; });
			}

			// Insert cast center (0) between left and right halves: for 2 actors, [Left, Center, Right].
			std::array<std::uint32_t, kMaxOrbitActors + 1> stops{};
			const std::size_t mid = valid / 2;
			std::size_t stopCount = 0;
			for (std::size_t i = 0; i < mid; ++i) {
				stops[stopCount++] = entries[i].id;
			}
			stops[stopCount++] = 0;
			for (std::size_t i = mid; i < valid; ++i) {
				stops[stopCount++] = entries[i].id;
			}

			int curIdx = static_cast<int>(mid);
			for (std::size_t i = 0; i < stopCount; ++i) {
				if (stops[i] == a_focusActorId) {
					curIdx = static_cast<int>(i);
					break;
				}
			}
			const int dir = a_step > 0 ? 1 : -1;
			const int nextIdx = std::clamp(curIdx + dir, 0, static_cast<int>(stopCount) - 1);
			if (nextIdx == curIdx) {
				return false;
			}
			a_focusActorId = stops[static_cast<std::size_t>(nextIdx)];
			return true;
		}

		float AngularGap(float a_a, float a_b)
		{
			return std::abs(std::remainder(a_a - a_b, kTwoPi));
		}

		// C1 smooth minimum; result is always <= min(a, b).
		float SmoothMin(float a_a, float a_b, float a_k)
		{
			if (a_k <= 1e-5f) {
				return std::min(a_a, a_b);
			}
			const float h = std::max(a_k - std::abs(a_a - a_b), 0.0f) / a_k;
			return std::min(a_a, a_b) - h * h * a_k * 0.25f;
		}

		float ApplyPoleCushion(float a_currentTarget, float a_delta, float a_min, float a_max, float a_band, float a_minScale)
		{
			if (a_band <= 1e-4f || a_delta == 0.0f) {
				return a_delta;
			}
			if (a_delta > 0.0f && a_currentTarget > a_max - a_band) {
				const float t = std::clamp((a_max - a_currentTarget) / a_band, 0.0f, 1.0f);
				return a_delta * (a_minScale + (1.0f - a_minScale) * t);
			}
			if (a_delta < 0.0f && a_currentTarget < a_min + a_band) {
				const float t = std::clamp((a_currentTarget - a_min) / a_band, 0.0f, 1.0f);
				return a_delta * (a_minScale + (1.0f - a_minScale) * t);
			}
			return a_delta;
		}

		float SmoothStep(float a_edge0, float a_edge1, float a_x)
		{
			if (a_edge1 <= a_edge0) {
				return a_x >= a_edge1 ? 1.0f : 0.0f;
			}
			const float t = std::clamp((a_x - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		inline void SmoothDampStep(
			float& a_current, float& a_velocity, float a_target, float a_omega, float a_expTerm, float a_dt) noexcept
		{
			const float delta = a_current - a_target;
			const float temp = (a_velocity + a_omega * delta) * a_dt;
			a_velocity = (a_velocity - a_omega * temp) * a_expTerm;
			a_current = a_target + (delta + temp) * a_expTerm;
		}

		void SmoothDampPair(
			float& a_cur0, float& a_vel0, float a_target0,
			float& a_cur1, float& a_vel1, float a_target1,
			float  a_smoothTime, float a_dt)
		{
			if (a_dt <= 0.0f || !std::isfinite(a_dt)) {
				return;
			}
			if (a_smoothTime <= 1e-4f) {
				a_cur0 = a_target0;
				a_vel0 = 0.0f;
				a_cur1 = a_target1;
				a_vel1 = 0.0f;
				return;
			}
			const float omega = 2.0f / a_smoothTime;
			const float expTerm = std::exp(-omega * a_dt);
			SmoothDampStep(a_cur0, a_vel0, a_target0, omega, expTerm, a_dt);
			SmoothDampStep(a_cur1, a_vel1, a_target1, omega, expTerm, a_dt);
		}

		void SmoothDampVec3(Vec3& a_cur, Vec3& a_vel, const Vec3& a_target, float a_smoothTime, float a_dt)
		{
			if (a_dt <= 0.0f || !std::isfinite(a_dt)) {
				return;
			}
			if (a_smoothTime <= 1e-4f) {
				a_cur = a_target;
				a_vel = {};
				return;
			}
			const float omega = 2.0f / a_smoothTime;
			const float expTerm = std::exp(-omega * a_dt);
			SmoothDampStep(a_cur.x, a_vel.x, a_target.x, omega, expTerm, a_dt);
			SmoothDampStep(a_cur.y, a_vel.y, a_target.y, omega, expTerm, a_dt);
			SmoothDampStep(a_cur.z, a_vel.z, a_target.z, omega, expTerm, a_dt);
		}
	}

	void SmoothDamp(float& a_current, float& a_velocity, float a_target, float a_smoothTime, float a_dt)
	{
		if (a_dt <= 0.0f || !std::isfinite(a_dt)) {
			return;
		}
		if (a_smoothTime <= 1e-4f) {
			a_current = a_target;
			a_velocity = 0.0f;
			return;
		}
		const float omega = 2.0f / a_smoothTime;
		const float expTerm = std::exp(-omega * a_dt);
		const float delta = a_current - a_target;
		const float temp = (a_velocity + omega * delta) * a_dt;
		a_velocity = (a_velocity - omega * temp) * expTerm;
		a_current = a_target + (delta + temp) * expTerm;
	}

	Vec3 OrbitLookDirection(float a_yaw, float a_pitch)
	{
		const float cp = std::cos(a_pitch);
		return { -std::sin(a_yaw) * cp, std::cos(a_yaw) * cp, std::sin(a_pitch) };
	}

	bool OrbitDirectionToAngles(const Vec3& a_fwd, float& a_ioYaw, float& a_outPitch)
	{
		if (!IsFiniteVec(a_fwd)) {
			return false;
		}
		const float len = Length(a_fwd);
		if (len <= 1e-4f || !std::isfinite(len)) {
			return false;
		}
		const float nx = a_fwd.x / len;
		const float ny = a_fwd.y / len;
		const float nz = a_fwd.z / len;
		if (std::hypot(nx, ny) > 1e-3f) {
			a_ioYaw = std::atan2(-nx, ny);
		}
		a_outPitch = std::asin(std::clamp(nz, -0.999f, 0.999f));
		return true;
	}

	void OrbitToStarfieldAngles(float a_orbitYaw, float a_orbitPitch, float& a_outSfYaw, float& a_outSfPitch)
	{
		float yaw = std::isfinite(a_orbitYaw) ? std::fmod(-a_orbitYaw, kTwoPi) : 0.0f;
		if (yaw < 0.0f) {
			yaw += kTwoPi;
		}
		if (yaw >= kTwoPi) {
			yaw = 0.0f;
		}
		a_outSfYaw = yaw;
		a_outSfPitch = std::isfinite(a_orbitPitch) ? std::clamp(-a_orbitPitch, -1.25f, 1.25f) : 0.0f;
	}

	namespace
	{
		Quat4 NormalizeQuat(Quat4 a_q)
		{
			const float len = std::sqrt(a_q.w * a_q.w + a_q.x * a_q.x + a_q.y * a_q.y + a_q.z * a_q.z);
			if (len <= 1e-6f || !std::isfinite(len)) {
				return { 1.0f, 0.0f, 0.0f, 0.0f };
			}
			const float inv = 1.0f / len;
			return { a_q.w * inv, a_q.x * inv, a_q.y * inv, a_q.z * inv };
		}

		Quat4 SlerpQuat(Quat4 a_a, Quat4 a_b, float a_t)
		{
			a_a = NormalizeQuat(a_a);
			a_b = NormalizeQuat(a_b);
			float dot = a_a.w * a_b.w + a_a.x * a_b.x + a_a.y * a_b.y + a_a.z * a_b.z;
			if (dot < 0.0f) {
				a_b = { -a_b.w, -a_b.x, -a_b.y, -a_b.z };
				dot = -dot;
			}
			dot = std::clamp(dot, 0.0f, 1.0f);
			if (1.0f - dot > 1e-4f) {
				const float theta = std::acos(dot);
				const float sinTheta = std::sin(theta);
				const float w0 = std::sin((1.0f - a_t) * theta) / sinTheta;
				const float w1 = std::sin(a_t * theta) / sinTheta;
				return NormalizeQuat({
					a_a.w * w0 + a_b.w * w1,
					a_a.x * w0 + a_b.x * w1,
					a_a.y * w0 + a_b.y * w1,
					a_a.z * w0 + a_b.z * w1
				});
			}
			const float invT = 1.0f - a_t;
			return NormalizeQuat({
				a_a.w * invT + a_b.w * a_t,
				a_a.x * invT + a_b.x * a_t,
				a_a.y * invT + a_b.y * a_t,
				a_a.z * invT + a_b.z * a_t
			});
		}
	}

	void OrbitExitGlide::Start(const Vec3& a_startPos, const Quat4& a_startQuat, float a_durationSecs)
	{
		active = true;
		elapsed = 0.0f;
		duration = std::max(a_durationSecs, 0.01f);
		startPos = IsFiniteVec(a_startPos) ? a_startPos : Vec3{};
		startQuat = NormalizeQuat(a_startQuat);
	}

	void OrbitExitGlide::Cancel()
	{
		active = false;
		elapsed = 0.0f;
	}

	bool OrbitExitGlide::Step(float a_dt, const Vec3& a_targetPos, const Quat4& a_targetQuat, Vec3& a_outPos, Quat4& a_outQuat)
	{
		if (!active) {
			a_outPos = a_targetPos;
			a_outQuat = NormalizeQuat(a_targetQuat);
			return true;
		}
		if (std::isfinite(a_dt) && a_dt > 0.0f) {
			elapsed += std::min(a_dt, 0.1f);
		}
		const float u = std::clamp(elapsed / std::max(duration, 0.01f), 0.0f, 1.0f);
		const float s = u * u * (3.0f - 2.0f * u);  // Hermite smoothstep: zero velocity at start & end
		a_outPos = LerpVec3(startPos, IsFiniteVec(a_targetPos) ? a_targetPos : startPos, s);
		a_outQuat = SlerpQuat(startQuat, a_targetQuat, s);
		if (u >= 1.0f) {
			active = false;
			return true;
		}
		return false;
	}

	OrbitCamera::OrbitCamera(OrbitConfig a_config) :
		_cfg(a_config),
		_radius(a_config.defaultRadius),
		_collisionRadius(a_config.defaultRadius),
		_targetRadius(a_config.defaultRadius),
		_focusBodyT(std::clamp(a_config.defaultFocusBodyT, 0.0f, 1.0f))
	{}

	void OrbitCamera::Reset()
	{
		_azimuth = 0.0f;
		_elevation = _cfg.defaultElevation;
		_radius = _cfg.defaultRadius;
		_collisionRadius = _radius;
		_velCollisionRadius = 0.0f;
		_wallClamped = false;
		_targetAzimuth = _azimuth;
		_targetElevation = _elevation;
		_filteredAzimuth = _azimuth;
		_filteredElevation = _elevation;
		_inputAngSpeed = 0.0f;
		_targetRadius = _radius;
		_velAzimuth = 0.0f;
		_velElevation = 0.0f;
		_velRadius = 0.0f;
		_trackedPivot = {};
		_trackedLeash = {};
		_trackedPivotTarget = {};
		_velTrackedPivot = {};
		_panOffset = {};
		_panOffsetTarget = {};
		_velPanOffset = {};
		_floorZ = 0.0f;
		_padBoostTime = 0.0f;
		_focusBodyT = std::clamp(_cfg.defaultFocusBodyT, 0.0f, 1.0f);
		_focusActorId = 0;
		_userSteered = false;
		_angleReframing = false;
		_zoomReframing = false;
		_pivotReframing = false;
		_focusTransitioning = false;
	}

	void OrbitCamera::ApplyUserSettings(const OrbitUserSettings& a_settings)
	{
		if (std::isfinite(a_settings.sensitivity)) {
			_cfg.userSensitivity = std::clamp(a_settings.sensitivity, 0.25f, 3.0f);
		}
		if (std::isfinite(a_settings.defaultDistance)) {
			_cfg.defaultRadius = std::clamp(a_settings.defaultDistance, _cfg.minRadius, _cfg.maxRadius);
		}
		struct SmoothingPresetParams
		{
			float angleSmoothTime;
			float inputFilterSlowTime;
			float zoomSmoothTime;
			float panSmoothTime;
			float focusSmoothTime;
			float reframeSmoothTime;
		};
		// Indexed by OrbitSmoothingPreset: kSnappy (0), kCinematic (1), kSilky (2).
		static constexpr std::array<SmoothingPresetParams, 3> kSmoothingPresets{ {
			{ 0.025f, 0.015f, 0.050f, 0.032f, 0.075f, 0.20f },  // kSnappy
			{ 0.050f, 0.032f, 0.085f, 0.055f, 0.120f, 0.28f },  // kCinematic
			{ 0.085f, 0.048f, 0.130f, 0.090f, 0.180f, 0.36f },  // kSilky
		} };
		const auto idx = static_cast<std::size_t>(a_settings.smoothing);
		const auto& p = kSmoothingPresets[idx < kSmoothingPresets.size() ? idx : 1u];
		_cfg.angleSmoothTime = p.angleSmoothTime;
		_cfg.inputFilterSlowTime = p.inputFilterSlowTime;
		_cfg.zoomSmoothTime = p.zoomSmoothTime;
		_cfg.panSmoothTime = p.panSmoothTime;
		_cfg.focusSmoothTime = p.focusSmoothTime;
		_cfg.reframeSmoothTime = p.reframeSmoothTime;
	}

	void OrbitCamera::SeedPoseFromLiveRay(
		const Vec3& a_livePos,
		float       a_liveYaw,
		float       a_livePitch,
		const Vec3& a_refPivot,
		const Vec3& a_panOffset)
	{
		const float startRadius = std::clamp(Distance(a_livePos, a_refPivot), _cfg.minRadius, _cfg.maxRadius);
		const float liveElev = std::clamp(-a_livePitch, _cfg.elevMin, _cfg.elevMax);
		// Place _trackedPivot along the clamped look ray so frame 0 matches a_livePos even at steep pitches.
		const Vec3 lookDir = OrbitLookDirection(a_liveYaw, -liveElev);
		_trackedPivot = {
			a_livePos.x + lookDir.x * startRadius - a_panOffset.x,
			a_livePos.y + lookDir.y * startRadius - a_panOffset.y,
			a_livePos.z + lookDir.z * startRadius - a_panOffset.z
		};
		_azimuth = a_liveYaw;
		_elevation = liveElev;
		_radius = startRadius;
		_collisionRadius = startRadius;
		_velCollisionRadius = 0.0f;
		_wallClamped = false;
	}

	void OrbitCamera::Enter(const OrbitEnterSeed& a_seed, OrbitCollisionProbe a_probe, void* a_probeData)
	{
		const Vec3  fallbackOrigin = IsFiniteVec(a_seed.fallbackOrigin) ? a_seed.fallbackOrigin : Vec3{};
		const float fallbackHeading = SanitizeFinite(a_seed.fallbackHeading, 0.0f);
		const float castFloorZ = SanitizeFinite(a_seed.castFloorZ, fallbackOrigin.z);
		const float castSpread = std::max(0.0f, SanitizeFinite(a_seed.castSpread, 0.0f));
		const float newFloorZ = castFloorZ + _cfg.floorMargin;
		Vec3        targetCentroid = IsFiniteVec(a_seed.castCentroid) ? a_seed.castCentroid : Vec3{
			fallbackOrigin.x, fallbackOrigin.y, fallbackOrigin.z + 1.0f
		};
		targetCentroid.z = std::max(targetCentroid.z, newFloorZ + 0.10f);

		// Determine if we have a usable live camera pose for seamless entry.
		bool  useLiveCamera = false;
		float liveYaw = fallbackHeading;
		float livePitch = -_cfg.defaultElevation;
		if (!a_seed.alreadyActive && a_seed.hasLiveCamera &&
			IsFiniteVec(a_seed.liveCameraPos) && Distance(a_seed.liveCameraPos, targetCentroid) <= 25.0f &&
			OrbitDirectionToAngles(a_seed.liveCameraFwd, liveYaw, livePitch)) {
			useLiveCamera = true;
		}

		const float desiredRadius = std::clamp(
			std::max(_cfg.defaultRadius, castSpread * _cfg.frameFitFactor),
			_cfg.minRadius, _cfg.maxRadius);
		const float desiredElevation = std::clamp(_cfg.defaultElevation, _cfg.elevMin, _cfg.elevMax);

		// Compute side-on cast framing target, preferring the unobstructed side when walls are nearby.
		const float refYaw = a_seed.alreadyActive ? _azimuth : (useLiveCamera ? liveYaw : fallbackHeading);
		float       desiredAzimuth = refYaw;

		const auto probeAngleClearance = [&](float a_az) -> float {
			if (!a_probe) {
				return desiredRadius;
			}
			const Vec3 fwd = OrbitLookDirection(a_az, -desiredElevation);
			Vec3       camPos{
                targetCentroid.x - fwd.x * desiredRadius,
                targetCentroid.y - fwd.y * desiredRadius,
                std::max(targetCentroid.z - fwd.z * desiredRadius, newFloorZ)
            };
			const float d = a_probe(targetCentroid, camPos, _cfg.collisionSphereRadius, a_probeData);
			return std::isfinite(d) ? std::clamp(d, 0.0f, desiredRadius) : desiredRadius;
		};

		if (a_seed.hasLongAxis && std::isfinite(a_seed.longAxisX) && std::isfinite(a_seed.longAxisY)) {
			const float lenSq = a_seed.longAxisX * a_seed.longAxisX + a_seed.longAxisY * a_seed.longAxisY;
			if (lenSq > _cfg.axisMinSq) {
				const float axisYaw = std::atan2(-a_seed.longAxisX, a_seed.longAxisY);
				const float side1 = axisYaw + 0.5f * kPi;
				const float side2 = axisYaw - 0.5f * kPi;
				const bool  side1Closer = AngularGap(side1, refYaw) <= AngularGap(side2, refYaw);
				const float nearSide = side1Closer ? side1 : side2;
				const float farSide = side1Closer ? side2 : side1;

				desiredAzimuth = nearSide;
				if (a_probe) {
					const float clearNear = probeAngleClearance(nearSide);
					if (clearNear < desiredRadius - 0.10f) {
						const float clearFar = probeAngleClearance(farSide);
						float       bestClear = clearNear;
						if (clearFar > clearNear + _cfg.smartSideMinMargin) {
							desiredAzimuth = farSide;
							bestClear = clearFar;
						}
						// If both side-on views are tightly cramped (e.g. narrow hallway), also check axis ends.
						if (bestClear < desiredRadius * 0.65f) {
							const float end1 = axisYaw;
							const float end2 = axisYaw + kPi;
							const float nearEnd = AngularGap(end1, refYaw) <= AngularGap(end2, refYaw) ? end1 : end2;
							const float farEnd = (nearEnd == end1) ? end2 : end1;
							const float clearEnd1 = probeAngleClearance(nearEnd);
							const float clearEnd2 = probeAngleClearance(farEnd);
							if (clearEnd1 > bestClear + _cfg.smartSideMinMargin) {
								desiredAzimuth = nearEnd;
								bestClear = clearEnd1;
							}
							if (clearEnd2 > bestClear + _cfg.smartSideMinMargin) {
								desiredAzimuth = farEnd;
							}
						}
					}
				}
			}
		} else if (a_probe) {
			// Solo / co-located cast: if the default angle behind the player hits a wall, try clearer quadrants.
			const float clearRef = probeAngleClearance(refYaw);
			if (clearRef < desiredRadius - 0.10f) {
				float bestClear = clearRef;
				const std::array<float, 3> alts{ refYaw + 0.5f * kPi, refYaw - 0.5f * kPi, refYaw + kPi };
				for (const float alt : alts) {
					const float c = probeAngleClearance(alt);
					if (c > bestClear + _cfg.smartSideMinMargin) {
						bestClear = c;
						desiredAzimuth = alt;
					}
				}
			}
		}

		if (a_seed.alreadyActive) {
			const float jumpDist = Distance(targetCentroid, _trackedPivotTarget);
			_floorZ = newFloorZ;

			if (_userSteered && jumpDist <= _cfg.recastTeleportDist) {
				// Preserve the player's chosen orbit angle, zoom, focus actor, body height, and framing offset.
				Vec3 nextFocus = targetCentroid;
				if (ResolveFocusAnchor(a_seed.actors, a_seed.actorCount, _focusActorId, _focusBodyT, nextFocus)) {
					nextFocus.z = std::max(nextFocus.z, newFloorZ + 0.10f);
				}
				_trackedLeash = nextFocus;
				_trackedPivotTarget = nextFocus;
				return;
			}

			// Either the cast relocated (e.g. browser targeting a distant actor) or the user has not
			// manually steered yet: glide smoothly to frame the new cast.
			_targetAzimuth = _azimuth + std::remainder(desiredAzimuth - _azimuth, kTwoPi);
			_targetElevation = desiredElevation;
			_filteredAzimuth = _targetAzimuth;
			_filteredElevation = _targetElevation;
			_inputAngSpeed = 0.0f;
			_targetRadius = desiredRadius;
			_trackedLeash = targetCentroid;
			_trackedPivotTarget = targetCentroid;
			if (jumpDist > _cfg.recastTeleportDist) {
				_panOffsetTarget = {};
				_focusActorId = 0;
				_focusBodyT = std::clamp(_cfg.defaultFocusBodyT, 0.0f, 1.0f);
				_focusTransitioning = false;
				_userSteered = false;
			}
			_angleReframing = true;
			_zoomReframing = true;
			_pivotReframing = true;
			return;
		}

		// Fresh enter: zero transient velocities, focus selection, and framing offsets.
		_velAzimuth = 0.0f;
		_velElevation = 0.0f;
		_velRadius = 0.0f;
		_velTrackedPivot = {};
		_panOffset = {};
		_panOffsetTarget = {};
		_velPanOffset = {};
		_padBoostTime = 0.0f;
		_focusBodyT = std::clamp(_cfg.defaultFocusBodyT, 0.0f, 1.0f);
		_focusActorId = 0;
		_focusTransitioning = false;
		_userSteered = false;
		_floorZ = newFloorZ;

		if (useLiveCamera) {
			SeedPoseFromLiveRay(a_seed.liveCameraPos, liveYaw, livePitch, targetCentroid, {});
		} else {
			_azimuth = fallbackHeading;
			_elevation = desiredElevation;
			_radius = _cfg.defaultRadius;
			_collisionRadius = _radius;
			_velCollisionRadius = 0.0f;
			_wallClamped = false;
			_trackedPivot = {
				fallbackOrigin.x,
				fallbackOrigin.y,
				std::max(fallbackOrigin.z + 1.0f, newFloorZ + 0.10f)
			};
		}

		_trackedLeash = targetCentroid;
		_trackedPivotTarget = targetCentroid;
		_targetAzimuth = _azimuth + std::remainder(desiredAzimuth - _azimuth, kTwoPi);
		_targetElevation = desiredElevation;
		_filteredAzimuth = _targetAzimuth;
		_filteredElevation = _targetElevation;
		_inputAngSpeed = 0.0f;
		_targetRadius = desiredRadius;
		_angleReframing = true;
		_zoomReframing = true;
		_pivotReframing = true;
	}

	void OrbitCamera::ResumeFromLivePose(const Vec3& a_livePos, const Vec3& a_liveFwd)
	{
		float liveYaw = _azimuth;
		float livePitch = -_elevation;
		if (!IsFiniteVec(a_livePos) || !OrbitDirectionToAngles(a_liveFwd, liveYaw, livePitch)) {
			return;
		}

		const Vec3 retainedPivot{
			_trackedPivotTarget.x + _panOffsetTarget.x,
			_trackedPivotTarget.y + _panOffsetTarget.y,
			_trackedPivotTarget.z + _panOffsetTarget.z
		};
		SeedPoseFromLiveRay(a_livePos, liveYaw, livePitch, retainedPivot, _panOffset);

		// Preserve retained orbit framing targets; wrap target azimuth onto the shortest arc from liveYaw.
		_targetAzimuth = _azimuth + std::remainder(_targetAzimuth - _azimuth, kTwoPi);
		_filteredAzimuth = _targetAzimuth;
		_filteredElevation = _targetElevation;
		_inputAngSpeed = 0.0f;

		_velAzimuth = 0.0f;
		_velElevation = 0.0f;
		_velRadius = 0.0f;
		_velTrackedPivot = {};
		_velPanOffset = {};

		_angleReframing = true;
		_zoomReframing = true;
		_pivotReframing = true;
		_focusTransitioning = false;
	}

	OrbitPose OrbitCamera::Step(float a_dt, const OrbitInput& a_input, OrbitCollisionProbe a_probe, void* a_probeData)
	{
		const float dt = std::isfinite(a_dt) ? std::clamp(a_dt, 0.0f, 0.1f) : 0.0f;
		const float mouseDx = SanitizeFinite(a_input.mouseDx);
		const float mouseDy = SanitizeFinite(a_input.mouseDy);
		const float mouseWheel = SanitizeFinite(a_input.mouseWheel);
		const float padRightX = SanitizeFinite(a_input.padRightX);
		const float padRightY = SanitizeFinite(a_input.padRightY);
		const float padLeftX = SanitizeFinite(a_input.padLeftX);
		const float padLeftY = SanitizeFinite(a_input.padLeftY);
		const float padHeight = SanitizeFinite(a_input.padHeight);
		const float padZoom = SanitizeFinite(a_input.padZoom);
		const float focusHeightDelta = SanitizeFinite(a_input.focusHeightDelta);

		// 1. Update live floor, bone-locked focus controls (W/S height, A/D actor focus, recenter),
		//    and live bone-centroid tracking.
		if (a_input.hasLiveFloorZ && std::isfinite(a_input.liveFloorZ)) {
			const float targetFloorZ = a_input.liveFloorZ + _cfg.floorMargin;
			if (dt > 0.0f) {
				const float alpha = 1.0f - std::exp(-dt / 0.25f);
				_floorZ += (targetFloorZ - _floorZ) * alpha;
			} else {
				_floorZ = targetFloorZ;
			}
		}

		bool focusChangedThisStep = false;
		const float heightInput = std::clamp(focusHeightDelta + padHeight, -1.0f, 1.0f);
		if (a_input.recenterFraming) {
			const float defaultT = std::clamp(_cfg.defaultFocusBodyT, 0.0f, 1.0f);
			if (_focusActorId != 0 || std::abs(_focusBodyT - defaultT) > 1e-4f) {
				focusChangedThisStep = true;
			}
			_focusActorId = 0;
			_focusBodyT = defaultT;
			_panOffsetTarget = {};
		} else {
			if (a_input.actorFocusStep != 0 &&
				StepActorFocusTarget(a_input.actors, a_input.actorCount, _azimuth, _focusBodyT,
					_cfg.focusActorMinSpan, a_input.actorFocusStep, _focusActorId)) {
				_panOffsetTarget = {};  // clear stale screen-space offset so the new actor centers cleanly
				_userSteered = true;
				focusChangedThisStep = true;
			}
			if (heightInput != 0.0f && dt > 0.0f) {
				const float nextT = std::clamp(_focusBodyT + heightInput * _cfg.focusHeightSpeed * dt, 0.0f, 1.0f);
				if (std::abs(nextT - _focusBodyT) > 1e-5f) {
					_focusBodyT = nextT;
					_userSteered = true;
					focusChangedThisStep = true;
				}
			}
		}
		if (focusChangedThisStep) {
			_focusTransitioning = true;
			_pivotReframing = false;
		}

		Vec3 rawFocus{};
		bool hasRawFocus = ResolveFocusAnchor(a_input.actors, a_input.actorCount, _focusActorId, _focusBodyT, rawFocus);
		if (!hasRawFocus && a_input.hasLiveCentroid && IsFiniteVec(a_input.liveCentroid)) {
			rawFocus = a_input.liveCentroid;
			hasRawFocus = true;
		}
		if (hasRawFocus) {
			rawFocus.z = std::max(rawFocus.z, _floorZ + 0.10f);
			if (_focusTransitioning) {
				// Active user focus shifts bypass the 4 cm breathing deadzone for immediate response.
				_trackedLeash = rawFocus;
				_trackedPivotTarget = rawFocus;
			} else {
				const float dx = rawFocus.x - _trackedLeash.x;
				const float dy = rawFocus.y - _trackedLeash.y;
				const float dz = rawFocus.z - _trackedLeash.z;
				const float distSq = dx * dx + dy * dy + dz * dz;
				if (distSq > _cfg.trackDeadzone * _cfg.trackDeadzone) {
					const float dist = std::sqrt(distSq);
					const float pull = (dist - _cfg.trackDeadzone) / dist;
					_trackedLeash.x += dx * pull;
					_trackedLeash.y += dy * pull;
					_trackedLeash.z += dz * pull;
				}
				_trackedPivotTarget = _trackedLeash;
			}
		}

		// 2. Shape right-stick input (radial deadzone + power curve + sustained full-deflection boost).
		float stickYaw = 0.0f;
		float stickPitch = 0.0f;
		if (padRightX != 0.0f || padRightY != 0.0f) {
			const float r = std::hypot(padRightX, padRightY);
			if (r > _cfg.padStickDeadzone) {
				const float mag = std::clamp((r - _cfg.padStickDeadzone) / (1.0f - _cfg.padStickDeadzone), 0.0f, 1.0f);
				if (mag >= _cfg.padBoostThreshold) {
					_padBoostTime = std::min(_padBoostTime + dt, _cfg.padBoostRampSecs);
				} else {
					_padBoostTime = std::max(_padBoostTime - dt * 3.0f, 0.0f);
				}
				const float boostT = (_cfg.padBoostRampSecs > 1e-4f) ? (_padBoostTime / _cfg.padBoostRampSecs) : 0.0f;
				const float boost = 1.0f + (_cfg.padBoostMaxScale - 1.0f) * boostT;
				const float curved = std::pow(mag, _cfg.padStickExponent) * boost;
				stickYaw = (padRightX / r) * curved;
				stickPitch = (padRightY / r) * curved;
			} else {
				_padBoostTime = 0.0f;
			}
		} else {
			_padBoostTime = 0.0f;
		}

		// 3. Apply mouse (when not holding RMB pan) + right-stick orbit steering.
		const float sensScale = std::isfinite(a_input.mouseSensScale)
			? std::clamp(a_input.mouseSensScale, 0.2f, 4.0f)
			: 1.0f;
		const float orbitMouseDx = a_input.mousePanHeld ? 0.0f : mouseDx;
		const float orbitMouseDy = a_input.mousePanHeld ? 0.0f : mouseDy;
		const bool  hasAngleInput =
			orbitMouseDx != 0.0f || orbitMouseDy != 0.0f || stickYaw != 0.0f || stickPitch != 0.0f;
		float stepAngDelta = 0.0f;
		if (hasAngleInput) {
			_userSteered = true;
			if (_angleReframing) {
				// Claim ownership right at the rendered pose so interrupting a swoop never yanks the view.
				_targetAzimuth = _azimuth;
				_targetElevation = _elevation;
				_filteredAzimuth = _azimuth;
				_filteredElevation = _elevation;
				_velAzimuth *= 0.25f;
				_velElevation *= 0.25f;
				_angleReframing = false;
			}
			const float userSens = std::clamp(_cfg.userSensitivity, 0.25f, 3.0f);
			const float yawSens = _cfg.baseYawSens * sensScale * userSens;
			const float pitchSens = yawSens * _cfg.pitchSensRatio;

			const float dAz = -(orbitMouseDx * yawSens + stickYaw * _cfg.padStickYawSpeed * userSens * dt);
			float       dElev = orbitMouseDy * pitchSens - stickPitch * _cfg.padStickPitchSpeed * userSens * dt;
			if (a_input.invertY) {
				dElev = -dElev;
			}
			dElev = ApplyPoleCushion(_targetElevation, dElev, _cfg.elevMin, _cfg.elevMax,
				_cfg.poleCushionBand, _cfg.poleMinScale);
			_targetAzimuth += dAz;
			_targetElevation = std::clamp(_targetElevation + dElev, _cfg.elevMin, _cfg.elevMax);
			stepAngDelta = std::hypot(dAz, dElev);
		}

		// Velocity-adaptive 1st-order input pre-filter (1-Euro principle): melts hand micro-tremors
		// during slow adjustments while opening to 1:1 during deliberate sweeps. Strictly convex -> zero overshoot.
		if (dt > 0.0f) {
			const float instSpeed = stepAngDelta / dt;
			const float speedAlpha = (_cfg.inputSpeedDecay > 1e-4f)
				? (1.0f - std::exp(-dt / _cfg.inputSpeedDecay))
				: 1.0f;
			_inputAngSpeed += (instSpeed - _inputAngSpeed) * speedAlpha;

			if (_angleReframing) {
				_filteredAzimuth = _targetAzimuth;
				_filteredElevation = _targetElevation;
			} else {
				const float fastBlend = SmoothStep(_cfg.inputSpeedLow, _cfg.inputSpeedHigh, _inputAngSpeed);
				const float inputTau = _cfg.inputFilterSlowTime * (1.0f - fastBlend);
				const float inputAlpha = (inputTau > 1e-4f) ? (1.0f - std::exp(-dt / inputTau)) : 1.0f;
				_filteredAzimuth += (_targetAzimuth - _filteredAzimuth) * inputAlpha;
				_filteredElevation += (_targetElevation - _filteredElevation) * inputAlpha;
			}
		}

		// 4. Apply multiplicative zoom (mouse wheel + gamepad shoulders).
		const bool hasZoomInput = mouseWheel != 0.0f || padZoom != 0.0f;
		if (hasZoomInput) {
			_userSteered = true;
			if (_zoomReframing) {
				_targetRadius = _radius;
				_velRadius *= 0.25f;
				_zoomReframing = false;
			}
			// If wall collision pulled the camera closer than _targetRadius, zooming IN should respond
			// on the very first scroll notch instead of eating dead notches above the wall distance.
			const bool zoomingIn = mouseWheel > 0.0f || padZoom > 0.0f;
			if (zoomingIn && _wallClamped && _collisionRadius < _targetRadius - 0.10f) {
				_targetRadius = std::max(_collisionRadius, _cfg.minRadius);
				_radius = std::min(_radius, _targetRadius);
				_velRadius = 0.0f;
			}
			if (mouseWheel != 0.0f) {
				_targetRadius *= std::pow(_cfg.wheelZoomFactor, mouseWheel);
			}
			if (padZoom != 0.0f) {
				_targetRadius *= std::exp(-padZoom * _cfg.padZoomRate * dt);
			}
			_targetRadius = std::clamp(_targetRadius, _cfg.minRadius, _cfg.maxRadius);
		}

		// 5. Apply screen-space framing drag (Hold-RMB mouse drag + gamepad left stick),
		//    softly leashed around the active focus anchor so the orbit never drifts into empty space.
		if (!a_input.recenterFraming) {
			float panRightMeters = 0.0f;
			float panUpMeters = 0.0f;
			if (a_input.mousePanHeld && (mouseDx != 0.0f || mouseDy != 0.0f)) {
				const float userSens = std::clamp(_cfg.userSensitivity, 0.25f, 3.0f);
				const float panScale = _radius * _cfg.baseYawSens * sensScale * userSens * _cfg.rmbPanGain;
				panRightMeters += mouseDx * panScale;
				panUpMeters += (-mouseDy) * panScale;  // screen-up: mouse up shifts framing up
			}
			if ((padLeftX != 0.0f || padLeftY != 0.0f) && dt > 0.0f) {
				const float r = std::hypot(padLeftX, padLeftY);
				if (r > _cfg.panDeadzone) {
					const float mag = std::clamp((r - _cfg.panDeadzone) / (1.0f - _cfg.panDeadzone), 0.0f, 1.0f);
					const float radiusScale = std::clamp(_radius / std::max(_cfg.defaultRadius, 0.5f), 0.45f, 1.8f);
					const float step = _cfg.padPanSpeed * radiusScale * dt;
					panRightMeters += (padLeftX / r) * mag * step;
					panUpMeters += (padLeftY / r) * mag * step;
				}
			}
			if (panRightMeters != 0.0f || panUpMeters != 0.0f) {
				_userSteered = true;
				const float ca = std::cos(_azimuth);
				const float sa = std::sin(_azimuth);
				const float ce = std::cos(_elevation);
				const float se = std::sin(_elevation);
				const Vec3  camRight{ ca, sa, 0.0f };
				const Vec3  camUp{ -sa * se, ca * se, ce };
				Vec3        delta{
					camRight.x * panRightMeters + camUp.x * panUpMeters,
					camRight.y * panRightMeters + camUp.y * panUpMeters,
					camRight.z * panRightMeters + camUp.z * panUpMeters
				};

				const float maxR = std::max(_cfg.maxPanRadius, 0.05f);
				const float curLen = Length(_panOffsetTarget);
				if (_cfg.panCushionBand > 1e-4f && curLen > maxR - _cfg.panCushionBand && curLen > 1e-4f) {
					const float invLen = 1.0f / curLen;
					const Vec3  radDir{ _panOffsetTarget.x * invLen, _panOffsetTarget.y * invLen, _panOffsetTarget.z * invLen };
					const float outward = delta.x * radDir.x + delta.y * radDir.y + delta.z * radDir.z;
					if (outward > 0.0f) {
						const float t = std::clamp((maxR - curLen) / _cfg.panCushionBand, 0.0f, 1.0f);
						const float scale = 0.15f + 0.85f * t;
						const float drop = outward * (1.0f - scale);
						delta.x -= radDir.x * drop;
						delta.y -= radDir.y * drop;
						delta.z -= radDir.z * drop;
					}
				}

				_panOffsetTarget.x += delta.x;
				_panOffsetTarget.y += delta.y;
				_panOffsetTarget.z += delta.z;

				const float nextLen = Length(_panOffsetTarget);
				if (nextLen > maxR && nextLen > 1e-4f) {
					const float clampScale = maxR / nextLen;
					_panOffsetTarget.x *= clampScale;
					_panOffsetTarget.y *= clampScale;
					_panOffsetTarget.z *= clampScale;
				}
				const float minPanZ = (_floorZ + 0.05f) - _trackedPivotTarget.z;
				if (_panOffsetTarget.z < minPanZ) {
					_panOffsetTarget.z = minPanZ;
				}
			}
		}

		// 6. Step critically damped springs.
		const float angleTau = _angleReframing ? _cfg.reframeSmoothTime : _cfg.angleSmoothTime;
		const float zoomTau = _zoomReframing ? _cfg.reframeSmoothTime : _cfg.zoomSmoothTime;
		const float pivotTau = _pivotReframing
			? _cfg.reframeSmoothTime
			: (_focusTransitioning ? _cfg.focusSmoothTime : _cfg.trackSmoothTime);

		SmoothDampPair(_azimuth, _velAzimuth, _filteredAzimuth, _elevation, _velElevation, _filteredElevation, angleTau, dt);
		SmoothDamp(_radius, _velRadius, _targetRadius, zoomTau, dt);
		SmoothDampVec3(_trackedPivot, _velTrackedPivot, _trackedPivotTarget, pivotTau, dt);
		SmoothDampVec3(_panOffset, _velPanOffset, _panOffsetTarget, _cfg.panSmoothTime, dt);

		if (_angleReframing &&
			std::abs(_targetAzimuth - _azimuth) < 0.005f &&
			std::abs(_targetElevation - _elevation) < 0.005f &&
			std::abs(_velAzimuth) < 0.02f &&
			std::abs(_velElevation) < 0.02f) {
			_angleReframing = false;
		}
		if (_zoomReframing &&
			std::abs(_targetRadius - _radius) < 0.02f &&
			std::abs(_velRadius) < 0.05f) {
			_zoomReframing = false;
		}
		if (_pivotReframing && DistanceSqr(_trackedPivot, _trackedPivotTarget) < 0.03f * 0.03f) {
			_pivotReframing = false;
		}
		if (_focusTransitioning && heightInput == 0.0f && !a_input.recenterFraming &&
			DistanceSqr(_trackedPivot, _trackedPivotTarget) < 0.015f * 0.015f) {
			_focusTransitioning = false;
		}

		return ComputePose(dt, a_probe, a_probeData);
	}

	OrbitPose OrbitCamera::ComputePose(float a_dt, OrbitCollisionProbe a_probe, void* a_probeData)
	{
		Vec3 pivot{
			_trackedPivot.x + _panOffset.x,
			_trackedPivot.y + _panOffset.y,
			_trackedPivot.z + _panOffset.z
		};

		// Keep Hold-RMB framing offset from sliding the pivot itself through walls or ceilings.
		if (a_probe && a_dt > 0.0f) {
			const float panLenSq = LengthSqr(_panOffset);
			if (panLenSq > 0.05f * 0.05f) {
				const float panLen = std::sqrt(panLenSq);
				const float clearPan = a_probe(_trackedPivot, pivot, _cfg.collisionSphereRadius * 0.75f, a_probeData);
				if (std::isfinite(clearPan) && clearPan < panLen) {
					const float scale = std::clamp(clearPan / panLen, 0.0f, 1.0f);
					pivot = {
						_trackedPivot.x + _panOffset.x * scale,
						_trackedPivot.y + _panOffset.y * scale,
						_trackedPivot.z + _panOffset.z * scale
					};
					// Softly pull panTarget back to the wall boundary so releasing RMB doesn't push against it.
					const float targetLen = Length(_panOffsetTarget);
					if (targetLen > clearPan && targetLen > 1e-4f) {
						const float tScale = std::clamp(clearPan / targetLen, 0.0f, 1.0f);
						_panOffsetTarget.x *= tScale;
						_panOffsetTarget.y *= tScale;
						_panOffsetTarget.z *= tScale;
					}
				}
			}
		}

		const Vec3 fwd = OrbitLookDirection(_azimuth, -_elevation);

		// Smooth floor grazing: when tilting below horizontal near the ground, softly compress
		// radius along the look ray so the camera glides above the floor without a pitch kink.
		float unobstructedRadius = _radius;
		if (_elevation < -1e-4f) {
			const float sinDown = fwd.z;  // sin(-_elevation) == -sin(_elevation)
			const float clearance = std::max(0.0f, pivot.z - _floorZ);
			const float floorRayLimit = clearance / sinDown;
			const float softRadius = SmoothMin(_radius, floorRayLimit, _cfg.floorSoftMargin);
			unobstructedRadius = std::clamp(softRadius, std::min(_cfg.minFloorRadius, _radius), _radius);
		}

		// Asymmetric wall & ceiling collision: fast pull-in on contact, gentle pop-back once clear.
		float effectiveRadius = unobstructedRadius;
		if (a_probe && a_dt > 0.0f) {
			const Vec3 desiredPos{
				pivot.x - fwd.x * unobstructedRadius,
				pivot.y - fwd.y * unobstructedRadius,
				std::max(pivot.z - fwd.z * unobstructedRadius, _floorZ)
			};
			const float rawClear = a_probe(pivot, desiredPos, _cfg.collisionSphereRadius, a_probeData);
			const float minColR = std::min(_cfg.minCollisionRadius, unobstructedRadius);
			const float targetColR = std::isfinite(rawClear)
				? std::clamp(rawClear, minColR, unobstructedRadius)
				: unobstructedRadius;

			_wallClamped = targetColR < unobstructedRadius - 0.02f;

			// Never allow _collisionRadius to lag above unobstructedRadius when the user zooms in.
			if (_collisionRadius > unobstructedRadius) {
				_collisionRadius = unobstructedRadius;
				if (_velCollisionRadius > 0.0f) {
					_velCollisionRadius = 0.0f;
				}
			}

			if (targetColR < _collisionRadius) {
				// Pulling IN: zero outward velocity immediately and pull in snappily.
				if (_velCollisionRadius > 0.0f) {
					_velCollisionRadius = 0.0f;
				}
				SmoothDamp(_collisionRadius, _velCollisionRadius, targetColR, _cfg.collisionPullInTime, a_dt);
				// Hard near-clip backstop: even on a rapid whip-pan behind a wall, stay outside the wall surface.
				const float maxSafeR = std::min(unobstructedRadius, targetColR + _cfg.collisionSphereRadius * 0.40f);
				if (_collisionRadius > maxSafeR) {
					_collisionRadius = maxSafeR;
				}
			} else if (targetColR > _collisionRadius) {
				// Popping BACK OUT: zero inward velocity and glide out gently.
				if (_velCollisionRadius < 0.0f) {
					_velCollisionRadius = 0.0f;
				}
				SmoothDamp(_collisionRadius, _velCollisionRadius, targetColR, _cfg.collisionPopBackTime, a_dt);
				if (!_wallClamped && std::abs(unobstructedRadius - _collisionRadius) < 0.004f) {
					_collisionRadius = unobstructedRadius;
					_velCollisionRadius = 0.0f;
				}
			}
			effectiveRadius = std::clamp(_collisionRadius, minColR, unobstructedRadius);
		} else {
			_collisionRadius = unobstructedRadius;
			_velCollisionRadius = 0.0f;
			_wallClamped = false;
		}

		Vec3 pos{
			pivot.x - fwd.x * effectiveRadius,
			pivot.y - fwd.y * effectiveRadius,
			pivot.z - fwd.z * effectiveRadius
		};
		// Hard backstop in case the pivot sits right on the floor plane.
		bool floorClamped = false;
		if (pos.z < _floorZ) {
			pos.z = _floorZ;
			floorClamped = true;
		}

		OrbitPose pose;
		pose.position = pos;
		pose.pivot = pivot;
		if (!floorClamped) {
			pose.effectiveRadius = effectiveRadius;
			pose.forward = fwd;
			pose.yaw = _azimuth;
			pose.pitch = -_elevation;
		} else {
			const float dx = pivot.x - pos.x;
			const float dy = pivot.y - pos.y;
			const float dz = pivot.z - pos.z;
			const float aimLen = std::sqrt(dx * dx + dy * dy + dz * dz);
			pose.effectiveRadius = aimLen;
			if (aimLen > 1e-4f) {
				pose.forward = { dx / aimLen, dy / aimLen, dz / aimLen };
				pose.yaw = std::atan2(-dx, dy);
				pose.pitch = std::atan2(dz, std::hypot(dx, dy));
			} else {
				pose.forward = fwd;
				pose.yaw = _azimuth;
				pose.pitch = -_elevation;
			}
		}
		return pose;
	}
}
