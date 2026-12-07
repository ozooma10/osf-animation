#pragma once

#include <array>
#include <cstdint>

namespace OSF::Camera
{
	inline constexpr std::size_t kMaxOrbitActors = 8;

	struct Vec3
	{
		float x{ 0.0f };
		float y{ 0.0f };
		float z{ 0.0f };
	};

	struct Quat4
	{
		float w{ 1.0f };
		float x{ 0.0f };
		float y{ 0.0f };
		float z{ 0.0f };
	};

	struct OrbitActorAnchor
	{
		std::uint32_t id{ 0 };
		Vec3          hips{};
		Vec3          head{};
		float         feetZ{ 0.0f };
	};

	struct OrbitConfig
	{
		float minRadius{ 0.60f };           // meters (allows close-up framing)
		float maxRadius{ 12.0f };           // meters
		float defaultRadius{ 2.8f };        // meters
		float defaultElevation{ 0.28f };    // radians (~16 deg above pivot)
		float frameFitFactor{ 2.6f };       // radius per meter of horizontal cast spread
		float axisMinSq{ 0.04f };           // < 20 cm = co-located

		float baseYawSens{ 0.0022f };       // rad per raw mouse unit (~Starfield 3rd-person orbit feel)
		float userSensitivity{ 1.0f };      // user multiplier from OSF Settings (scales mouse & right-stick)
		float pitchSensRatio{ 0.78f };      // calmer vertical drag than horizontal
		float wheelZoomFactor{ 0.86f };     // multiplicative radius scale per scroll notch (+ = zoom in)
		float padZoomRate{ 1.15f };         // exp(-rate * dt) for shoulder zoom
		float padStickYawSpeed{ 2.4f };     // rad/s at full stick deflection
		float padStickPitchSpeed{ 1.85f };  // rad/s at full stick deflection
		float padStickDeadzone{ 0.12f };    // radial deadzone on right stick
		float padStickExponent{ 2.0f };     // non-linear precision curve
		float padBoostThreshold{ 0.92f };   // deflection threshold for sustained turn boost
		float padBoostRampSecs{ 0.40f };    // seconds to reach full boost
		float padBoostMaxScale{ 1.35f };    // max boost multiplier at full deflection

		float padPanSpeed{ 1.8f };          // m/s screen-space pan for gamepad left stick at default radius
		float panDeadzone{ 0.14f };         // radial deadzone on left stick
		float rmbPanGain{ 0.65f };          // screen-space RMB drag scale relative to radius * yawSens
		float maxPanRadius{ 1.15f };        // soft leash radius around active focus anchor (meters)
		float panCushionBand{ 0.25f };      // soft resistance zone approaching maxPanRadius

		float defaultFocusBodyT{ 0.35f };   // default hips->head blend (torso/chest)
		float focusHeightSpeed{ 1.15f };    // body-height blend units/sec for W/S and triggers
		float focusActorMinSpan{ 0.05f };   // horizontal projection threshold for screen-relative A/D sorting

		float elevMin{ -1.35f };            // ~-77 deg (looking up)
		float elevMax{ 1.42f };             // ~+81 deg (looking down)
		float poleCushionBand{ 0.18f };     // ~10 deg soft resistance approaching poles
		float poleMinScale{ 0.15f };        // minimum elevation gain right at the pole

		// Critically damped spring time constants (seconds).
		float angleSmoothTime{ 0.050f };    // velvety GTA-style spring (constant -> zero overshoot)
		float inputFilterSlowTime{ 0.032f }; // extra 1st-order micro-jitter filter at low mouse speed
		float inputSpeedLow{ 0.35f };       // rad/s: below this, full micro-jitter filtering
		float inputSpeedHigh{ 2.5f };       // rad/s: above this, input filter opens to 1:1
		float inputSpeedDecay{ 0.08f };     // envelope smoothing for angular input speed
		float reframeSmoothTime{ 0.28f };   // cinematic opening swoop / distant cast reframe
		float zoomSmoothTime{ 0.085f };     // smooth zoom dolly
		float panSmoothTime{ 0.055f };      // crisp screen-space framing drag
		float focusSmoothTime{ 0.12f };     // responsive glide for W/S height and A/D actor focus shifts
		float trackSmoothTime{ 0.35f };     // heavy damping for passive live bone-centroid tracking
		float trackDeadzone{ 0.04f };       // 4 cm spherical leash rejecting idle/breathing wobble

		float floorMargin{ 0.18f };         // meters above actor feet / floor plane
		float floorSoftMargin{ 0.28f };     // smooth radius-compression shoulder near floor
		float minFloorRadius{ 0.35f };      // never collapse camera onto pivot when floor-clamped
		float recastTeleportDist{ 1.5f };   // centroid jump > 1.5 m triggers full reframe

		float collisionSphereRadius{ 0.18f }; // swept-sphere clearance off walls/ceilings (meters)
		float minCollisionRadius{ 0.42f };    // never crush camera into actors on tight hits
		float collisionPullInTime{ 0.028f };  // fast pull-in on wall/ceiling contact (seconds)
		float collisionPopBackTime{ 0.240f }; // gentle glide back out once obstruction clears (seconds)
		float smartSideMinMargin{ 0.35f };    // switch entry side when opposite side has >= 35 cm more room
	};

	// Optional world-geometry swept-sphere query: returns unobstructed distance along (a_pivot -> a_desiredPos),
	// or distance(a_pivot, a_desiredPos) when clear. Kept as a plain function pointer so OrbitCamera stays engine-free.
	using OrbitCollisionProbe = float (*)(const Vec3& a_pivot, const Vec3& a_desiredPos, float a_sphereRadius, void* a_userData);

	struct OrbitEnterSeed
	{
		Vec3  castCentroid{};
		float castFloorZ{ 0.0f };           // feet Z of lowest participant (margin added by solver)
		float castSpread{ 0.0f };           // max horizontal distance from centroid
		bool  hasLongAxis{ false };
		float longAxisX{ 0.0f };
		float longAxisY{ 0.0f };
		float fallbackHeading{ 0.0f };      // player heading (rad)
		Vec3  fallbackOrigin{};             // player feet position when no live camera is available
		bool  hasLiveCamera{ false };       // true when seeded from live cameraRoot
		Vec3  liveCameraPos{};
		Vec3  liveCameraFwd{};
		bool  alreadyActive{ false };       // true when retargeting an active orbit
		std::array<OrbitActorAnchor, kMaxOrbitActors> actors{};
		std::uint8_t actorCount{ 0 };
	};

	struct OrbitInput
	{
		float mouseDx{ 0.0f };
		float mouseDy{ 0.0f };
		float mouseWheel{ 0.0f };           // notches (+ = zoom in)
		float mouseSensScale{ 1.0f };       // normalized Starfield INI sensitivity ratio
		bool  mousePanHeld{ false };        // hold RMB: drag framing in screen space instead of orbiting
		bool  invertY{ false };

		float padRightX{ 0.0f };
		float padRightY{ 0.0f };
		float padLeftX{ 0.0f };             // screen-space horizontal framing
		float padLeftY{ 0.0f };             // screen-space vertical framing
		float padHeight{ 0.0f };            // RT - LT in [-1, 1] -> bone-locked height shift
		float padZoom{ 0.0f };              // RB - LB in [-1, 1]

		float focusHeightDelta{ 0.0f };     // W - S in [-1, 1] -> smooth hips<->face glide
		int   actorFocusStep{ 0 };          // press edge: -1 = A (screen-left actor), +1 = D (screen-right actor)
		bool  recenterFraming{ false };     // R / double-click RMB / L3 -> reset pan, actor focus, and height

		bool  hasLiveCentroid{ false };     // fallback when actors[] is empty
		Vec3  liveCentroid{};
		bool  hasLiveFloorZ{ false };
		float liveFloorZ{ 0.0f };           // feet Z of lowest participant
		std::array<OrbitActorAnchor, kMaxOrbitActors> actors{};
		std::uint8_t actorCount{ 0 };
	};

	struct OrbitPose
	{
		Vec3  position{};
		Vec3  forward{};                    // unit vector from position toward pivot
		Vec3  pivot{};                      // current smoothed look-at center
		float yaw{ 0.0f };                  // FreeFly convention: fwd = (-sin yaw, cos yaw)
		float pitch{ 0.0f };                // + = looking up
		float effectiveRadius{ 0.0f };
	};

	// Exact closed-form critically damped spring step (C1 velocity-continuous, zero overshoot
	// for stationary targets from rest, unconditionally stable for any dt > 0).
	void SmoothDamp(float& a_current, float& a_velocity, float a_target, float a_smoothTime, float a_dt);

	// Free-camera direction convention: forward = (-sin yaw, cos yaw); +pitch tilts up (+Z).
	[[nodiscard]] Vec3 OrbitLookDirection(float a_yaw, float a_pitch);

	// Inverse of OrbitLookDirection: extracts yaw (CCW from +Y) and pitch (+ = up) from a world forward vector.
	// Returns false if a_fwd is non-finite or near-zero. Leaves a_ioYaw unchanged when a_fwd is nearly vertical.
	[[nodiscard]] bool OrbitDirectionToAngles(const Vec3& a_fwd, float& a_ioYaw, float& a_outPitch);

	// Converts OrbitPose (yaw CCW from +Y, +pitch up) to Starfield actor/ThirdPersonState
	// convention (yaw CW from +Y in [0, 2pi), +pitch down clamped to [-1.25, +1.25]).
	void OrbitToStarfieldAngles(float a_orbitYaw, float a_orbitPitch, float& a_outSfYaw, float& a_outSfPitch);

	// Engine-free Hermite smoothstep position + shortest-arc quaternion SLERP used for
	// seamless exit swoops (e.g. orbit -> first-person eye position).
	struct OrbitExitGlide
	{
		bool  active{ false };
		float elapsed{ 0.0f };
		float duration{ 0.32f };
		Vec3  startPos{};
		Quat4 startQuat{};

		void Start(const Vec3& a_startPos, const Quat4& a_startQuat, float a_durationSecs = 0.32f);
		void Cancel();
		// Steps the glide toward a live target pose. Returns true when the glide completes (t >= 1).
		bool Step(float a_dt, const Vec3& a_targetPos, const Quat4& a_targetQuat, Vec3& a_outPos, Quat4& a_outQuat);
	};

	enum class OrbitSmoothingPreset : std::uint8_t
	{
		kSnappy,
		kCinematic,
		kSilky
	};

	enum class OrbitInvertYMode : std::uint8_t
	{
		kGameDefault,
		kNormal,
		kInverted
	};

	struct OrbitUserSettings
	{
		float                sensitivity{ 1.0f };
		OrbitSmoothingPreset smoothing{ OrbitSmoothingPreset::kCinematic };
		float                defaultDistance{ 2.8f };
		bool                 wallCollision{ true };
		bool                 seamlessExit{ true };
		OrbitInvertYMode     invertY{ OrbitInvertYMode::kGameDefault };
	};

	// Engine-free paired-animation orbit solver.
	class OrbitCamera
	{
	public:
		explicit OrbitCamera(OrbitConfig a_config = {});

		void Reset();
		void ApplyUserSettings(const OrbitUserSettings& a_settings);
		void Enter(const OrbitEnterSeed& a_seed, OrbitCollisionProbe a_probe = nullptr, void* a_probeData = nullptr);
		// Seeds current pose from a live world camera (e.g. returning from MMB free-fly) so frame 0
		// matches with zero jump, then glides smoothly back to the retained orbit framing.
		void ResumeFromLivePose(const Vec3& a_livePos, const Vec3& a_liveFwd);
		[[nodiscard]] OrbitPose Step(float a_dt, const OrbitInput& a_input, OrbitCollisionProbe a_probe = nullptr, void* a_probeData = nullptr);

		[[nodiscard]] const OrbitConfig& Config() const { return _cfg; }
		[[nodiscard]] float Azimuth() const { return _azimuth; }
		[[nodiscard]] float Elevation() const { return _elevation; }
		[[nodiscard]] float Radius() const { return _radius; }
		[[nodiscard]] float CollisionRadius() const { return _collisionRadius; }
		[[nodiscard]] bool  IsWallClamped() const { return _wallClamped; }
		[[nodiscard]] float TargetAzimuth() const { return _targetAzimuth; }
		[[nodiscard]] float TargetElevation() const { return _targetElevation; }
		[[nodiscard]] float TargetRadius() const { return _targetRadius; }
		[[nodiscard]] Vec3  TrackedPivot() const { return _trackedPivot; }
		[[nodiscard]] Vec3  PanOffset() const { return _panOffset; }
		[[nodiscard]] float FloorZ() const { return _floorZ; }
		[[nodiscard]] float FocusBodyT() const { return _focusBodyT; }
		[[nodiscard]] std::uint32_t FocusActorId() const { return _focusActorId; }
		[[nodiscard]] bool  UserSteered() const { return _userSteered; }
		[[nodiscard]] bool  IsReframing() const { return _angleReframing || _zoomReframing || _pivotReframing; }

	private:
		void SeedPoseFromLiveRay(const Vec3& a_livePos, float a_liveYaw, float a_livePitch, const Vec3& a_refPivot, const Vec3& a_panOffset);
		[[nodiscard]] OrbitPose ComputePose(float a_dt, OrbitCollisionProbe a_probe, void* a_probeData);

		OrbitConfig _cfg;

		float _azimuth{ 0.0f };
		float _elevation{ 0.0f };
		float _radius{ 2.8f };
		float _collisionRadius{ 2.8f };
		float _velCollisionRadius{ 0.0f };
		bool  _wallClamped{ false };
		float _targetAzimuth{ 0.0f };
		float _targetElevation{ 0.0f };
		float _filteredAzimuth{ 0.0f };
		float _filteredElevation{ 0.0f };
		float _inputAngSpeed{ 0.0f };
		float _targetRadius{ 2.8f };
		float _velAzimuth{ 0.0f };
		float _velElevation{ 0.0f };
		float _velRadius{ 0.0f };

		Vec3  _trackedPivot{};
		Vec3  _trackedLeash{};
		Vec3  _trackedPivotTarget{};
		Vec3  _velTrackedPivot{};

		Vec3  _panOffset{};
		Vec3  _panOffsetTarget{};
		Vec3  _velPanOffset{};

		float         _floorZ{ 0.0f };
		float         _padBoostTime{ 0.0f };
		float         _focusBodyT{ 0.35f };         // [0 = hips, 1 = head]
		std::uint32_t _focusActorId{ 0 };           // 0 = cast center, else locked actor formID

		bool  _userSteered{ false };
		bool  _angleReframing{ false };
		bool  _zoomReframing{ false };
		bool  _pivotReframing{ false };
		bool  _focusTransitioning{ false };
	};
}
