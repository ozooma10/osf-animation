#pragma once

#include "Camera/OrbitCamera.h"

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
		// Generation-gated; OnStopAll advances the epoch so tasks queued for the discarded world are no-ops.
		void QueueTask(std::function<void()> a_task);

		enum class PlayerFreeCamReturn : std::uint8_t
		{
			kNone,
			kSceneOrbit,
			kVanityOrbit
		};

		// Game thread, lock held.
		void CaptureBaseline(RE::PlayerCamera& a_camera);
		void RestoreBaseline();

		// ToggleFreeCameraMode enters kFreeWalk and sets renderer/input flags; scene-orbit then switches to driven kFreeFly.
		void NativeFreeCamEnter(bool a_gamepadPassthrough);
		void NativeFreeCamExit();
		void RestoreAfterPlayerFreeCam(PlayerFreeCamReturn a_mode);
		void CancelExitHandback();
		void FinishFirstPersonExitGlide();

		void DriveSceneOrbit(void* a_state = nullptr);
		void DriveExitGlide(void* a_state);
		bool ReadActiveOrbitRotation(void* a_state, float (&a_outQuat)[4]);
		bool ReadActiveOrbitTranslation(void* a_state, float (&a_outPos)[3]);

		static void FreeFlyUpdateThunk(void* a_this, void* a_nextState);
		static void FreeFlyGetRotationThunk(void* a_this, void* a_outQuat);
		static void FreeFlyGetTranslationThunk(void* a_this, void* a_outPos);

		std::mutex lock;
		std::atomic<std::uint64_t> taskEpoch{ 1 };
		std::atomic<std::uint64_t> modeEpoch{ 0 };
		std::atomic<bool> holdArmed{ false };
		std::atomic<bool> suppressBounce{ false };
		bool baselineCaptured = false;
		bool baselineWasFirstPerson = false;
		bool baselineHasThirdPersonZoom = false;
		float baselineCurrentZoom = 0.0f;
		float baselineTargetZoom = 0.0f;
		std::uint32_t baselineStateIndex = 0xFFFFFFFFu;  // >= kTotal = unknown
		int  holdCount = 0;
		int  overrideCount = 0;

		std::atomic<bool> nativeFreeCamActive{ false };
		std::atomic<bool> playerFreeCamHeld{ false };
		std::atomic<PlayerFreeCamReturn> playerFreeCamReturn{ PlayerFreeCamReturn::kNone };
		std::uint32_t inspectionOrbitHolds = 0;  // guarded by lock

		std::atomic<bool> freeFlyHooksInstalled{ false };
		std::atomic<bool> orbitDriving{ false };
		std::atomic<bool> exitGlideActive{ false };
		std::mutex        driveLock;              // serializes DriveSceneOrbit across main/inspection callers
		std::uint64_t     lastDriveNs = 0;
		OrbitUserSettings userSettings;           // guarded by driveLock
		std::atomic<bool> seamlessExitEnabled{ true };
		OrbitCamera       orbitCamera;
		// Guarded by driveLock; validity resets on each enter so a new session can't serve the previous pose.
		bool              lastOrbitPoseValid = false;
		void*             lastOrbitState = nullptr;
		float             lastOrbitPos[3] = {};
		float             lastOrbitFwd[3] = {};
		float             lastOrbitQuat[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
		float             lastOrbitYaw = 0.0f;
		float             lastOrbitPitch = 0.0f;
		std::vector<std::uint32_t> frameSubjects;    // pending cast seed; guarded by driveLock
		std::vector<std::uint32_t> trackedSubjects;  // active cast for live bone-centroid tracking; guarded by driveLock
		bool                       prevKeyA = false; // A/D press-edge tracking; guarded by driveLock
		bool                       prevKeyD = false;

		struct ExitHandbackSnapshot
		{
			bool  valid{ false };
			Vec3  pos{};
			Quat4 quat{};
			float yaw{ 0.0f };
			float pitch{ 0.0f };
		};
		ExitHandbackSnapshot exitHandback;           // captured when exiting kSceneOrbit; guarded by driveLock
		OrbitExitGlide       exitGlide;              // smooth 1st-person exit swoop; guarded by driveLock
		std::uint64_t        exitGlideLastNs = 0;    // guarded by driveLock
		bool                 exitGlideFinishing = false;

		struct PendingThirdPersonSync
		{
			bool          active{ false };
			float         yaw{ 0.0f };
			bool          restoreZoom{ false };
			float         currentZoom{ 0.0f };
			float         targetZoom{ 0.0f };
			std::uint64_t armedNs{ 0 };
		};
		std::atomic<bool>      pendingSyncArmed{ false };
		PendingThirdPersonSync pendingThirdPersonSync;  // guarded by lock
	};
}
