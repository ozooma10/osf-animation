#include "Camera/CameraService.h"

#include "Input/InputService.h"
#include "Player/PlayerInputLockService.h"
#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"

#include <algorithm>
#include <cmath>

namespace OSF::Camera
{
	namespace
	{
		constexpr float         kExitFirstPersonGlideSecs = 0.32f;
		constexpr std::uint64_t kPendingSyncTimeoutMs = 1500ULL;
		constexpr float         kOrbitCenterFwd = 0.5f;  // fallback meters toward partner when no subjects exist
		constexpr float         kOrbitCenterUp = 1.0f;   // fallback torso height (meters)

		float ClampStepDt(std::uint64_t a_nowNs, std::uint64_t& a_ioLastNs)
		{
			const float dt = (a_ioLastNs == 0 || a_nowNs <= a_ioLastNs)
				? 0.0f
				: static_cast<float>(static_cast<double>(a_nowNs - a_ioLastNs) * 1e-9);
			a_ioLastNs = a_nowNs;
			return std::clamp(dt, 0.0f, 0.1f);
		}
	}

	CameraService& CameraService::GetSingleton()
	{
		static CameraService instance;
		return instance;
	}

	void CameraService::SetRawLayoutSupport(bool a_enabled)
	{
		Bridge::SetRawLayoutSupport(a_enabled);
	}

	bool CameraService::RawLayoutSupport() const
	{
		return Bridge::RawLayoutSupport();
	}

	void CameraService::ApplySettings(const OrbitUserSettings& a_settings)
	{
		seamlessExitEnabled.store(a_settings.seamlessExit, std::memory_order_release);
		std::scoped_lock dl{ driveLock };
		userSettings = a_settings;
		orbitCamera.ApplyUserSettings(a_settings);
	}

	bool CameraService::InstallHooks()
	{
		const Bridge::FreeFlyHookCallbacks callbacks{
			.onUpdate = &CameraService::OnFreeFlyUpdate,
			.onGetRotation = &CameraService::OnFreeFlyGetRotation,
			.onGetTranslation = &CameraService::OnFreeFlyGetTranslation,
		};
		return Bridge::InstallFreeFlyHooks(callbacks);
	}

	void CameraService::OnFreeFlyUpdate(void* a_state)
	{
		auto& svc = CameraService::GetSingleton();
		switch (svc.driverMode.load(std::memory_order_acquire)) {
		case DriverMode::kSceneOrbit:
			svc.DriveSceneOrbit(a_state);
			break;
		case DriverMode::kFirstPersonExitGlide:
			svc.DriveExitGlide(a_state);
			break;
		case DriverMode::kNone:
		default:
			break;
		}
	}

	bool CameraService::OnFreeFlyGetRotation(void* a_state, Quat4& a_outQuat)
	{
		auto& svc = CameraService::GetSingleton();
		const auto mode = svc.driverMode.load(std::memory_order_acquire);
		if (mode != DriverMode::kSceneOrbit && mode != DriverMode::kFirstPersonExitGlide) {
			return false;
		}
		return svc.ReadActivePoseRotation(a_state, a_outQuat);
	}

	bool CameraService::OnFreeFlyGetTranslation(void* a_state, Vec3& a_outPos)
	{
		auto& svc = CameraService::GetSingleton();
		const auto mode = svc.driverMode.load(std::memory_order_acquire);
		if (mode != DriverMode::kSceneOrbit && mode != DriverMode::kFirstPersonExitGlide) {
			return false;
		}
		return svc.ReadActivePoseTranslation(a_state, a_outPos);
	}

	bool CameraService::ReadActivePoseRotation(void* a_state, Quat4& a_outQuat)
	{
		OrbitPoseSnapshot snap{};
		if (!publishedPose.Load(snap) || !snap.valid || snap.state != a_state) {
			return false;
		}
		a_outQuat = snap.quat;
		return true;
	}

	bool CameraService::ReadActivePoseTranslation(void* a_state, Vec3& a_outPos)
	{
		OrbitPoseSnapshot snap{};
		if (!publishedPose.Load(snap) || !snap.valid || snap.state != a_state) {
			return false;
		}
		a_outPos = snap.pos;
		return true;
	}

	void CameraService::QueueTask(std::function<void()> a_task)
	{
		const auto epoch = taskEpoch.load(std::memory_order_acquire);
		Util::NativeMainThreadQueue::Post([this, epoch, task = std::move(a_task)]() mutable {
			if (taskEpoch.load(std::memory_order_acquire) == epoch) {
				task();
			}
		});
	}

	void CameraService::CaptureBaselineLocked(RE::PlayerCamera& a_camera)
	{
		if (ownership.baseline.captured) {
			return;
		}
		ownership.baseline = Bridge::CaptureBaselineFromEngine(a_camera);
	}

	void CameraService::ExitNativeFreeCamHardware()
	{
		nativeFreeCamActive.store(false, std::memory_order_release);
		Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
		Bridge::SetNativeFreeCam(false);
		// tfc sets the player AI-driven; toggling off doesn't reliably clear it for a pinned participant.
		Player::PlayerInputLockService::GetSingleton().ClearAIDriven();
	}

	void CameraService::StopOrbitDriver(bool a_captureExitHandback)
	{
		DriverMode cur = driverMode.load(std::memory_order_acquire);
		while (cur == DriverMode::kSceneOrbit || cur == DriverMode::kSceneOrbitPaused) {
			if (driverMode.compare_exchange_weak(cur, DriverMode::kNone, std::memory_order_acq_rel)) {
				Input::InputService::GetSingleton().SetMouseCapture(false);
				std::scoped_lock dl{ driveLock };
				exitHandback = (a_captureExitHandback && cur == DriverMode::kSceneOrbit && lastOrbitPose.valid)
					? lastOrbitPose
					: OrbitPoseSnapshot{};
				ClearLastOrbitPoseLocked();
				castBoneCache.Clear();
				return;
			}
		}
	}

	void CameraService::ReconcilePlayerFreeCamOnSceneRetarget()
	{
		// If a scene node retargets orbit/vanity while MMB FreeCam is held, drop the player toggle's
		// paired override hold so MMB stays single-press synchronized and ref-counts remain balanced.
		if (!playerFreeCamHeld.exchange(false, std::memory_order_acq_rel)) {
			return;
		}
		playerFreeCamReturn.store(PlayerFreeCamReturn::kNone, std::memory_order_relaxed);
		std::scoped_lock l{ lock };
		if (ownership.overrideCount > 1) {
			--ownership.overrideCount;
		}
	}

	void CameraService::ArmPendingThirdPersonSync(float a_yaw, bool a_restoreZoom, float a_curZoom, float a_tgtZoom)
	{
		std::scoped_lock l{ lock };
		pendingThirdPersonSync.active = true;
		pendingThirdPersonSync.yaw = a_yaw;
		pendingThirdPersonSync.restoreZoom = a_restoreZoom;
		pendingThirdPersonSync.currentZoom = a_curZoom;
		pendingThirdPersonSync.targetZoom = a_tgtZoom;
		pendingThirdPersonSync.armedMs = Util::FrameTime::Get().ActiveNow();
		pendingSyncArmed.store(true, std::memory_order_release);
	}

	void CameraService::PublishFreeFlyPoseLocked(
		void*        a_state,
		const Vec3&  a_pos,
		const Vec3&  a_fwd,
		const Quat4& a_quat,
		float        a_yaw,
		float        a_pitch)
	{
		Bridge::WriteFreeFlyPose(a_state, a_pos, a_quat);
		lastOrbitPose.valid = true;
		lastOrbitPose.state = a_state;
		lastOrbitPose.pos = a_pos;
		lastOrbitPose.fwd = a_fwd;
		lastOrbitPose.quat = a_quat;
		lastOrbitPose.yaw = a_yaw;
		lastOrbitPose.pitch = a_pitch;
		publishedPose.Store(lastOrbitPose);
	}

	void CameraService::PublishFreeFlyPoseLocked(void* a_state, const OrbitPose& a_pose)
	{
		const Quat4 q = Bridge::OrientationQuat(a_pose.yaw, a_pose.pitch);
		PublishFreeFlyPoseLocked(a_state, a_pose.position, a_pose.forward, q, a_pose.yaw, a_pose.pitch);
	}

	void CameraService::ClearLastOrbitPoseLocked() noexcept
	{
		lastOrbitPose = {};
		publishedPose.Store(lastOrbitPose);
	}

	void CameraService::SeedFreeFlyFrame0Locked(RE::PlayerCamera& a_camera)
	{
		if (void* state = a_camera.cameraStates[RE::CameraState::kFreeFly]) {
			Bridge::ZeroFreeFlyIntegration(state);
			PublishFreeFlyPoseLocked(state, orbitCamera.Step(0.0f, {}));
		}
	}

	CameraService::OrbitPoseSnapshot CameraService::CaptureLivePoseSnapshot(const RE::PlayerCamera& a_camera)
	{
		OrbitPoseSnapshot snap{};
		Vec3              livePos{}, liveFwd{};
		float             yaw = 0.0f;
		float             pitch = 0.0f;
		if (Bridge::ReadLiveCameraRay(a_camera, livePos, liveFwd) &&
			OrbitDirectionToAngles(liveFwd, yaw, pitch)) {
			snap.valid = true;
			snap.pos = livePos;
			snap.fwd = liveFwd;
			snap.quat = Bridge::OrientationQuat(yaw, pitch);
			snap.yaw = yaw;
			snap.pitch = pitch;
		}
		return snap;
	}

	void CameraService::RestoreBaseline()
	{
		QueueTask([this]() {
			Bridge::CameraBaseline baseline{};
			{
				std::scoped_lock l{ lock };
				// Another imposition (or an active native free-cam / exit glide handback) still owns the camera.
				if (ownership.holdCount > 0 || ownership.overrideCount > 0 || !ownership.baseline.captured ||
					nativeFreeCamActive.load(std::memory_order_acquire) ||
					driverMode.load(std::memory_order_acquire) == DriverMode::kFirstPersonExitGlide) {
					return;
				}
				baseline = ownership.baseline;
				ownership.baseline = {};
				pendingThirdPersonSync = {};
				pendingSyncArmed.store(false, std::memory_order_release);
			}
			if (auto* camera = RE::PlayerCamera::GetSingleton()) {
				Bridge::RestoreBaselineToEngine(*camera, baseline);
			}
		});
	}

	void CameraService::SetStandaloneLock(bool a_enable)
	{
		if (a_enable) {
			{
				std::scoped_lock l{ lock };
				if (++ownership.holdCount != 1) {
					return;
				}
			}
			CancelExitHandback();
			QueueTask([this]() {
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (!camera) {
					return;
				}
				{
					std::scoped_lock l{ lock };
					if (ownership.holdCount == 0) {
						return;
					}
					CaptureBaselineLocked(*camera);
					holdArmed.store(true, std::memory_order_relaxed);
				}
				if (suppressBounce.load(std::memory_order_relaxed)) {
					return;
				}
				if (nativeFreeCamActive.load(std::memory_order_acquire)) {
					ExitNativeFreeCamHardware();
				}
				if (!camera->IsInThirdPerson()) {
					camera->ForceThirdPerson();
					REX::DEBUG("[Camera] forced to third person for standalone lock");
				}
			});
		} else {
			{
				std::scoped_lock l{ lock };
				if (ownership.holdCount == 0) {
					return;
				}
				if (--ownership.holdCount != 0) {
					return;
				}
				holdArmed.store(false, std::memory_order_relaxed);
			}
			RestoreBaseline();
		}
	}

	void CameraService::KickToThirdPerson()
	{
		QueueTask([this]() {
			if (suppressBounce.load(std::memory_order_relaxed)) {
				return;
			}
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera || !camera->IsInFirstPerson()) {
				return;
			}
			// A pilot's first person is the cockpit; on-foot third person strands the camera.
			if (Bridge::PlayerIsPilot()) {
				REX::DEBUG("[Camera] first-person kick skipped — player is piloting a ship");
				return;
			}
			camera->ForceThirdPerson();
			// ForceThirdPerson resets zoom to 0, which re-trips ForceFirstPerson; snap the pull-back inline.
			Bridge::ApplyThirdPersonZoom(*camera, Bridge::kThirdPersonZoomMax, Bridge::kThirdPersonZoomMax, /*a_snapCurrent*/ true);
			REX::DEBUG("[Camera] kicked out of first person (external request)");
		});
	}

	void CameraService::SeedThirdPersonZoom(float a_distance, bool a_snapCurrent)
	{
		if (a_distance < 0.0f) {
			return;  // < 0 = don't seed
		}
		// 0 = fully out; positive = authored distance.
		const float seed = (a_distance > 0.0f)
			? std::clamp(a_distance, Bridge::kThirdPersonZoomMin, Bridge::kThirdPersonZoomMax)
			: Bridge::kThirdPersonZoomMax;
		QueueTask([this, seed, a_snapCurrent]() {
			if (suppressBounce.load(std::memory_order_relaxed)) {
				return;
			}
			if (auto* camera = RE::PlayerCamera::GetSingleton()) {
				// Write the state directly; a tween frame mid-ForceThirdPerson must not skip the seed.
				Bridge::ApplyThirdPersonZoom(*camera, seed, seed, a_snapCurrent);
				REX::TRACE("[Camera] third-person start zoom seeded to {} (snapCurrent={})", seed, a_snapCurrent);
			}
		});
	}

	void CameraService::AcquireStateOverride()
	{
		{
			std::scoped_lock l{ lock };
			if (++ownership.overrideCount != 1) {
				return;
			}
			suppressBounce.store(true, std::memory_order_relaxed);
		}
		CancelExitHandback();
		QueueTask([this]() {
			if (auto* camera = RE::PlayerCamera::GetSingleton()) {
				std::scoped_lock l{ lock };
				if (ownership.overrideCount > 0) {
					CaptureBaselineLocked(*camera);
				}
			}
		});
	}

	void CameraService::SetLiveCameraState(CameraMode a_mode)
	{
		CancelExitHandback();
		const auto myModeEpoch = modeEpoch.fetch_add(1, std::memory_order_acq_rel) + 1;
		if ((a_mode == CameraMode::kFreeFly || a_mode == CameraMode::kSceneOrbit) && !RawLayoutSupport()) {
			static std::atomic<bool> warned{ false };
			if (!warned.exchange(true, std::memory_order_relaxed)) {
				REX::WARN("[Camera] free-fly/orbit disabled: raw camera layouts are not verified for this game version; using vanity orbit");
			}
			a_mode = CameraMode::kVanityOrbit;
		}
		ReconcilePlayerFreeCamOnSceneRetarget();
		if (a_mode == CameraMode::kFreeFly) {
			NativeFreeCamEnter(/*a_gamepadPassthrough*/ true);  // engine owns camera + input
			return;
		}
		if (a_mode == CameraMode::kSceneOrbit) {
			// Bootstrap through native TFC to keep its close-actor rendering policy; FIFO tasks set the flags before the FreeFly handoff.
			NativeFreeCamEnter(/*a_gamepadPassthrough*/ false);
			QueueTask([this, myModeEpoch]() {
				if (!suppressBounce.load(std::memory_order_relaxed) ||
				    modeEpoch.load(std::memory_order_acquire) != myModeEpoch) {
					return;
				}
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (!camera) {
					return;
				}
				const auto curMode = driverMode.load(std::memory_order_acquire);
				const bool wasDriving = curMode == DriverMode::kSceneOrbit || curMode == DriverMode::kSceneOrbitPaused;
				// Capture the live camera pose BEFORE switching to kFreeFly so fresh enters swoop seamlessly.
				Vec3 liveCamPos{};
				Vec3 liveCamFwd{};
				const bool liveCamValid = !wasDriving && Bridge::ReadLiveCameraRay(*camera, liveCamPos, liveCamFwd);

				InstallHooks();
				camera->SetCameraState(RE::CameraState::kFreeFly);
				auto* player = RE::PlayerCharacter::GetSingleton();
				{
					std::scoped_lock l{ driveLock };
					const float        h = player ? player->data.angle.z : 0.0f;
					const RE::NiPoint3 loc = player ? player->data.location : RE::NiPoint3{};
					if (!frameSubjects.empty()) {
						trackedSubjects = std::move(frameSubjects);
						frameSubjects.clear();
						castBoneCache.Clear();
					} else if ((!wasDriving || trackedSubjects.empty()) && player) {
						trackedSubjects = { player->formID };
						castBoneCache.Clear();
					}

					const Bridge::CastSample sample = Bridge::SampleCastGeometry(
						trackedSubjects, /*a_withSpreadAndAxis*/ true, &castBoneCache);
					OrbitEnterSeed seed;
					seed.alreadyActive = wasDriving;
					seed.fallbackHeading = h;
					seed.fallbackOrigin = { loc.x, loc.y, loc.z };
					seed.hasLiveCamera = liveCamValid;
					seed.liveCameraPos = liveCamPos;
					seed.liveCameraFwd = liveCamFwd;
					if (sample.valid) {
						seed.castCentroid = sample.centroid;
						seed.castFloorZ = sample.minFeetZ;
						seed.castSpread = sample.spread;
						seed.hasLongAxis = sample.hasLongAxis;
						seed.longAxisX = sample.longAxisX;
						seed.longAxisY = sample.longAxisY;
						seed.actors = sample.actors;
						seed.actorCount = sample.actorCount;
					} else {
						seed.castCentroid = {
							loc.x - std::sin(h) * kOrbitCenterFwd,
							loc.y + std::cos(h) * kOrbitCenterFwd,
							loc.z + kOrbitCenterUp
						};
						seed.castFloorZ = loc.z;
					}

					const OrbitCollisionProbe probe = userSettings.wallCollision ? &Bridge::ProbeWorldCollision : nullptr;
					orbitCamera.Enter(seed, probe, camera);
					if (!wasDriving) {
						lastDriveNs = 0;
						prevKeyA = false;
						prevKeyD = false;
					}
					ClearLastOrbitPoseLocked();

					// Seed frame 0 immediately so FreeFly and SceneOrbitPose start valid without a 1-frame gap.
					SeedFreeFlyFrame0Locked(*camera);
				}
				driverMode.store(DriverMode::kSceneOrbit, std::memory_order_release);
				Input::InputService::GetSingleton().SetMouseCapture(true);
				REX::DEBUG("[Camera] native-assisted scene orbit engaged");
			});
			return;
		}
		// Stop any TFC driver before vanity; the exit is queued unconditionally to cover a pending enter task.
		StopOrbitDriver(/*a_captureExitHandback*/ false);
		NativeFreeCamExit();
		QueueTask([this, myModeEpoch]() {
			if (!suppressBounce.load(std::memory_order_relaxed) ||
			    modeEpoch.load(std::memory_order_acquire) != myModeEpoch) {
				return;
			}
			StopOrbitDriver(/*a_captureExitHandback*/ false);
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			if (camera->IsInFirstPerson()) {
				camera->ForceThirdPerson();
			}
			camera->SetCameraState(RE::CameraState::kAutoVanity);
			REX::DEBUG("[Camera] set to vanity orbit");
		});
	}

	void CameraService::SetOrbitFrameSubjects(std::vector<std::uint32_t> a_actorIds)
	{
		std::scoped_lock l{ driveLock };
		frameSubjects = std::move(a_actorIds);
		castBoneCache.Clear();
	}

	void CameraService::NativeFreeCamEnter(bool a_gamepadPassthrough)
	{
		if (!RawLayoutSupport()) {
			return;
		}
		QueueTask([this, a_gamepadPassthrough]() {
			if (!suppressBounce.load(std::memory_order_relaxed)) {
				return;
			}
			Input::InputService::GetSingleton().SetNativeFreeCamGamepad(a_gamepadPassthrough);
			OrbitPoseSnapshot handoffPose{};
			if (a_gamepadPassthrough) {
				DriverMode cur = driverMode.load(std::memory_order_acquire);
				while (cur == DriverMode::kSceneOrbit || cur == DriverMode::kSceneOrbitPaused) {
					if (driverMode.compare_exchange_weak(cur, DriverMode::kNone, std::memory_order_acq_rel)) {
						Input::InputService::GetSingleton().SetMouseCapture(false);
						std::scoped_lock dl{ driveLock };
						if (cur == DriverMode::kSceneOrbit) {
							handoffPose = lastOrbitPose;
						}
						ClearLastOrbitPoseLocked();
						break;
					}
				}
			}
			if (nativeFreeCamActive.exchange(true, std::memory_order_relaxed)) {
				// orbit -> pure freefly must restore kFreeWalk; freefly -> orbit is finished by the caller's FreeFly task.
				if (a_gamepadPassthrough) {
					if (auto* camera = RE::PlayerCamera::GetSingleton()) {
						if (handoffPose.valid) {
							Bridge::WriteFreeWalkPose(
								camera->cameraStates[RE::CameraState::kFreeWalk],
								handoffPose.pos, handoffPose.yaw, handoffPose.pitch);
						}
						camera->SetCameraState(RE::CameraState::kFreeWalk);
					}
				}
				return;  // toggling again would exit
			}
			// Switch the on-foot player model before TFC changes the camera state.
			// After TFC, IsInFirstPerson() is false even if the first-person skin (floating arms) is still selected.
			if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && camera->IsInFirstPerson() && !Bridge::PlayerIsPilot()) {
				camera->ForceThirdPerson();
			}
			Bridge::SetNativeFreeCam(true);
			REX::DEBUG("[Camera] native free camera entered (ToggleFreeCameraMode, state {}, input={})",
				Bridge::kNativeFreeCamState, a_gamepadPassthrough ? "native" : "OSF orbit");
		});
	}

	void CameraService::CancelExitHandback()
	{
		DriverMode expected = DriverMode::kFirstPersonExitGlide;
		const bool wasGliding = driverMode.compare_exchange_strong(expected, DriverMode::kNone, std::memory_order_acq_rel);
		{
			std::scoped_lock dl{ driveLock };
			exitHandback = {};
			if (wasGliding) {
				exitGlide.Reset();
				ClearLastOrbitPoseLocked();
			}
		}
		{
			std::scoped_lock l{ lock };
			if (pendingSyncArmed.exchange(false, std::memory_order_acq_rel)) {
				pendingThirdPersonSync = {};
			}
		}
	}

	void CameraService::FinishFirstPersonExitGlide()
	{
		DriverMode expected = DriverMode::kFirstPersonExitGlide;
		if (!driverMode.compare_exchange_strong(expected, DriverMode::kNone, std::memory_order_acq_rel)) {
			return;
		}
		{
			std::scoped_lock dl{ driveLock };
			exitGlide.Reset();
			ClearLastOrbitPoseLocked();
		}
		ExitNativeFreeCamHardware();

		{
			std::scoped_lock l{ lock };
			if (ownership.holdCount > 0 || ownership.overrideCount > 0) {
				return;
			}
			ownership.baseline = {};
		}
		if (auto* camera = RE::PlayerCamera::GetSingleton();
			camera && camera->QCameraEquals(RE::CameraState::kFreeFly)) {
			if (Bridge::PlayerIsPilot()) {
				camera->SetCameraState(RE::CameraState::kFirstPerson);
			} else {
				camera->ForceFirstPerson();
			}
		}
		REX::DEBUG("[Camera] completed seamless first-person exit glide");
	}

	void CameraService::DriveExitGlide(void* a_state)
	{
		std::unique_lock l{ driveLock, std::try_to_lock };
		if (!l.owns_lock() || driverMode.load(std::memory_order_acquire) != DriverMode::kFirstPersonExitGlide) {
			return;
		}
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!RawLayoutSupport() || !camera || !camera->QCameraEquals(RE::CameraState::kFreeFly)) {
			if (!exitGlide.finishing) {
				exitGlide.finishing = true;
				QueueTask([this]() { FinishFirstPersonExitGlide(); });
			}
			return;
		}
		void* state = a_state ? a_state : camera->cameraStates[RE::CameraState::kFreeFly];
		if (!state || state != camera->cameraStates[RE::CameraState::kFreeFly]) {
			return;
		}

		Bridge::ZeroFreeFlyIntegration(state);
		const float dt = ClampStepDt(Util::MonotonicNs(), exitGlide.lastNs);

		Vec3  targetPos = exitGlide.glide.startPos;
		Quat4 targetQuat = exitGlide.glide.startQuat;
		const bool hasTarget = Bridge::SamplePlayerEyeTarget(RE::PlayerCharacter::GetSingleton(), targetPos, targetQuat);

		Vec3  curPos{};
		Quat4 curQuat{};
		const bool done = !hasTarget || exitGlide.glide.Step(dt, targetPos, targetQuat, curPos, curQuat);
		if (hasTarget) {
			PublishFreeFlyPoseLocked(state, curPos, {}, curQuat, 0.0f, 0.0f);
		}
		if (done && !exitGlide.finishing) {
			exitGlide.finishing = true;
			QueueTask([this]() { FinishFirstPersonExitGlide(); });
		}
	}

	void CameraService::NativeFreeCamExit()
	{
		// Scene cleanup can release the hold before this task drains. Resolve the handback
		// directly here so seamless transitions consume the exit snapshot without a 1-frame snap.
		QueueTask([this]() {
			if (!nativeFreeCamActive.load(std::memory_order_acquire) ||
			    driverMode.load(std::memory_order_acquire) == DriverMode::kFirstPersonExitGlide) {
				return;
			}
			Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);

			OrbitPoseSnapshot snap{};
			{
				std::scoped_lock dl{ driveLock };
				snap = exitHandback;
				exitHandback = {};
			}

			auto* camera = RE::PlayerCamera::GetSingleton();
			if (suppressBounce.load(std::memory_order_acquire) || !camera) {
				ExitNativeFreeCamHardware();
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}

			const bool allowSeamlessExit = seamlessExitEnabled.load(std::memory_order_acquire);
			const bool inFreeFly = camera->QCameraEquals(RE::CameraState::kFreeFly);
			const bool inFreeWalk = camera->QCameraEquals(RE::CameraState::kFreeWalk);
			const bool inFreeCam = allowSeamlessExit && (inFreeFly || inFreeWalk);
			if (inFreeWalk) {
				// Exiting while in native MMB free-fly (or authored freefly): capture the live cameraRoot
				// pose instead of any stale pre-MMB orbit snapshot so the exit glide starts right here.
				snap = CaptureLivePoseSnapshot(*camera);
			}

			bool hasHold = false;
			{
				std::scoped_lock l{ lock };
				hasHold = ownership.holdCount > 0;
			}
			if (hasHold) {
				ExitNativeFreeCamHardware();
				float syncedYaw = 0.0f;
				if (snap.valid && inFreeCam &&
					Bridge::StartThirdPersonExitTransition(*camera, snap.pos, snap.quat, snap.yaw, snap.pitch,
						/*a_restoreZoom*/ true, Bridge::kThirdPersonZoomMax, Bridge::kThirdPersonZoomMax, syncedYaw)) {
					ArmPendingThirdPersonSync(syncedYaw, true, Bridge::kThirdPersonZoomMax, Bridge::kThirdPersonZoomMax);
					REX::DEBUG("[Camera] seamless exit glide to third-person hold ({} ms, yaw={:.2f})",
						Bridge::kExitThirdPersonGlideMs, syncedYaw);
				} else {
					if (!camera->IsInThirdPerson()) {
						camera->ForceThirdPerson();
						REX::DEBUG("[Camera] handed back to third-person hold after native free cam exit");
					}
					Bridge::ApplyThirdPersonZoom(*camera, Bridge::kThirdPersonZoomMax, Bridge::kThirdPersonZoomMax, /*a_snapCurrent*/ true);
				}
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}

			Bridge::CameraBaseline baseline{};
			{
				std::scoped_lock l{ lock };
				if (ownership.holdCount == 0 && ownership.overrideCount == 0 && ownership.baseline.captured) {
					baseline = ownership.baseline;
				}
			}

			// First-person baseline: swoop smoothly into live C_Head eye position inside FreeFly hooks
			// BEFORE calling ForceFirstPerson() (avoids instant body-to-arms swap mid-air).
			if (baseline.captured && baseline.wasFirstPerson && !Bridge::PlayerIsPilot() &&
				snap.valid && RawLayoutSupport() && inFreeCam && InstallHooks()) {
				if (inFreeWalk) {
					camera->SetCameraState(RE::CameraState::kFreeFly);
				}
				if (void* freeFlyState = camera->cameraStates[RE::CameraState::kFreeFly]) {
					{
						std::scoped_lock dl{ driveLock };
						exitGlide.Reset();
						exitGlide.glide.Start(snap.pos, snap.quat, kExitFirstPersonGlideSecs);
						Bridge::ZeroFreeFlyIntegration(freeFlyState);
						PublishFreeFlyPoseLocked(freeFlyState, snap.pos, snap.fwd, snap.quat, snap.yaw, snap.pitch);
					}
					// Keep nativeFreeCamActive & baseline.captured true until FinishFirstPersonExitGlide completes.
					driverMode.store(DriverMode::kFirstPersonExitGlide, std::memory_order_release);
					REX::DEBUG("[Camera] starting seamless first-person exit glide ({:.0f} ms)",
						kExitFirstPersonGlideSecs * 1000.0f);
					return;
				}
			}

			ExitNativeFreeCamHardware();

			if (!baseline.captured) {
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}
			{
				std::scoped_lock l{ lock };
				if (ownership.holdCount > 0 || ownership.overrideCount > 0 || !ownership.baseline.captured) {
					REX::DEBUG("[Camera] native free camera exited");
					return;
				}
				ownership.baseline = {};
			}

			if (!baseline.wasFirstPerson) {
				const std::uint32_t effectivePrior = Bridge::ResolveEffectivePriorState(baseline);
				if (!Bridge::IsEngineAltState(effectivePrior) && snap.valid && inFreeCam) {
					float syncedYaw = 0.0f;
					if (Bridge::StartThirdPersonExitTransition(*camera, snap.pos, snap.quat, snap.yaw, snap.pitch,
							baseline.hasThirdPersonZoom, baseline.currentZoom, baseline.targetZoom, syncedYaw)) {
						ArmPendingThirdPersonSync(syncedYaw, baseline.hasThirdPersonZoom, baseline.currentZoom, baseline.targetZoom);
						REX::DEBUG("[Camera] seamless exit glide to third person ({} ms, yaw={:.2f}, restoreZoom={})",
							Bridge::kExitThirdPersonGlideMs, syncedYaw, baseline.hasThirdPersonZoom);
						REX::DEBUG("[Camera] native free camera exited");
						return;
					}
				}
			}

			Bridge::RestoreBaselineToEngine(*camera, baseline);
			REX::DEBUG("[Camera] native free camera exited");
		});
	}

	void CameraService::RestoreAfterPlayerFreeCam(PlayerFreeCamReturn a_mode)
	{
		if (a_mode == PlayerFreeCamReturn::kNone) {
			return;
		}
		const auto myModeEpoch = modeEpoch.load(std::memory_order_acquire);
		if (a_mode == PlayerFreeCamReturn::kSceneOrbit) {
			// Keep TFC's renderer flags, return the gamepad to OSF, and swoop smoothly from the live
			// FreeWalk pose back into the retained scene orbit in kFreeFly (zero snap on MMB-OFF).
			QueueTask([this, myModeEpoch]() {
				const auto mode = driverMode.load(std::memory_order_acquire);
				if (!suppressBounce.load(std::memory_order_relaxed) ||
				    !nativeFreeCamActive.load(std::memory_order_relaxed) ||
				    modeEpoch.load(std::memory_order_acquire) != myModeEpoch ||
				    (mode != DriverMode::kSceneOrbitPaused && mode != DriverMode::kSceneOrbit)) {
					return;
				}
				Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (!camera) {
					return;
				}
				Vec3 livePos{}, liveFwd{};
				const bool hasLive = Bridge::ReadLiveCameraRay(*camera, livePos, liveFwd);
				camera->SetCameraState(RE::CameraState::kFreeFly);
				{
					std::scoped_lock dl{ driveLock };
					lastDriveNs = 0;  // do not absorb time spent in free-fly into the first orbit dt
					prevKeyA = false;
					prevKeyD = false;
					if (hasLive) {
						orbitCamera.ResumeFromLivePose(livePos, liveFwd);
					}
					SeedFreeFlyFrame0Locked(*camera);
				}
				driverMode.store(DriverMode::kSceneOrbit, std::memory_order_release);
				Input::InputService::GetSingleton().SetMouseCapture(true);
				REX::DEBUG("[Camera] native free camera smoothly handed back to the prior native-assisted scene orbit");
			});
			return;
		}
		// The scene still holds vanity, so releasing only the ref-count would leave TFC live; exit it explicitly.
		NativeFreeCamExit();
		QueueTask([this, a_mode, myModeEpoch]() {
			if (!suppressBounce.load(std::memory_order_relaxed) ||
			    modeEpoch.load(std::memory_order_acquire) != myModeEpoch) {
				return;
			}
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			if (a_mode == PlayerFreeCamReturn::kVanityOrbit) {
				camera->SetCameraState(RE::CameraState::kAutoVanity);
				REX::DEBUG("[Camera] native free camera handed back to the prior vanity orbit");
			}
		});
	}

	void CameraService::DriveSceneOrbit(void* a_state)
	{
		if (!RawLayoutSupport()) {
			DriverMode expected = DriverMode::kSceneOrbit;
			driverMode.compare_exchange_strong(expected, DriverMode::kNone, std::memory_order_acq_rel);
			return;
		}
		std::unique_lock l{ driveLock, std::try_to_lock };
		if (!l.owns_lock() || driverMode.load(std::memory_order_acquire) != DriverMode::kSceneOrbit) {
			return;
		}
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!camera || !camera->QCameraEquals(RE::CameraState::kFreeFly)) {
			return;
		}
		void* state = a_state ? a_state : camera->cameraStates[RE::CameraState::kFreeFly];
		if (!state || state != camera->cameraStates[RE::CameraState::kFreeFly]) {
			return;
		}

		const std::uint64_t nowNs = Util::MonotonicNs();
		Bridge::ZeroFreeFlyIntegration(state);
		const float dt = ClampStepDt(nowNs, lastDriveNs);

		float mdx = 0.0f, mdy = 0.0f, wheel = 0.0f;
		auto& input = Input::InputService::GetSingleton();
		input.DrainMouseDelta(mdx, mdy);
		input.DrainWheelDelta(wheel);
		const auto pad = input.ReadGamepadState();

		const bool allowKeys = Bridge::IsGameWindowFocused(nowNs) && input.KeyboardPanAllowed();
		const auto keyDown = [allowKeys](int a_vk) {
			return allowKeys && Bridge::IsVirtualKeyDown(a_vk);
		};

		OrbitInput orbitIn;
		orbitIn.mouseDx = mdx;
		orbitIn.mouseDy = mdy;
		orbitIn.mouseWheel = wheel;
		orbitIn.mouseSensScale = Bridge::MouseSensitivityScale();
		orbitIn.mousePanHeld = allowKeys && input.MouseRightHeld();
		switch (userSettings.invertY) {
		case OrbitInvertYMode::kNormal:
			orbitIn.invertY = false;
			break;
		case OrbitInvertYMode::kInverted:
			orbitIn.invertY = true;
			break;
		case OrbitInvertYMode::kGameDefault:
		default:
			orbitIn.invertY = Bridge::InvertLookY();
			break;
		}

		orbitIn.padRightX = pad.rightX;
		orbitIn.padRightY = pad.rightY;
		orbitIn.padLeftX = pad.leftX;
		orbitIn.padLeftY = pad.leftY;
		orbitIn.padHeight = pad.rightTrigger - pad.leftTrigger;
		orbitIn.padZoom = (pad.rightShoulder ? 1.0f : 0.0f) - (pad.leftShoulder ? 1.0f : 0.0f);

		// W/S smoothly glide bone-locked height (hips <-> face); A/D and D-pad Left/Right step actor focus.
		if (keyDown('W')) orbitIn.focusHeightDelta += 1.0f;
		if (keyDown('S')) orbitIn.focusHeightDelta -= 1.0f;
		const bool aDown = keyDown('A');
		const bool dDown = keyDown('D');
		if (aDown && !prevKeyA) orbitIn.actorFocusStep -= 1;
		if (dDown && !prevKeyD) orbitIn.actorFocusStep += 1;
		prevKeyA = aDown;
		prevKeyD = dDown;
		orbitIn.actorFocusStep += input.DrainGamepadActorStep();

		const bool rmbDoubleClick = allowKeys && input.DrainMouseRightDoubleClick();
		orbitIn.recenterFraming = keyDown('R') || rmbDoubleClick || pad.leftThumb;

		// Live per-actor hips/head bones track posture changes and bone-locked focus shifts cleanly.
		if (const Bridge::CastSample live = Bridge::SampleCastGeometry(
				trackedSubjects, /*a_withSpreadAndAxis*/ false, &castBoneCache); live.valid) {
			orbitIn.hasLiveFloorZ = true;
			orbitIn.liveFloorZ = live.minFeetZ;
			orbitIn.actors = live.actors;
			orbitIn.actorCount = live.actorCount;
		}

		const OrbitCollisionProbe probe = userSettings.wallCollision ? &Bridge::ProbeWorldCollision : nullptr;
		PublishFreeFlyPoseLocked(state, orbitCamera.Step(dt, orbitIn, probe, camera));
	}

	bool CameraService::SceneOrbitPose(float (&a_pos)[3], float (&a_fwd)[3])
	{
		if (driverMode.load(std::memory_order_relaxed) != DriverMode::kSceneOrbit) {
			return false;
		}
		OrbitPoseSnapshot snap{};
		if (!publishedPose.Load(snap) || !snap.valid) {
			return false;
		}
		a_pos[0] = snap.pos.x;
		a_pos[1] = snap.pos.y;
		a_pos[2] = snap.pos.z;
		a_fwd[0] = snap.fwd.x;
		a_fwd[1] = snap.fwd.y;
		a_fwd[2] = snap.fwd.z;
		return true;
	}

	void CameraService::ReleaseStateOverride()
	{
		bool released = false;
		bool inspectionHandback = false;
		bool hasHold = false;
		{
			std::scoped_lock l{ lock };
			if (ownership.overrideCount == 0) {
				return;
			}
			if (--ownership.overrideCount != 0) {
				// Only the inspection hold remains after a scene released a non-orbit camera: hand back to the inspection orbit.
				inspectionHandback = ownership.overrideCount == 1 &&
				                     ownership.inspectionOrbitHolds != 0 &&
				                     driverMode.load(std::memory_order_acquire) != DriverMode::kSceneOrbit;
			} else {
				released = true;
				hasHold = ownership.holdCount > 0;
				suppressBounce.store(false, std::memory_order_relaxed);
			}
		}
		if (inspectionHandback) {
			SetLiveCameraState(CameraMode::kSceneOrbit);  // no seed -> centers on the player
			REX::DEBUG("[Camera] scene camera released while inspecting — handed back to the inspection orbit");
			return;
		}
		if (!released) {
			return;
		}
		modeEpoch.fetch_add(1, std::memory_order_acq_rel);
		StopOrbitDriver(/*a_captureExitHandback*/ true);
		if (nativeFreeCamActive.load(std::memory_order_relaxed)) {
			NativeFreeCamExit();
			return;
		}
		if (hasHold) {
			QueueTask([this]() {
				// Re-check live holdCount under lock so a stale snapshot never preempts RestoreBaseline's POV re-entry.
				bool stillHeld = false;
				{
					std::scoped_lock l{ lock };
					stillHeld = ownership.overrideCount == 0 && ownership.holdCount > 0;
				}
				if (!stillHeld) {
					return;
				}
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (camera && !camera->IsInThirdPerson()) {
					camera->ForceThirdPerson();
					REX::DEBUG("[Camera] handed back to third-person hold after state override");
				}
			});
		} else {
			RestoreBaseline();
		}
	}

	void CameraService::ToggleFreeCam()
	{
		if (!RawLayoutSupport()) {
			REX::DEBUG("[Camera] player free camera unavailable on this game version");
			return;
		}
		// Flag flips once per press, so on/off can't double-acquire or double-release.
		if (!playerFreeCamHeld.exchange(true, std::memory_order_relaxed)) {
			// A scene-authored pure freefly stays scene-owned; only a native-assisted orbit swaps to pure TFC.
			const bool nativeActive = nativeFreeCamActive.load(std::memory_order_relaxed);
			const bool orbitActive = driverMode.load(std::memory_order_relaxed) == DriverMode::kSceneOrbit;
			if (nativeActive && !orbitActive) {
				playerFreeCamHeld.store(false, std::memory_order_relaxed);
				REX::DEBUG("[Camera] player free camera toggle ignored — scene free-fly already active");
				return;
			}
			PlayerFreeCamReturn returnMode = PlayerFreeCamReturn::kNone;
			// A node may have retargeted a retained orbit to vanity; prefer the live camera state.
			if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && camera->QCameraEquals(RE::CameraState::kAutoVanity)) {
				returnMode = PlayerFreeCamReturn::kVanityOrbit;
			} else if (orbitActive) {
				returnMode = PlayerFreeCamReturn::kSceneOrbit;
			}
			playerFreeCamReturn.store(returnMode, std::memory_order_relaxed);
			AcquireStateOverride();
			if (returnMode == PlayerFreeCamReturn::kSceneOrbit && nativeActive) {
				// Pause the orbit driver while FreeWalk owns the camera so SceneOrbitPose never serves stale coordinates.
				DriverMode expected = DriverMode::kSceneOrbit;
				driverMode.compare_exchange_strong(expected, DriverMode::kSceneOrbitPaused, std::memory_order_acq_rel);
				Input::InputService::GetSingleton().SetMouseCapture(false);
				Input::InputService::GetSingleton().SetNativeFreeCamGamepad(true);
				QueueTask([this]() {
					if (!suppressBounce.load(std::memory_order_relaxed) ||
					    !nativeFreeCamActive.load(std::memory_order_relaxed) ||
					    driverMode.load(std::memory_order_acquire) != DriverMode::kSceneOrbitPaused) {
						return;
					}
					auto* camera = RE::PlayerCamera::GetSingleton();
					if (!camera) {
						return;
					}
					OrbitPoseSnapshot snap{};
					{
						std::scoped_lock dl{ driveLock };
						snap = lastOrbitPose;
						ClearLastOrbitPoseLocked();
					}
					if (!snap.valid) {
						snap = CaptureLivePoseSnapshot(*camera);
					}
					if (snap.valid) {
						Bridge::WriteFreeWalkPose(
							camera->cameraStates[RE::CameraState::kFreeWalk], snap.pos, snap.yaw, snap.pitch);
					}
					camera->SetCameraState(RE::CameraState::kFreeWalk);
				});
			} else {
				CancelExitHandback();
				modeEpoch.fetch_add(1, std::memory_order_acq_rel);
				NativeFreeCamEnter(/*a_gamepadPassthrough*/ true);
			}
			REX::DEBUG("[Camera] player free camera toggled ON (MMB/R3)");
			return;
		}
		playerFreeCamHeld.store(false, std::memory_order_relaxed);
		RestoreAfterPlayerFreeCam(playerFreeCamReturn.exchange(PlayerFreeCamReturn::kNone, std::memory_order_relaxed));
		ReleaseStateOverride();
		REX::DEBUG("[Camera] player free camera toggled OFF (MMB/R3)");
	}

	void CameraService::ForcePlayerFreeCamOff()
	{
		// Runs from the input-grant undo, before the control-lock undo, so the hold is still armed for the handback.
		if (playerFreeCamHeld.exchange(false, std::memory_order_acq_rel)) {
			const auto returnMode = playerFreeCamReturn.exchange(PlayerFreeCamReturn::kNone, std::memory_order_relaxed);
			bool otherOverrideRemains = false;
			{
				std::scoped_lock l{ lock };
				otherOverrideRemains = ownership.overrideCount > 1;
			}
			// Skip restoring a prior mode when releasing the final override so ReleaseStateOverride runs one clean exit.
			if (otherOverrideRemains) {
				RestoreAfterPlayerFreeCam(returnMode);
			}
			ReleaseStateOverride();
			REX::DEBUG("[Camera] player free camera force-exited (scene ended)");
		}
	}

	bool CameraService::SceneOrbitAvailable() const
	{
		if (!RawLayoutSupport()) {
			REX::DEBUG("[Camera] scene orbit unavailable — raw layouts are not verified for this game version");
			return false;
		}
		// The orbit writes an absolute world transform; in space the ship frame re-bases underneath it (violent spinning).
		if (Bridge::PlayerShipInSpace()) {
			REX::DEBUG("[Camera] scene orbit unavailable — aboard a ship in space");
			return false;
		}
		return true;
	}

	bool CameraService::AcquireInspectionOrbit(std::vector<std::uint32_t> a_frameSubjects)
	{
		// Re-check before the held flag so landing during inspection re-enables it.
		if (!SceneOrbitAvailable()) {
			return false;
		}

		{
			std::scoped_lock l{ lock };
			if (++ownership.inspectionOrbitHolds != 1) {
				return true;
			}
		}
		const bool wasExitGliding = driverMode.load(std::memory_order_acquire) == DriverMode::kFirstPersonExitGlide;
		AcquireStateOverride();
		// A live scene camera keeps its framing; retargeting would yank it from the user.
		const auto curMode = driverMode.load(std::memory_order_acquire);
		if (!wasExitGliding &&
			(curMode == DriverMode::kSceneOrbit ||
			 curMode == DriverMode::kSceneOrbitPaused ||
			 nativeFreeCamActive.load(std::memory_order_relaxed))) {
			REX::DEBUG("[Camera] inspection orbit hold taken (a scene camera is live — not retargeting)");
			return true;
		}
		SetOrbitFrameSubjects(std::move(a_frameSubjects));
		SetLiveCameraState(CameraMode::kSceneOrbit);
		REX::DEBUG("[Camera] inspection orbit engaged (external consumer)");
		return true;
	}

	void CameraService::ReleaseInspectionOrbit()
	{
		// Drop the final hold first under lock so ReleaseStateOverride cannot self-trigger or underflow.
		bool releaseOverride = false;
		{
			std::scoped_lock l{ lock };
			if (ownership.inspectionOrbitHolds != 0 && --ownership.inspectionOrbitHolds == 0) {
				releaseOverride = true;
			}
		}
		if (releaseOverride) {
			ReleaseStateOverride();
			REX::DEBUG("[Camera] inspection orbit released (external consumer)");
		}
	}

	void CameraService::OnStopAll()
	{
		taskEpoch.fetch_add(1, std::memory_order_acq_rel);
		modeEpoch.fetch_add(1, std::memory_order_acq_rel);
		Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
		const auto prevMode = driverMode.exchange(DriverMode::kNone, std::memory_order_acq_rel);
		if (prevMode == DriverMode::kSceneOrbit || prevMode == DriverMode::kSceneOrbitPaused) {
			Input::InputService::GetSingleton().SetMouseCapture(false);
		}
		pendingSyncArmed.store(false, std::memory_order_release);
		{
			std::scoped_lock dl{ driveLock };
			frameSubjects.clear();  // a stale seed must not frame a post-load scene
			trackedSubjects.clear();
			castBoneCache.Clear();
			lastDriveNs = 0;
			ClearLastOrbitPoseLocked();
			exitHandback = {};
			prevKeyA = false;
			prevKeyD = false;
			exitGlide.Reset();
			orbitCamera.Reset();
		}
		if (nativeFreeCamActive.exchange(false, std::memory_order_relaxed)) {
			QueueTask([]() { Bridge::SetNativeFreeCam(false); });
		}
		playerFreeCamHeld.store(false, std::memory_order_relaxed);
		playerFreeCamReturn.store(PlayerFreeCamReturn::kNone, std::memory_order_relaxed);
		std::scoped_lock l{ lock };
		ownership = {};
		pendingThirdPersonSync = {};
		holdArmed.store(false, std::memory_order_relaxed);
		suppressBounce.store(false, std::memory_order_relaxed);
	}

	void CameraService::OnPostLoad()
	{
		QueueTask([this]() {
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			const bool leaked = camera->QCameraEquals(RE::CameraState::kFreeFly) ||
			                    camera->QCameraEquals(RE::CameraState::kFreeWalk) ||
			                    camera->QCameraEquals(RE::CameraState::kAutoVanity);
			if (!leaked) {
				return;
			}
			Bridge::SetNativeFreeCam(false);
			if (Bridge::PlayerIsPilot()) {
				camera->SetCameraState(RE::CameraState::kFirstPerson);  // Force* strands a seated pilot
				REX::INFO("[Camera] recovered a leaked scene-camera state after load (restored cockpit)");
			} else {
				// A saved free-camera pose survives a direct third-person handback. Re-enter
				// first person for one game update to reset the native camera, then pull back.
				camera->ForceFirstPerson();
				QueueTask([this]() {
					if (suppressBounce.load(std::memory_order_relaxed)) {
						return;
					}
					if (auto* cam = RE::PlayerCamera::GetSingleton()) {
						cam->ForceThirdPerson();
						Bridge::ApplyThirdPersonZoom(*cam, Bridge::kThirdPersonZoomMax, Bridge::kThirdPersonZoomMax, /*a_snapCurrent*/ true);
						REX::INFO("[Camera] recovered a leaked scene-camera state after load (reset third person)");
					}
				});
			}
		});
	}

	void CameraService::Tick()
	{
		const DriverMode mode = driverMode.load(std::memory_order_acquire);
		if (mode == DriverMode::kSceneOrbit && !Bridge::FreeFlyHooksInstalled()) {
			DriveSceneOrbit();
		} else if (mode == DriverMode::kFirstPersonExitGlide) {
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera || !camera->QCameraEquals(RE::CameraState::kFreeFly)) {
				FinishFirstPersonExitGlide();
			}
		}

		if (pendingSyncArmed.load(std::memory_order_acquire)) {
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera || !RawLayoutSupport()) {
				pendingSyncArmed.store(false, std::memory_order_release);
				std::scoped_lock l{ lock };
				pendingThirdPersonSync = {};
			} else if (camera->QCameraEquals(RE::CameraState::kPCTransition)) {
				const std::uint64_t nowMs = Util::FrameTime::Get().ActiveNow();
				std::scoped_lock l{ lock };
				if (!pendingThirdPersonSync.active ||
					(nowMs > pendingThirdPersonSync.armedMs && nowMs - pendingThirdPersonSync.armedMs > kPendingSyncTimeoutMs)) {
					pendingThirdPersonSync = {};
					pendingSyncArmed.store(false, std::memory_order_release);
				} else {
					// Preserve any live mouse turn or scroll wheel change the player made during the glide.
					Bridge::ReadThirdPersonTransitionLive(
						*camera,
						pendingThirdPersonSync.yaw,
						pendingThirdPersonSync.currentZoom,
						pendingThirdPersonSync.targetZoom,
						pendingThirdPersonSync.restoreZoom);
				}
			} else if (camera->QCameraEquals(RE::CameraState::kThirdPerson)) {
				PendingThirdPersonSync sync{};
				{
					std::scoped_lock l{ lock };
					sync = pendingThirdPersonSync;
					pendingThirdPersonSync = {};
					pendingSyncArmed.store(false, std::memory_order_release);
				}
				if (sync.active &&
					Bridge::ApplyThirdPersonPostTransition(*camera, sync.yaw, sync.restoreZoom, sync.currentZoom, sync.targetZoom)) {
					REX::TRACE("[Camera] re-synced third-person yaw ({:.3f} rad) after kPCTransition handoff", sync.yaw);
				}
			} else {
				std::scoped_lock l{ lock };
				pendingThirdPersonSync = {};
				pendingSyncArmed.store(false, std::memory_order_release);
			}
		}

		if (!holdArmed.load(std::memory_order_relaxed) || suppressBounce.load(std::memory_order_relaxed)) {
			return;
		}
		if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && camera->IsInFirstPerson()) {
			camera->ForceThirdPerson();
			REX::TRACE("[Camera] bounced back to third person mid-lock");
		}
	}
}
