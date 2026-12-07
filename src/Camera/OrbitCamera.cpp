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

		float Distance(const Vec3& a_a, const Vec3& a_b)
		{
			const float dx = a_a.x - a_b.x;
			const float dy = a_a.y - a_b.y;
			const float dz = a_a.z - a_b.z;
			return std::sqrt(dx * dx + dy * dy + dz * dz);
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

		void SmoothDampVec3(Vec3& a_cur, Vec3& a_vel, const Vec3& a_target, float a_smoothTime, float a_dt)
		{
			SmoothDamp(a_cur.x, a_vel.x, a_target.x, a_smoothTime, a_dt);
			SmoothDamp(a_cur.y, a_vel.y, a_target.y, a_smoothTime, a_dt);
			SmoothDamp(a_cur.z, a_vel.z, a_target.z, a_smoothTime, a_dt);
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

	OrbitCamera::OrbitCamera(OrbitConfig a_config) :
		_cfg(a_config),
		_radius(a_config.defaultRadius),
		_targetRadius(a_config.defaultRadius)
	{}

	void OrbitCamera::Reset()
	{
		_azimuth = 0.0f;
		_elevation = _cfg.defaultElevation;
		_radius = _cfg.defaultRadius;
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
		_userSteered = false;
		_angleReframing = false;
		_zoomReframing = false;
		_pivotReframing = false;
	}

	void OrbitCamera::Enter(const OrbitEnterSeed& a_seed)
	{
		const float newFloorZ = a_seed.castFloorZ + _cfg.floorMargin;
		Vec3        targetCentroid = IsFiniteVec(a_seed.castCentroid) ? a_seed.castCentroid : Vec3{
			a_seed.fallbackOrigin.x, a_seed.fallbackOrigin.y, a_seed.fallbackOrigin.z + 1.0f
		};
		targetCentroid.z = std::max(targetCentroid.z, newFloorZ + 0.10f);

		// Determine if we have a usable live camera pose for seamless entry.
		bool  useLiveCamera = false;
		Vec3  liveFwd{};
		float liveYaw = a_seed.fallbackHeading;
		if (!a_seed.alreadyActive && a_seed.hasLiveCamera &&
			IsFiniteVec(a_seed.liveCameraPos) && IsFiniteVec(a_seed.liveCameraFwd)) {
			const float flen = std::sqrt(
				a_seed.liveCameraFwd.x * a_seed.liveCameraFwd.x +
				a_seed.liveCameraFwd.y * a_seed.liveCameraFwd.y +
				a_seed.liveCameraFwd.z * a_seed.liveCameraFwd.z);
			const float camDist = Distance(a_seed.liveCameraPos, targetCentroid);
			if (flen > 1e-4f && camDist <= 25.0f) {
				liveFwd = { a_seed.liveCameraFwd.x / flen, a_seed.liveCameraFwd.y / flen, a_seed.liveCameraFwd.z / flen };
				const float hlen = std::hypot(liveFwd.x, liveFwd.y);
				if (hlen > 1e-3f) {
					liveYaw = std::atan2(-liveFwd.x, liveFwd.y);
				}
				useLiveCamera = true;
			}
		}

		// Compute side-on cast framing target (nearest the player's current view direction).
		const float refYaw = a_seed.alreadyActive ? _azimuth : (useLiveCamera ? liveYaw : a_seed.fallbackHeading);
		float       desiredAzimuth = refYaw;
		if (a_seed.hasLongAxis) {
			const float lenSq = a_seed.longAxisX * a_seed.longAxisX + a_seed.longAxisY * a_seed.longAxisY;
			if (lenSq > _cfg.axisMinSq) {
				const float axisYaw = std::atan2(-a_seed.longAxisX, a_seed.longAxisY);
				const float side1 = axisYaw + 0.5f * kPi;
				const float side2 = axisYaw - 0.5f * kPi;
				desiredAzimuth = (AngularGap(side1, refYaw) <= AngularGap(side2, refYaw)) ? side1 : side2;
			}
		}
		const float desiredRadius = std::clamp(
			std::max(_cfg.defaultRadius, a_seed.castSpread * _cfg.frameFitFactor),
			_cfg.minRadius, _cfg.maxRadius);
		const float desiredElevation = std::clamp(_cfg.defaultElevation, _cfg.elevMin, _cfg.elevMax);

		if (a_seed.alreadyActive) {
			const float jumpDist = Distance(targetCentroid, _trackedPivotTarget);
			_floorZ = newFloorZ;

			if (_userSteered && jumpDist <= _cfg.recastTeleportDist) {
				// Preserve the player's chosen orbit angle, zoom, and pan across pose/node transitions.
				// Let the deadzoned bone-centroid tracker smoothly glide the pivot to the new pose height.
				_trackedLeash = targetCentroid;
				_trackedPivotTarget = targetCentroid;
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
				_userSteered = false;
			}
			_angleReframing = true;
			_zoomReframing = true;
			_pivotReframing = true;
			return;
		}

		// Fresh enter: zero transient velocities and pan offsets.
		_velAzimuth = 0.0f;
		_velElevation = 0.0f;
		_velRadius = 0.0f;
		_velTrackedPivot = {};
		_panOffset = {};
		_panOffsetTarget = {};
		_velPanOffset = {};
		_padBoostTime = 0.0f;
		_userSteered = false;
		_floorZ = newFloorZ;

		if (useLiveCamera) {
			const float rawDist = Distance(a_seed.liveCameraPos, targetCentroid);
			const float startRadius = std::clamp(rawDist, _cfg.minRadius, _cfg.maxRadius);
			// Place the starting pivot along the live camera ray so frame 0 matches liveCameraPos & liveFwd.
			_trackedPivot = {
				a_seed.liveCameraPos.x + liveFwd.x * startRadius,
				a_seed.liveCameraPos.y + liveFwd.y * startRadius,
				a_seed.liveCameraPos.z + liveFwd.z * startRadius
			};
			_azimuth = liveYaw;
			_elevation = std::clamp(-std::asin(std::clamp(liveFwd.z, -0.999f, 0.999f)), _cfg.elevMin, _cfg.elevMax);
			_radius = startRadius;
		} else {
			_azimuth = a_seed.fallbackHeading;
			_elevation = desiredElevation;
			_radius = _cfg.defaultRadius;
			_trackedPivot = {
				a_seed.fallbackOrigin.x,
				a_seed.fallbackOrigin.y,
				std::max(a_seed.fallbackOrigin.z + 1.0f, newFloorZ + 0.10f)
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

	OrbitPose OrbitCamera::Step(float a_dt, const OrbitInput& a_input)
	{
		const float dt = std::isfinite(a_dt) ? std::clamp(a_dt, 0.0f, 0.1f) : 0.0f;

		// 1. Update live floor and deadzoned cast-centroid target.
		if (a_input.hasLiveFloorZ && std::isfinite(a_input.liveFloorZ)) {
			const float targetFloorZ = a_input.liveFloorZ + _cfg.floorMargin;
			if (dt > 0.0f) {
				const float alpha = 1.0f - std::exp(-dt / 0.25f);
				_floorZ += (targetFloorZ - _floorZ) * alpha;
			} else {
				_floorZ = targetFloorZ;
			}
		}

		if (a_input.hasLiveCentroid && IsFiniteVec(a_input.liveCentroid)) {
			Vec3 raw = a_input.liveCentroid;
			raw.z = std::max(raw.z, _floorZ + 0.10f);
			const float dx = raw.x - _trackedLeash.x;
			const float dy = raw.y - _trackedLeash.y;
			const float dz = raw.z - _trackedLeash.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (dist > _cfg.trackDeadzone) {
				const float pull = (dist - _cfg.trackDeadzone) / dist;
				_trackedLeash.x += dx * pull;
				_trackedLeash.y += dy * pull;
				_trackedLeash.z += dz * pull;
			}
			_trackedPivotTarget = _trackedLeash;
		}

		// 2. Shape right-stick input (radial deadzone + power curve + sustained full-deflection boost).
		float stickYaw = 0.0f;
		float stickPitch = 0.0f;
		{
			const float r = std::hypot(a_input.padRightX, a_input.padRightY);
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
				stickYaw = (a_input.padRightX / r) * curved;
				stickPitch = (a_input.padRightY / r) * curved;
			} else {
				_padBoostTime = 0.0f;
			}
		}

		// 3. Apply mouse + right-stick orbit steering.
		const bool hasAngleInput =
			a_input.mouseDx != 0.0f || a_input.mouseDy != 0.0f || stickYaw != 0.0f || stickPitch != 0.0f;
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
			const float sensScale = std::isfinite(a_input.mouseSensScale)
				? std::clamp(a_input.mouseSensScale, 0.2f, 4.0f)
				: 1.0f;
			const float yawSens = _cfg.baseYawSens * sensScale;
			const float pitchSens = yawSens * _cfg.pitchSensRatio;

			const float dAz = -(a_input.mouseDx * yawSens + stickYaw * _cfg.padStickYawSpeed * dt);
			float       dElev = a_input.mouseDy * pitchSens - stickPitch * _cfg.padStickPitchSpeed * dt;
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
		const bool hasZoomInput = a_input.mouseWheel != 0.0f || a_input.padZoom != 0.0f;
		if (hasZoomInput) {
			_userSteered = true;
			if (_zoomReframing) {
				_targetRadius = _radius;
				_velRadius *= 0.25f;
				_zoomReframing = false;
			}
			if (a_input.mouseWheel != 0.0f) {
				_targetRadius *= std::pow(_cfg.wheelZoomFactor, a_input.mouseWheel);
			}
			if (a_input.padZoom != 0.0f) {
				_targetRadius *= std::exp(-a_input.padZoom * _cfg.padZoomRate * dt);
			}
			_targetRadius = std::clamp(_targetRadius, _cfg.minRadius, _cfg.maxRadius);
		}

		// 5. Apply additive manual pan offset (WASD + left stick + vertical triggers + recenter).
		float panF = a_input.keyPanForward;
		float panR = a_input.keyPanRight;
		{
			const float r = std::hypot(a_input.padLeftX, a_input.padLeftY);
			if (r > _cfg.panDeadzone) {
				const float mag = std::clamp((r - _cfg.panDeadzone) / (1.0f - _cfg.panDeadzone), 0.0f, 1.0f);
				panR += (a_input.padLeftX / r) * mag;
				panF += (a_input.padLeftY / r) * mag;
			}
		}
		const float panLen = std::hypot(panF, panR);
		if (panLen > 1.0f) {
			panF /= panLen;
			panR /= panLen;
		}
		const float lift = std::clamp(a_input.padLift, -1.0f, 1.0f);

		if (a_input.recenterPan) {
			_panOffsetTarget = {};
		} else if (panF != 0.0f || panR != 0.0f || lift != 0.0f) {
			_userSteered = true;
			const float radiusScale = std::clamp(_radius / std::max(_cfg.defaultRadius, 0.5f), 0.45f, 1.8f);
			const float horizStep = _cfg.panSpeed * radiusScale * dt;
			const float ch = std::cos(_azimuth);
			const float sh = std::sin(_azimuth);
			_panOffsetTarget.x += (-sh * panF + ch * panR) * horizStep;
			_panOffsetTarget.y += (ch * panF + sh * panR) * horizStep;
			_panOffsetTarget.z += lift * _cfg.liftSpeed * dt;
			const float minPanZ = (_floorZ + 0.05f) - _trackedPivotTarget.z;
			if (_panOffsetTarget.z < minPanZ) {
				_panOffsetTarget.z = minPanZ;
			}
		}

		// 6. Step critically damped springs.
		const float angleTau = _angleReframing ? _cfg.reframeSmoothTime : _cfg.angleSmoothTime;
		const float zoomTau = _zoomReframing ? _cfg.reframeSmoothTime : _cfg.zoomSmoothTime;
		const float pivotTau = _pivotReframing ? _cfg.reframeSmoothTime : _cfg.trackSmoothTime;

		SmoothDamp(_azimuth, _velAzimuth, _filteredAzimuth, angleTau, dt);
		SmoothDamp(_elevation, _velElevation, _filteredElevation, angleTau, dt);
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
		if (_pivotReframing && Distance(_trackedPivot, _trackedPivotTarget) < 0.03f) {
			_pivotReframing = false;
		}

		return ComputePose();
	}

	OrbitPose OrbitCamera::ComputePose() const
	{
		const Vec3 pivot{
			_trackedPivot.x + _panOffset.x,
			_trackedPivot.y + _panOffset.y,
			_trackedPivot.z + _panOffset.z
		};
		const Vec3 fwd = OrbitLookDirection(_azimuth, -_elevation);

		// Smooth floor grazing: when tilting below horizontal near the ground, softly compress
		// radius along the look ray so the camera glides above the floor without a pitch kink.
		float effectiveRadius = _radius;
		if (_elevation < -1e-4f) {
			const float sinDown = -std::sin(_elevation);
			const float clearance = std::max(0.0f, pivot.z - _floorZ);
			const float floorRayLimit = clearance / sinDown;
			const float softRadius = SmoothMin(_radius, floorRayLimit, _cfg.floorSoftMargin);
			effectiveRadius = std::clamp(softRadius, std::min(_cfg.minFloorRadius, _radius), _radius);
		}

		Vec3 pos{
			pivot.x - fwd.x * effectiveRadius,
			pivot.y - fwd.y * effectiveRadius,
			pivot.z - fwd.z * effectiveRadius
		};
		// Hard backstop in case the pivot sits right on the floor plane.
		if (pos.z < _floorZ) {
			pos.z = _floorZ;
		}

		const float dx = pivot.x - pos.x;
		const float dy = pivot.y - pos.y;
		const float dz = pivot.z - pos.z;
		const float aimLen = std::sqrt(dx * dx + dy * dy + dz * dz);

		OrbitPose pose;
		pose.position = pos;
		pose.pivot = pivot;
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
		return pose;
	}
}
