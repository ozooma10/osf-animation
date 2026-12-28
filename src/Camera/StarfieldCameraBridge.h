#pragma once

#include "Camera/OrbitCamera.h"

#include "RE/N/NiAVObject.h"
#include "RE/N/NiSmartPointer.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace RE
{
	class PlayerCamera;
	class PlayerCharacter;
	class Setting;
}

namespace OSF::Camera::Bridge
{
	inline constexpr std::uint32_t kNativeFreeCamState = 13u;  // RE::CameraState::kFreeWalk
	// Normalized zoom [0..2], not meters; <= 0 trips ForceFirstPerson.
	inline constexpr float         kThirdPersonZoomMin = 0.1f;
	inline constexpr float         kThirdPersonZoomMax = 2.0f;
	inline constexpr std::uint32_t kExitThirdPersonGlideMs = 360u;

	struct FreeFlyHookCallbacks
	{
		void (*onUpdate)(void* a_state){ nullptr };
		bool (*onGetRotation)(void* a_state, Quat4& a_outQuat){ nullptr };
		bool (*onGetTranslation)(void* a_state, Vec3& a_outPos){ nullptr };
	};

	struct CameraBaseline
	{
		bool          captured{ false };
		bool          wasFirstPerson{ false };
		bool          hasThirdPersonZoom{ false };
		float         currentZoom{ 0.0f };
		float         targetZoom{ 0.0f };
		std::uint32_t stateIndex{ 0xFFFFFFFFu };  // >= kTotal = unknown
		std::vector<std::uint32_t> stateStack;    // engine states waiting beneath stateIndex, bottom to top
	};

	struct CastSample
	{
		bool                                          valid{ false };
		Vec3                                          centroid{};
		float                                         minFeetZ{ 0.0f };
		float                                         spread{ 0.0f };
		bool                                          hasLongAxis{ false };
		float                                         longAxisX{ 0.0f };
		float                                         longAxisY{ 0.0f };
		std::array<OrbitActorAnchor, kMaxOrbitActors> actors{};
		std::uint8_t                                  actorCount{ 0 };
	};

	struct CastBoneCacheEntry
	{
		std::uint32_t                 formId{ 0 };
		const RE::NiAVObject*         rootPtr{ nullptr };
		RE::NiPointer<RE::NiAVObject> hips;
		RE::NiPointer<RE::NiAVObject> head;
	};

	struct CastBoneCache
	{
		std::array<CastBoneCacheEntry, kMaxOrbitActors> entries{};
		std::uint8_t                                    count{ 0 };

		void Clear() noexcept
		{
			for (std::uint8_t i = 0; i < count; ++i) {
				entries[i] = {};
			}
			count = 0;
		}
	};

	[[nodiscard]] void* VerifiedFreeFlyState(const RE::PlayerCamera& a_camera);

	// Installs verified vfunc hooks on FreeFlyCameraState and probes CheckCameraCollision. Idempotent.
	bool InstallFreeFlyHooks(const FreeFlyHookCallbacks& a_callbacks);
	[[nodiscard]] bool FreeFlyHooksInstalled();

	// OrbitCollisionProbe backed by PlayerCamera::CheckCameraCollision (a_userData = RE::PlayerCamera*).
	float ProbeWorldCollision(const Vec3& a_pivot, const Vec3& a_desiredPos, float a_sphereRadius, void* a_userData);

	// Enter calls ToggleFreeCameraMode(kFreeWalk); exit clears flags only so caller handback owns POV.
	void SetNativeFreeCam(bool a_on);

	[[nodiscard]] Quat4 OrientationQuat(float a_yaw, float a_pitch);
	void WriteFreeFlyPose(void* a_state, const Vec3& a_pos, const Quat4& a_quat);
	void ZeroFreeFlyIntegration(void* a_state);
	bool WriteFreeWalkPose(void* a_state, const Vec3& a_pos, float a_orbitYaw, float a_orbitPitch);
	bool ReadLiveCameraRay(const RE::PlayerCamera& a_camera, Vec3& a_outPos, Vec3& a_outFwd);

	// Writes ThirdPersonState zoom offsets; when a_snapCurrent is true, keeps savedZoomOffset aligned too.
	void ApplyThirdPersonZoom(RE::PlayerCamera& a_camera, float a_curZoom, float a_targetZoom, bool a_snapCurrent);
	bool ReadThirdPersonTransitionLive(
		RE::PlayerCamera& a_camera,
		float&            a_inOutYaw,
		float&            a_outCurZoom,
		float&            a_outTgtZoom,
		bool&             a_outHasZoom);
	bool ApplyThirdPersonPostTransition(
		RE::PlayerCamera& a_camera,
		float             a_sfYaw,
		bool              a_restoreZoom,
		float             a_curZoom,
		float             a_tgtZoom);

	// Launches Starfield's native kPCTransition from the frozen final kFreeFly pose into an angle-synced kThirdPerson.
	bool StartThirdPersonExitTransition(
		RE::PlayerCamera& a_camera,
		const Vec3&       a_fromPos,
		const Quat4&      a_fromQuat,
		float             a_orbitYaw,
		float             a_orbitPitch,
		bool              a_restoreZoom,
		float             a_curZoom,
		float             a_tgtZoom,
		float&            a_outSfYaw);

	[[nodiscard]] CameraBaseline CaptureBaselineFromEngine(RE::PlayerCamera& a_camera);
	[[nodiscard]] std::uint32_t  ResolveEffectivePriorState(const CameraBaseline& a_baseline);
	[[nodiscard]] bool           IsEngineAltState(std::uint32_t a_stateIndex);
	void RestoreBaselineToEngine(RE::PlayerCamera& a_camera, const CameraBaseline& a_baseline);
	// Every SetCameraState during a scene leaves an entry on the engine's state stack. Dialogue, furniture and
	// bleedout cameras exit to the top entry, so a leftover free-camera state strands the player there.
	void RestoreStateStack(RE::PlayerCamera& a_camera, std::span<const std::uint32_t> a_stateIndices);

	bool       SamplePlayerEyeTarget(const RE::PlayerCharacter* a_player, Vec3& a_outPos, Quat4& a_outQuat);
	CastSample SampleCastGeometry(
		const std::vector<std::uint32_t>& a_ids,
		bool                              a_withSpreadAndAxis,
		CastBoneCache*                    a_cache = nullptr);

	[[nodiscard]] bool  PlayerIsPilot();
	[[nodiscard]] bool  PlayerShipInSpace();
	[[nodiscard]] RE::Setting* ThirdPersonCameraCollision();
	[[nodiscard]] bool  InvertLookY();
	[[nodiscard]] float MouseSensitivityScale();
}
