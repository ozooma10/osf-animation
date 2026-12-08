#pragma once

#include "Camera/OrbitCamera.h"
#include "Camera/StarfieldCameraBridge.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace RE { class PlayerCamera; }

namespace OSF::Camera
{
	enum class CameraMode : std::uint8_t
	{
		kFreeFly,      // engine-native `tfc`; engine routes WASD/mouse
		kVanityOrbit,  // RE::CameraState::kAutoVanity
		kSceneOrbit    // self-driven orbit; we write the FreeFly transform
	};

	// Two impositions compose: the third-person hold (SetStandaloneLock) and the state override
	// (Acquire/Release), which suppresses the hold's first-person bounce. One prior-POV baseline is
	// captured by whichever engages first and restored when the last releases.
	class CameraService
	{
	public:
		static CameraService& GetSingleton();

		// Gates features that write runtime-verified PlayerCamera/FreeFly fields for this game build.
		void SetRawLayoutSupport(bool a_enabled);
		[[nodiscard]] bool RawLayoutSupport() const;

		// Applies live user camera preferences from OSF Settings (thread-safe; takes effect immediately).
		void ApplySettings(const OrbitUserSettings& a_settings);

		// Installs verified vfunc hooks on FreeFlyCameraState (Update/GetRotation/GetTranslation)
		// so kSceneOrbit drives the camera in lockstep with Starfield's camera pass. Idempotent.
		bool InstallHooks();

		// Ref-counted; each true must be matched by one false.
		void SetStandaloneLock(bool a_enable);

		void SeedThirdPersonZoom(float a_distance, bool a_snapCurrent = false);

		// One-shot first->third person kick; takes no hold. Skipped while a state override owns the camera.
		void KickToThirdPerson();

		// Ref-counted; each Acquire must be matched by one Release. SetLiveCameraState retargets without touching the count.
		void AcquireStateOverride();
		void SetLiveCameraState(CameraMode a_mode);
		void ReleaseStateOverride();

		// Consumed by the next scene-orbit enter; form IDs are resolved at enter time, after placement. Empty -> player.
		void SetOrbitFrameSubjects(std::vector<std::uint32_t> a_actorIds);

		// Player MMB/R3 toggle as one paired state-override hold. Game thread only.
		void ToggleFreeCam();

		// The player toggle lives outside the scene's undo ledger; called on input-grant release so it can't outlive its scene.
		void ForcePlayerFreeCamOff();

		// Absolute-world camera transforms are unusable while the player's ship is in space. Game thread only.
		[[nodiscard]] bool SceneOrbitAvailable() const;

		// Last pose DriveSceneOrbit wrote; false when not driving or the drive lock is busy (callers skip, don't stall).
		bool SceneOrbitPose(float (&a_pos)[3], float (&a_fwd)[3]);

		// External inspection orbit shares camera composition with scene overrides.
		// Each successful acquisition needs one release; world replacement revokes every hold.
		bool AcquireInspectionOrbit(std::vector<std::uint32_t> a_frameSubjects);
		void ReleaseInspectionOrbit();

		void Tick();

		// Drops every imposition without forcing a mode; the loaded save is authoritative.
		void OnStopAll();

		// After OnStopAll: a load can land in a leaked alt camera state with no driver (stuck at the origin); force third person.
		void OnPostLoad();

	private:
		enum class PlayerFreeCamReturn : std::uint8_t
		{
			kNone,
			kSceneOrbit,
			kVanityOrbit
		};

		enum class DriverMode : std::uint8_t
		{
			kNone,
			kSceneOrbit,
			kSceneOrbitPaused,
			kFirstPersonExitGlide
		};

		struct OrbitPoseSnapshot
		{
			bool  valid{ false };
			void* state{ nullptr };
			Vec3  pos{};
			Vec3  fwd{};
			Quat4 quat{ 1.0f, 0.0f, 0.0f, 0.0f };
			float yaw{ 0.0f };
			float pitch{ 0.0f };
		};

		struct OwnershipState
		{
			Bridge::CameraBaseline baseline{};
			int                    holdCount{ 0 };
			int                    overrideCount{ 0 };
			std::uint32_t          inspectionOrbitHolds{ 0 };
		};

		struct PendingThirdPersonSync
		{
			bool          active{ false };
			float         yaw{ 0.0f };
			bool          restoreZoom{ false };
			float         currentZoom{ 0.0f };
			float         targetZoom{ 0.0f };
			std::uint64_t armedNs{ 0 };
		};

		// Generation-gated; OnStopAll advances the epoch so tasks queued for the discarded world are no-ops.
		void QueueTask(std::function<void()> a_task);

		// Game thread, lock held.
		void CaptureBaselineLocked(RE::PlayerCamera& a_camera);
		void RestoreBaseline();

		// Hardware & driver teardown helpers.
		void ExitNativeFreeCamHardware();
		void StopOrbitDriver(bool a_captureExitHandback);
		void ReconcilePlayerFreeCamOnSceneRetarget();
		void ArmPendingThirdPersonSync(float a_yaw, bool a_restoreZoom, float a_curZoom, float a_tgtZoom);

		// driveLock held.
		void PublishFreeFlyPoseLocked(
			void*        a_state,
			const Vec3&  a_pos,
			const Vec3&  a_fwd,
			const Quat4& a_quat,
			float        a_yaw,
			float        a_pitch);
		void PublishFreeFlyPoseLocked(void* a_state, const OrbitPose& a_pose);

		// ToggleFreeCameraMode enters kFreeWalk and sets renderer/input flags; scene-orbit then switches to driven kFreeFly.
		void NativeFreeCamEnter(bool a_gamepadPassthrough);
		void NativeFreeCamExit();
		void RestoreAfterPlayerFreeCam(PlayerFreeCamReturn a_mode);
		void CancelExitHandback();
		void FinishFirstPersonExitGlide();

		void DriveSceneOrbit(void* a_state = nullptr);
		void DriveExitGlide(void* a_state);
		bool ReadActivePoseRotation(void* a_state, Quat4& a_outQuat);
		bool ReadActivePoseTranslation(void* a_state, Vec3& a_outPos);

		static void OnFreeFlyUpdate(void* a_state);
		static bool OnFreeFlyGetRotation(void* a_state, Quat4& a_outQuat);
		static bool OnFreeFlyGetTranslation(void* a_state, Vec3& a_outPos);

		std::mutex                  lock;
		OwnershipState              ownership;                       // guarded by lock
		PendingThirdPersonSync      pendingThirdPersonSync;          // guarded by lock
		std::atomic<std::uint64_t>  taskEpoch{ 1 };
		std::atomic<std::uint64_t>  modeEpoch{ 0 };
		std::atomic<bool>           holdArmed{ false };              // mirror of ownership.holdCount > 0 (once armed)
		std::atomic<bool>           suppressBounce{ false };         // mirror of ownership.overrideCount > 0
		std::atomic<bool>           nativeFreeCamActive{ false };
		std::atomic<bool>           playerFreeCamHeld{ false };
		std::atomic<PlayerFreeCamReturn> playerFreeCamReturn{ PlayerFreeCamReturn::kNone };
		std::atomic<DriverMode>     driverMode{ DriverMode::kNone };
		std::atomic<bool>           seamlessExitEnabled{ true };
		std::atomic<bool>           pendingSyncArmed{ false };

		std::mutex                  driveLock;                       // serializes DriveSceneOrbit / DriveExitGlide
		std::uint64_t               lastDriveNs{ 0 };                // guarded by driveLock
		OrbitUserSettings           userSettings;                    // guarded by driveLock
		OrbitCamera                 orbitCamera;                     // guarded by driveLock
		OrbitPoseSnapshot           lastOrbitPose;                   // guarded by driveLock
		OrbitPoseSnapshot           exitHandback;                    // guarded by driveLock
		std::vector<std::uint32_t>  frameSubjects;                   // guarded by driveLock
		std::vector<std::uint32_t>  trackedSubjects;                 // guarded by driveLock
		bool                        prevKeyA{ false };               // guarded by driveLock
		bool                        prevKeyD{ false };               // guarded by driveLock
		OrbitExitGlide              exitGlide;                       // guarded by driveLock
		std::uint64_t               exitGlideLastNs{ 0 };            // guarded by driveLock
		bool                        exitGlideFinishing{ false };     // guarded by driveLock
	};
}
