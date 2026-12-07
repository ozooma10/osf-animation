#include "Util/NativeMainThreadQueue.h"
#include "Camera/CameraService.h"

#include "Input/InputService.h"
#include "Player/PlayerInputLockService.h"
#include "Util/Hooking.h"
#include "Util/MonotonicClock.h"
#include "REL/THook.h"
#include "RE/P/ThirdPersonState.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace OSF::Camera
{
	namespace
	{
		constexpr std::uint32_t kNativeFreeCamState = 13;  // RE::CameraState::kFreeWalk
		std::atomic<bool> g_rawCameraLayoutsAvailable{ false };

		// PlayerCamera free-cam flags: +0x2dd = authoritative active gate (the console handler reads it), +0x2e5 = entered.
		constexpr std::ptrdiff_t kFreeCamGateOffset = 0x2dd;
		constexpr std::ptrdiff_t kFreeCamEnteredOffset = 0x2e5;

		std::uint8_t* FreeCamFlag(std::ptrdiff_t a_off)
		{
			if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire)) {
				return nullptr;
			}
			auto* camera = RE::PlayerCamera::GetSingleton();
			return camera ? reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::byte*>(camera) + a_off) : nullptr;
		}

		// Exit clears the flags only, never ToggleFreeCameraMode's exit; the caller's handback restores the POV.
		void SetNativeFreeCam(bool a_on)
		{
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			auto* gate = FreeCamFlag(kFreeCamGateOffset);
			auto* entered = FreeCamFlag(kFreeCamEnteredOffset);
			if (!gate || !entered) {
				return;
			}
			if (a_on) {
				if (*entered == 0) {
					camera->ToggleFreeCameraMode(kNativeFreeCamState, false);
				}
				return;
			}
			*gate = 0;
			*entered = 0;
		}

		// FreeFly state: position NiPoint3 world meters @+0x70, NiQuaternion (w,x,y,z) @+0x7c.
		constexpr std::ptrdiff_t kFreeFlyPosOffset = 0x70;
		constexpr std::ptrdiff_t kFreeFlyRotOffset = 0x7c;

		// Verified 1.16.244 FreeWalkCameraState (RE::VTABLE::FreeWalkCameraState[0], ID 459737):
		// position NiPoint3 @+0x70, pitch (rad, + = down) @+0x7c, yaw (rad, CW from +Y) @+0x80.
		constexpr std::ptrdiff_t kFreeWalkPosOffset = 0x70;
		constexpr std::ptrdiff_t kFreeWalkPitchOffset = 0x7c;
		constexpr std::ptrdiff_t kFreeWalkYawOffset = 0x80;

		// Verified 1.16.244 TESCameraState / ThirdPersonState / PlayerCameraTransitionState offsets.
		constexpr std::size_t    kCameraStateBeginSlot = 10;
		constexpr std::ptrdiff_t kCameraStateRefCountOffset = 0x40;
		constexpr std::ptrdiff_t kThirdPersonFreeRotXOffset = 0x1e4;
		constexpr std::ptrdiff_t kThirdPersonFreeRotYOffset = 0x1e8;
		constexpr std::ptrdiff_t kThirdPersonTargetYawOffset = 0x22c;
		constexpr std::ptrdiff_t kThirdPersonCurrentYawOffset = 0x230;
		constexpr std::ptrdiff_t kTransitionDurationOffset = 0x60;
		constexpr std::ptrdiff_t kTransitionFromOffset = 0x68;
		constexpr std::ptrdiff_t kTransitionToOffset = 0x70;
		constexpr std::ptrdiff_t kTransitionEasingOffset = 0x78;
		constexpr std::ptrdiff_t kTransitionUpdateFromOffset = 0x7c;
		constexpr std::ptrdiff_t kTransitionUpdateToOffset = 0x7d;

		constexpr std::uint32_t kExitThirdPersonGlideMs = 360u;
		constexpr float         kExitFirstPersonGlideSecs = 0.32f;
		constexpr std::uint64_t kPendingSyncTimeoutNs = 1'500'000'000ULL;

		using FreeFlyUpdate_t = void(void*, void*);
		using FreeFlyGetRotation_t = void(void*, void*);
		using FreeFlyGetTranslation_t = void(void*, void*);

		constexpr std::size_t kFreeFlyUpdateSlot = 12;
		constexpr std::size_t kFreeFlyGetRotationSlot = 13;
		constexpr std::size_t kFreeFlyGetTranslationSlot = 14;

		// Verified 1.16.244 prologues on RE::VTABLE::FreeFlyCameraState[0] (ID 459741) and ThirdPersonState::Begin.
		constexpr std::array<std::uint8_t, 7>  kFreeFlyUpdatePrologue{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10 };
		constexpr std::array<std::uint8_t, 10> kFreeFlyGetRotPrologue{ 0xC5, 0xF8, 0x10, 0x41, 0x7C, 0xC5, 0xF8, 0x11, 0x02, 0xC3 };
		constexpr std::array<std::uint8_t, 9>  kFreeFlyGetTransPrologue{ 0xC5, 0xFB, 0x10, 0x41, 0x70, 0xC5, 0xFB, 0x11, 0x02 };
		constexpr std::array<std::uint8_t, 11> kThirdPersonBeginPrologue{
			0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57
		};

		// Verified 1.16.244 PlayerCamera::CheckCameraCollision (RVA 0x1e8dc20, AddressLib ID 113412).
		// Sweeps a Havok camera sphere from a_start -> a_inOutEnd using Starfield's camera collision filter
		// (ignoring characters/actors while colliding with walls, ceilings, floors, ship hulls, and solid furniture).
		using CheckCameraCollision_t = bool (*)(
			RE::PlayerCamera*   a_camera,
			const RE::NiPoint3* a_start,
			RE::NiPoint3*       a_inOutEnd,
			float               a_sphereRadius,
			void**              a_outHitRef,
			const RE::NiPoint3* a_midPoint,
			float               a_minDist);
		constexpr REL::ID                       kCheckCameraCollisionId{ 113412 };
		constexpr std::array<std::uint8_t, 11>  kCheckCameraCollisionPrologue{
			0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18
		};
		std::atomic<CheckCameraCollision_t>     g_checkCameraCollision{ nullptr };

		std::optional<REL::THookVFT<FreeFlyUpdate_t>>         g_freeFlyUpdateHook;
		std::optional<REL::THookVFT<FreeFlyGetRotation_t>>    g_freeFlyGetRotHook;
		std::optional<REL::THookVFT<FreeFlyGetTranslation_t>> g_freeFlyGetTransHook;

		float ProbeWorldCollision(const Vec3& a_pivot, const Vec3& a_desiredPos, float a_sphereRadius, void* a_userData)
		{
			const float dx = a_desiredPos.x - a_pivot.x;
			const float dy = a_desiredPos.y - a_pivot.y;
			const float dz = a_desiredPos.z - a_pivot.z;
			const float desiredDist = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (desiredDist <= 1e-3f) {
				return desiredDist;
			}

			auto* fn = g_checkCameraCollision.load(std::memory_order_acquire);
			auto* camera = static_cast<RE::PlayerCamera*>(a_userData);
			if (!fn || !camera) {
				return desiredDist;
			}

			const RE::NiPoint3 start{ a_pivot.x, a_pivot.y, a_pivot.z };
			RE::NiPoint3       end{ a_desiredPos.x, a_desiredPos.y, a_desiredPos.z };
			void*              hitRef = nullptr;
			if (!fn(camera, &start, &end, a_sphereRadius, &hitRef, nullptr, 0.0f)) {
				return desiredDist;
			}

			float hitDist = std::sqrt(
				(end.x - start.x) * (end.x - start.x) +
				(end.y - start.y) * (end.y - start.y) +
				(end.z - start.z) * (end.z - start.z));

			// Start-embedded guard (e.g. pivot grazing a bed mattress or chair back):
			// if the cast hits immediately at the origin (< 6 cm), retry starting 12 cm along the ray.
			if (hitDist < 0.06f && desiredDist > 0.35f) {
				const float        inv = 0.12f / desiredDist;
				const RE::NiPoint3 retryStart{ start.x + dx * inv, start.y + dy * inv, start.z + dz * inv };
				RE::NiPoint3       retryEnd{ a_desiredPos.x, a_desiredPos.y, a_desiredPos.z };
				void*              retryHitRef = nullptr;
				if (!fn(camera, &retryStart, &retryEnd, a_sphereRadius, &retryHitRef, nullptr, 0.0f)) {
					return desiredDist;
				}
				hitDist = 0.12f + std::sqrt(
					(retryEnd.x - retryStart.x) * (retryEnd.x - retryStart.x) +
					(retryEnd.y - retryStart.y) * (retryEnd.y - retryStart.y) +
					(retryEnd.z - retryStart.z) * (retryEnd.z - retryStart.z));
			}

			return std::clamp(hitDist, 0.0f, desiredDist);
		}

		// Normalized zoom [0..2], not meters; <= 0 trips ForceFirstPerson.
		constexpr float kThirdPersonZoomMin = 0.1f;
		constexpr float kThirdPersonZoomMax = 2.0f;

		constexpr float kOrbitCenterFwd = 0.5f;      // fallback meters toward the partner when no subjects exist
		constexpr float kOrbitCenterUp = 1.0f;       // fallback torso height (meters)
		constexpr float kDefaultIniMouseSens = 0.0212f;
		constexpr std::uint64_t kFocusCheckIntervalNs = 250'000'000ULL;

		bool InvertLookY()
		{
			// Cache the object, not the value: the Controls menu updates it in place.
			static const RE::Setting* setting = RE::GetINISetting("bInvertYValues:Controls");
			return setting && setting->GetType() == RE::Setting::Type::kBool && setting->GetBool();
		}

		float MouseSensitivityScale()
		{
			// Cache the Setting object, not its value: Controls menu updates it live.
			static const RE::Setting* setting = RE::GetINISetting("fMouseHeadingSensitivity:Controls");
			if (setting && setting->GetType() == RE::Setting::Type::kFloat) {
				const float cur = setting->GetFloat(false);
				const float def = setting->GetFloat(true);
				const float base = (std::isfinite(def) && def > 0.0f) ? def : kDefaultIniMouseSens;
				if (std::isfinite(cur) && cur > 0.0f) {
					return std::clamp(cur / base, 0.25f, 3.0f);
				}
			}
			return 1.0f;
		}

		// Game thread only. A pilot's camera lives in the ship state machine; Force*Person strands it.
		bool PlayerIsPilot()
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return false;
			}
			auto* ship = player->GetSpaceship();
			return ship && ship->GetSpaceshipPilot() == player;
		}

		RE::NiQuaternion OrientationQuat(float a_yaw, float a_pitch)
		{
			const RE::NiQuaternion qYaw = RE::NiQuaternion::AngleAxis(a_yaw, RE::NiPoint3{ 0.0f, 0.0f, 1.0f });
			const RE::NiQuaternion qPitch = RE::NiQuaternion::AngleAxis(a_pitch, RE::NiPoint3{ 1.0f, 0.0f, 0.0f });
			return qYaw * qPitch;
		}

		void WriteFreeFlyPose(void* a_state, const Vec3& a_pos, const Quat4& a_quat)
		{
			if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire) || !a_state) {
				return;
			}
			auto* base = reinterpret_cast<std::byte*>(a_state);
			auto* pos = reinterpret_cast<float*>(base + kFreeFlyPosOffset);
			pos[0] = a_pos.x;
			pos[1] = a_pos.y;
			pos[2] = a_pos.z;
			auto* rot = reinterpret_cast<float*>(base + kFreeFlyRotOffset);
			rot[0] = a_quat.w;
			rot[1] = a_quat.x;
			rot[2] = a_quat.y;
			rot[3] = a_quat.z;
		}

		void WriteFreeFlyTransform(void* a_state, const RE::NiPoint3& a_pos, float a_yaw, float a_pitch)
		{
			const RE::NiQuaternion q = OrientationQuat(a_yaw, a_pitch);
			WriteFreeFlyPose(a_state, { a_pos.x, a_pos.y, a_pos.z }, { q.w, q.x, q.y, q.z });
		}

		// FreeFlyCameraState::Update integrates move (SPEED @+0xac), roll (+0x8c/+0x90), lift (+0x94/+0x98),
		// accumulators (+0x9c..+0xa8), and FOV zoom (+0x68/+0x6c). Zero them so our lockstep pose is authoritative.
		void ZeroFreeFlyIntegration(void* a_state)
		{
			auto* sb = reinterpret_cast<std::byte*>(a_state);
			*reinterpret_cast<float*>(sb + 0x68) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x6c) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x8c) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x90) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x94) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x98) = 0.0f;
			*reinterpret_cast<float*>(sb + 0x9c) = 0.0f;
			*reinterpret_cast<float*>(sb + 0xa0) = 0.0f;
			*reinterpret_cast<float*>(sb + 0xa4) = 0.0f;
			*reinterpret_cast<float*>(sb + 0xa8) = 0.0f;
			*reinterpret_cast<float*>(sb + 0xac) = 0.0f;
		}

		bool VptrMatches(const void* a_obj, REL::ID a_vtblId)
		{
			if (!a_obj) {
				return false;
			}
			const auto liveVptr = *reinterpret_cast<const std::uintptr_t*>(a_obj);
			return liveVptr == a_vtblId.address();
		}

		// Reads live cameraRoot world position and unit forward vector (+Y row in Starfield's row-vector NiMatrix3).
		bool ReadLiveCameraRay(const RE::PlayerCamera& a_camera, Vec3& a_outPos, Vec3& a_outFwd)
		{
			if (!a_camera.cameraRoot) {
				return false;
			}
			const auto& world = a_camera.cameraRoot->world;
			const Vec3 pos{ world.translate.x, world.translate.y, world.translate.z };
			const Vec3 fwd{ world.rotate[1][0], world.rotate[1][1], world.rotate[1][2] };
			if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) ||
				!std::isfinite(fwd.x) || !std::isfinite(fwd.y) || !std::isfinite(fwd.z)) {
				return false;
			}
			const float len = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
			if (len <= 1e-4f || !std::isfinite(len)) {
				return false;
			}
			a_outPos = pos;
			a_outFwd = { fwd.x / len, fwd.y / len, fwd.z / len };
			return true;
		}

		// Seeds Starfield's FreeWalkCameraState (native TFC) directly from an orbit pose so MMB-ON has zero jump.
		bool WriteFreeWalkPose(void* a_state, const Vec3& a_pos, float a_orbitYaw, float a_orbitPitch)
		{
			if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire) ||
				!VptrMatches(a_state, RE::VTABLE::FreeWalkCameraState[0])) {
				return false;
			}
			float sfYaw = 0.0f;
			float sfPitch = 0.0f;
			OrbitToStarfieldAngles(a_orbitYaw, a_orbitPitch, sfYaw, sfPitch);

			auto* base = reinterpret_cast<std::byte*>(a_state);
			auto* pos = reinterpret_cast<float*>(base + kFreeWalkPosOffset);
			pos[0] = a_pos.x;
			pos[1] = a_pos.y;
			pos[2] = a_pos.z;
			*reinterpret_cast<float*>(base + kFreeWalkPitchOffset) = sfPitch;
			*reinterpret_cast<float*>(base + kFreeWalkYawOffset) = sfYaw;
			*reinterpret_cast<float*>(base + 0x68) = 0.0f;
			*reinterpret_cast<float*>(base + 0x6c) = 0.0f;
			return true;
		}

		// Intrusive BSTSmartPointer<TESCameraState> assignment matching Starfield's refcount at +0x40.
		void AssignCameraStatePtr(void** a_slot, void* a_newState)
		{
			void* oldState = *a_slot;
			if (oldState == a_newState) {
				return;
			}
			if (a_newState) {
				auto* newRef = reinterpret_cast<volatile LONG*>(
					reinterpret_cast<std::byte*>(a_newState) + kCameraStateRefCountOffset);
				InterlockedIncrement(newRef);
			}
			*a_slot = a_newState;
			if (oldState) {
				auto* oldRef = reinterpret_cast<volatile LONG*>(
					reinterpret_cast<std::byte*>(oldState) + kCameraStateRefCountOffset);
				if (InterlockedDecrement(oldRef) == 0) {
					using ScalarDtor_t = void (*)(void*, std::uint32_t);
					auto* vtbl = *reinterpret_cast<ScalarDtor_t**>(oldState);
					vtbl[0](oldState, 1u);
				}
			}
		}

		bool SyncThirdPersonOrientation(RE::PlayerCamera& a_camera, float a_orbitYaw, float a_orbitPitch, float& a_outSfYaw)
		{
			if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire)) {
				return false;
			}
			void* tpRaw = a_camera.cameraStates[RE::CameraState::kThirdPerson];
			if (!VptrMatches(tpRaw, RE::VTABLE::ThirdPersonState[0])) {
				return false;
			}
			float sfYaw = 0.0f;
			float sfPitch = 0.0f;
			OrbitToStarfieldAngles(a_orbitYaw, a_orbitPitch, sfYaw, sfPitch);

			auto* tpBytes = reinterpret_cast<std::byte*>(tpRaw);
			*reinterpret_cast<float*>(tpBytes + kThirdPersonTargetYawOffset) = sfYaw;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonCurrentYawOffset) = sfYaw;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotXOffset) = 0.0f;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotYOffset) = 0.0f;
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				player->data.angle.x = sfPitch;
			}
			a_outSfYaw = sfYaw;
			return true;
		}

		// Launches Starfield's native PlayerCameraTransitionState (kPCTransition) from the frozen final
		// kFreeFly orbit pose into a live, angle-synced kThirdPerson state using Hermite smoothstep.
		bool StartThirdPersonExitTransition(
			RE::PlayerCamera& a_camera,
			const Vec3&       a_fromPos,
			const Quat4&      a_fromQuat,
			float             a_orbitYaw,
			float             a_orbitPitch,
			bool              a_restoreZoom,
			float             a_curZoom,
			float             a_tgtZoom,
			float&            a_outSfYaw)
		{
			if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire)) {
				return false;
			}
			void* freeFly = a_camera.cameraStates[RE::CameraState::kFreeFly];
			void* thirdPerson = a_camera.cameraStates[RE::CameraState::kThirdPerson];
			void* transition = a_camera.cameraStates[RE::CameraState::kPCTransition];
			if (!VptrMatches(freeFly, RE::VTABLE::FreeFlyCameraState[0]) ||
				!VptrMatches(thirdPerson, RE::VTABLE::ThirdPersonState[0]) ||
				!VptrMatches(transition, RE::VTABLE::PlayerCameraTransitionState[0])) {
				return false;
			}

			const auto* tpVtbl = *reinterpret_cast<const std::uintptr_t* const*>(thirdPerson);
			if (!Util::Hooking::PrologueMatches(tpVtbl[kCameraStateBeginSlot], kThirdPersonBeginPrologue)) {
				return false;
			}

			// Freeze the final orbit pose inside FreeFlyCameraState so kPCTransition reads it as transitionFrom.
			ZeroFreeFlyIntegration(freeFly);
			WriteFreeFlyPose(freeFly, a_fromPos, a_fromQuat);

			// Mirror Starfield's own transition setup: configure kPCTransition, initialize transitionTo via Begin(),
			// seed zoom/orientation on ThirdPersonState, then enter kPCTransition (FreeFly::End does not touch pose).
			auto* trBytes = reinterpret_cast<std::byte*>(transition);
			AssignCameraStatePtr(reinterpret_cast<void**>(trBytes + kTransitionFromOffset), freeFly);
			AssignCameraStatePtr(reinterpret_cast<void**>(trBytes + kTransitionToOffset), thirdPerson);
			*reinterpret_cast<std::uint32_t*>(trBytes + kTransitionDurationOffset) = kExitThirdPersonGlideMs;
			*reinterpret_cast<std::uint32_t*>(trBytes + kTransitionEasingOffset) = 1u;  // Hermite smoothstep
			*reinterpret_cast<std::uint8_t*>(trBytes + kTransitionUpdateFromOffset) = 0u;
			*reinterpret_cast<std::uint8_t*>(trBytes + kTransitionUpdateToOffset) = 1u;

			using Begin_t = void (*)(void*);
			reinterpret_cast<Begin_t>(tpVtbl[kCameraStateBeginSlot])(thirdPerson);

			auto* tp = static_cast<RE::ThirdPersonState*>(thirdPerson);
			tp->zoomingInto1st = false;
			if (a_restoreZoom) {
				tp->currentZoomOffset = a_curZoom;
				tp->targetZoomOffset = a_tgtZoom;
				tp->savedZoomOffset = a_curZoom;
			} else if (!std::isfinite(tp->targetZoomOffset) || tp->targetZoomOffset < kThirdPersonZoomMin) {
				tp->currentZoomOffset = kThirdPersonZoomMin;
				tp->targetZoomOffset = kThirdPersonZoomMin;
				tp->savedZoomOffset = kThirdPersonZoomMin;
			}

			if (!SyncThirdPersonOrientation(a_camera, a_orbitYaw, a_orbitPitch, a_outSfYaw)) {
				return false;
			}

			a_camera.SetCameraState(RE::CameraState::kPCTransition);
			return true;
		}

		// Samples live player eye position and first-person eye orientation for seamless orbit -> 1st-person swoops.
		bool SamplePlayerEyeTarget(const RE::PlayerCharacter* a_player, Vec3& a_outPos, Quat4& a_outQuat)
		{
			if (!a_player || a_player->IsDeleted()) {
				return false;
			}
			const RE::NiPoint3 loc = a_player->data.location;
			if (!std::isfinite(loc.x) || !std::isfinite(loc.y) || !std::isfinite(loc.z)) {
				return false;
			}

			Vec3 eyePos{ loc.x, loc.y, loc.z + 1.62f };
			RE::NiPointer<RE::NiAVObject> root;
			{
				const auto loaded = a_player->loadedData.LockRead();
				if (*loaded) {
					root = (*loaded)->data3D;
				}
			}
			if (root) {
				static const auto* const headName = new RE::BSFixedString("C_Head");
				if (auto* obj = root->GetObjectByName(*headName)) {
					const RE::NiPoint3 p = obj->world.translate;
					if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
						const float dx = p.x - loc.x;
						const float dy = p.y - loc.y;
						const float dz = p.z - loc.z;
						if (dx * dx + dy * dy + dz * dz <= 6.25f) {
							// Offset slightly up from C_Head base toward eye level.
							eyePos = { p.x, p.y, p.z + 0.08f };
						}
					}
				}
			}

			const float yaw = std::isfinite(a_player->data.angle.z) ? -a_player->data.angle.z : 0.0f;
			const float pitch = std::isfinite(a_player->data.angle.x)
				? -std::clamp(a_player->data.angle.x, -1.25f, 1.25f)
				: 0.0f;
			const RE::NiQuaternion q = OrientationQuat(yaw, pitch);
			a_outPos = eyePos;
			a_outQuat = { q.w, q.x, q.y, q.z };
			return true;
		}

		// Game thread / camera job thread. Samples an actor's live hips and head bones so bone-locked
		// focus shifting (W/S hips<->face, A/D actor focus) tracks standing, kneeling, seated, and lying poses.
		bool SampleActorAnchor(const RE::Actor* a_actor, OrbitActorAnchor& a_out)
		{
			if (!a_actor || a_actor->IsDeleted()) {
				return false;
			}
			const RE::NiPoint3 loc = a_actor->data.location;
			if (!std::isfinite(loc.x) || !std::isfinite(loc.y) || !std::isfinite(loc.z)) {
				return false;
			}
			a_out.id = a_actor->formID;
			a_out.feetZ = loc.z;

			RE::NiPointer<RE::NiAVObject> root;
			{
				const auto loaded = a_actor->loadedData.LockRead();
				if (*loaded) {
					root = (*loaded)->data3D;
				}
			}
			if (root) {
				// Interned once; leaked intentionally so process teardown never releases into a destroyed pool.
				static const auto* const hipsName = new RE::BSFixedString("C_Hips");
				static const auto* const headName = new RE::BSFixedString("C_Head");

				const auto readBone = [&](const RE::BSFixedString& a_name, RE::NiPoint3& a_pt) -> bool {
					auto* obj = root->GetObjectByName(a_name);
					if (!obj) {
						return false;
					}
					const RE::NiPoint3 p = obj->world.translate;
					if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
						return false;
					}
					// Reject uninitialized origin bones or 1-frame stale post-teleport 3D.
					const float dx = p.x - loc.x;
					const float dy = p.y - loc.y;
					const float dz = p.z - loc.z;
					if (dx * dx + dy * dy + dz * dz > 6.25f) {
						return false;
					}
					a_pt = p;
					return true;
				};

				RE::NiPoint3 hips{}, head{};
				const bool hasHips = readBone(*hipsName, hips);
				const bool hasHead = readBone(*headName, head);
				if (hasHips && hasHead) {
					a_out.hips = { hips.x, hips.y, hips.z };
					a_out.head = { head.x, head.y, head.z };
					return true;
				}
				if (hasHips) {
					a_out.hips = { hips.x, hips.y, hips.z };
					a_out.head = { hips.x, hips.y, hips.z + 0.55f };
					return true;
				}
				if (hasHead) {
					a_out.hips = { head.x, head.y, head.z - 0.55f };
					a_out.head = { head.x, head.y, head.z };
					return true;
				}
			}
			a_out.hips = { loc.x, loc.y, loc.z + 0.85f };
			a_out.head = { loc.x, loc.y, loc.z + 1.50f };
			return true;
		}

		struct CastSample
		{
			bool  valid{ false };
			Vec3  centroid{};
			float minFeetZ{ 0.0f };
			float spread{ 0.0f };
			bool  hasLongAxis{ false };
			float longAxisX{ 0.0f };
			float longAxisY{ 0.0f };
			std::array<OrbitActorAnchor, kMaxOrbitActors> actors{};
			std::uint8_t actorCount{ 0 };
		};

		CastSample SampleCastGeometry(const std::vector<std::uint32_t>& a_ids, bool a_withSpreadAndAxis)
		{
			CastSample out;
			if (a_ids.empty()) {
				return out;
			}
			std::array<Vec3, kMaxOrbitActors> pts{};
			float minFeetZ = std::numeric_limits<float>::max();
			for (const std::uint32_t id : a_ids) {
				if (out.actorCount >= kMaxOrbitActors) {
					break;
				}
				if (const auto* subject = RE::TESForm::LookupByID<RE::Actor>(id)) {
					OrbitActorAnchor anchor{};
					if (SampleActorAnchor(subject, anchor)) {
						pts[out.actorCount] = {
							anchor.hips.x * 0.65f + anchor.head.x * 0.35f,
							anchor.hips.y * 0.65f + anchor.head.y * 0.35f,
							anchor.hips.z * 0.65f + anchor.head.z * 0.35f
						};
						out.actors[out.actorCount++] = anchor;
						minFeetZ = std::min(minFeetZ, anchor.feetZ);
					}
				}
			}
			if (out.actorCount == 0) {
				return out;
			}
			float cx = 0.0f, cy = 0.0f, cz = 0.0f;
			for (std::uint8_t i = 0; i < out.actorCount; ++i) {
				cx += pts[i].x;
				cy += pts[i].y;
				cz += pts[i].z;
			}
			const float n = static_cast<float>(out.actorCount);
			cx /= n;
			cy /= n;
			cz /= n;
			out.valid = true;
			out.centroid = { cx, cy, cz };
			out.minFeetZ = minFeetZ;

			if (a_withSpreadAndAxis) {
				float spread = 0.0f;
				float axX = 0.0f, axY = 0.0f, axLenSq = 0.0f;
				for (std::uint8_t i = 0; i < out.actorCount; ++i) {
					spread = std::max(spread, std::hypot(pts[i].x - cx, pts[i].y - cy));
					for (std::uint8_t j = i + 1; j < out.actorCount; ++j) {
						const float dx = pts[j].x - pts[i].x;
						const float dy = pts[j].y - pts[i].y;
						const float d2 = dx * dx + dy * dy;
						if (d2 > axLenSq) {
							axLenSq = d2;
							axX = dx;
							axY = dy;
						}
					}
				}
				out.spread = spread;
				out.hasLongAxis = axLenSq > 0.0f;
				out.longAxisX = axX;
				out.longAxisY = axY;
			}
			return out;
		}
	}

	CameraService& CameraService::GetSingleton()
	{
		static CameraService instance;
		return instance;
	}

	void CameraService::SetRawLayoutSupport(bool a_enabled)
	{
		g_rawCameraLayoutsAvailable.store(a_enabled, std::memory_order_release);
	}

	bool CameraService::RawLayoutSupport() const
	{
		return g_rawCameraLayoutsAvailable.load(std::memory_order_acquire);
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
		if (freeFlyHooksInstalled.load(std::memory_order_acquire)) {
			return true;
		}
		if (!RawLayoutSupport()) {
			return false;
		}
		auto* camera = RE::PlayerCamera::GetSingleton();
		void* state = camera ? camera->cameraStates[RE::CameraState::kFreeFly] : nullptr;
		if (!state) {
			REX::DEBUG("[Camera] FreeFlyCameraState not yet instantiated; deferring vfunc hooks");
			return false;
		}

		constexpr REL::ID kFreeFlyVtbl = RE::VTABLE::FreeFlyCameraState[0];
		const auto        liveVptr = *reinterpret_cast<const std::uintptr_t*>(state);
		const auto        expectedVptr = kFreeFlyVtbl.address();
		if (liveVptr != expectedVptr) {
			REX::WARN("[Camera] FreeFlyCameraState vptr {:#x} != AddressLib ID {} ({:#x}); refusing orbit vfunc hooks",
				liveVptr, kFreeFlyVtbl.id(), expectedVptr);
			return false;
		}

		const auto* vtbl = reinterpret_cast<const std::uintptr_t*>(liveVptr);
		const bool  okUpdate = Util::Hooking::PrologueMatches(vtbl[kFreeFlyUpdateSlot], kFreeFlyUpdatePrologue);
		const bool  okRot = Util::Hooking::PrologueMatches(vtbl[kFreeFlyGetRotationSlot], kFreeFlyGetRotPrologue);
		const bool  okTrans = Util::Hooking::PrologueMatches(vtbl[kFreeFlyGetTranslationSlot], kFreeFlyGetTransPrologue);
		if (!okUpdate || !okRot || !okTrans) {
			REX::WARN("[Camera] FreeFlyCameraState prologue mismatch (update={}, rot={}, trans={}); refusing orbit vfunc hooks",
				okUpdate, okRot, okTrans);
			return false;
		}

		g_freeFlyUpdateHook.emplace("[Camera] FreeFlyCameraState::Update", kFreeFlyVtbl, kFreeFlyUpdateSlot, &CameraService::FreeFlyUpdateThunk);
		g_freeFlyGetRotHook.emplace("[Camera] FreeFlyCameraState::GetRotation", kFreeFlyVtbl, kFreeFlyGetRotationSlot, &CameraService::FreeFlyGetRotationThunk);
		g_freeFlyGetTransHook.emplace("[Camera] FreeFlyCameraState::GetTranslation", kFreeFlyVtbl, kFreeFlyGetTranslationSlot, &CameraService::FreeFlyGetTranslationThunk);

		if (!g_freeFlyUpdateHook->Enable() || !g_freeFlyGetRotHook->Enable() || !g_freeFlyGetTransHook->Enable()) {
			if (g_freeFlyUpdateHook->GetEnabled()) g_freeFlyUpdateHook->Disable();
			if (g_freeFlyGetRotHook->GetEnabled()) g_freeFlyGetRotHook->Disable();
			if (g_freeFlyGetTransHook->GetEnabled()) g_freeFlyGetTransHook->Disable();
			g_freeFlyUpdateHook.reset();
			g_freeFlyGetRotHook.reset();
			g_freeFlyGetTransHook.reset();
			REX::WARN("[Camera] failed to enable FreeFlyCameraState vfunc hooks");
			return false;
		}

		freeFlyHooksInstalled.store(true, std::memory_order_release);
		REX::DEBUG("[Camera] installed FreeFlyCameraState vfunc hooks (Update/GetRotation/GetTranslation, vtable ID {})", kFreeFlyVtbl.id());

		if (!g_checkCameraCollision.load(std::memory_order_acquire)) {
			if (Util::Hooking::PrologueMatches(kCheckCameraCollisionId, kCheckCameraCollisionPrologue)) {
				g_checkCameraCollision.store(
					reinterpret_cast<CheckCameraCollision_t>(kCheckCameraCollisionId.address()),
					std::memory_order_release);
				REX::DEBUG("[Camera] verified PlayerCamera::CheckCameraCollision (ID {}) for orbit wall/ceiling collision",
					kCheckCameraCollisionId.id());
			} else {
				REX::WARN("[Camera] PlayerCamera::CheckCameraCollision (ID {}) prologue mismatch; orbit wall collision disabled",
					kCheckCameraCollisionId.id());
			}
		}
		return true;
	}

	void CameraService::FreeFlyUpdateThunk(void* a_this, void* a_nextState)
	{
		auto& svc = CameraService::GetSingleton();
		if (svc.orbitDriving.load(std::memory_order_acquire)) {
			svc.DriveSceneOrbit(a_this);
		} else if (svc.exitGlideActive.load(std::memory_order_acquire)) {
			svc.DriveExitGlide(a_this);
		}
		(*g_freeFlyUpdateHook)(a_this, a_nextState);
	}

	void CameraService::FreeFlyGetRotationThunk(void* a_this, void* a_outQuat)
	{
		auto& svc = CameraService::GetSingleton();
		if (a_outQuat &&
			(svc.orbitDriving.load(std::memory_order_acquire) || svc.exitGlideActive.load(std::memory_order_acquire))) {
			float q[4]{};
			if (svc.ReadActiveOrbitRotation(a_this, q)) {
				auto* out = reinterpret_cast<float*>(a_outQuat);
				out[0] = q[0];
				out[1] = q[1];
				out[2] = q[2];
				out[3] = q[3];
				// Keep [a_this + 0x7c] aligned with our exact quaternion after Update's internal delta step.
				auto* rot = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(a_this) + kFreeFlyRotOffset);
				rot[0] = q[0];
				rot[1] = q[1];
				rot[2] = q[2];
				rot[3] = q[3];
				return;
			}
		}
		(*g_freeFlyGetRotHook)(a_this, a_outQuat);
	}

	void CameraService::FreeFlyGetTranslationThunk(void* a_this, void* a_outPos)
	{
		auto& svc = CameraService::GetSingleton();
		if (a_outPos &&
			(svc.orbitDriving.load(std::memory_order_acquire) || svc.exitGlideActive.load(std::memory_order_acquire))) {
			float p[3]{};
			if (svc.ReadActiveOrbitTranslation(a_this, p)) {
				auto* out = reinterpret_cast<float*>(a_outPos);
				out[0] = p[0];
				out[1] = p[1];
				out[2] = p[2];
				auto* pos = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(a_this) + kFreeFlyPosOffset);
				pos[0] = p[0];
				pos[1] = p[1];
				pos[2] = p[2];
				return;
			}
		}
		(*g_freeFlyGetTransHook)(a_this, a_outPos);
	}

	bool CameraService::ReadActiveOrbitRotation(void* a_state, float (&a_outQuat)[4])
	{
		std::scoped_lock l{ driveLock };
		if (!lastOrbitPoseValid || lastOrbitState != a_state) {
			return false;
		}
		std::copy(std::begin(lastOrbitQuat), std::end(lastOrbitQuat), a_outQuat);
		return true;
	}

	bool CameraService::ReadActiveOrbitTranslation(void* a_state, float (&a_outPos)[3])
	{
		std::scoped_lock l{ driveLock };
		if (!lastOrbitPoseValid || lastOrbitState != a_state) {
			return false;
		}
		std::copy(std::begin(lastOrbitPos), std::end(lastOrbitPos), a_outPos);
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

	void CameraService::CaptureBaseline(RE::PlayerCamera& a_camera)
	{
		if (baselineCaptured) return;
		baselineWasFirstPerson = a_camera.IsInFirstPerson();
		baselineStateIndex = 0xFFFFFFFFu;
		for (std::uint32_t i = 0; i < RE::CameraState::kTotal; i++) {
			if (a_camera.QCameraEquals(static_cast<RE::CameraState>(i))) {
				baselineStateIndex = i;
				break;
			}
		}
		// Restarting a scene during a third-person exit transition should capture third person, never kPCTransition.
		if (baselineStateIndex == RE::CameraState::kPCTransition) {
			baselineStateIndex = RE::CameraState::kThirdPerson;
		}
		baselineHasThirdPersonZoom = false;
		if (baselineStateIndex == RE::CameraState::kThirdPerson) {
			const auto* thirdPerson = static_cast<RE::ThirdPersonState*>(a_camera.cameraStates[RE::CameraState::kThirdPerson]);
			if (thirdPerson && std::isfinite(thirdPerson->currentZoomOffset) && std::isfinite(thirdPerson->targetZoomOffset)) {
				baselineCurrentZoom = thirdPerson->currentZoomOffset;
				baselineTargetZoom = thirdPerson->targetZoomOffset;
				baselineHasThirdPersonZoom = true;
			}
		}
		baselineCaptured = true;
	}

	void CameraService::RestoreBaseline()
	{
		QueueTask([this]() {
			bool          wantFirst = false;
			std::uint32_t priorState = 0xFFFFFFFFu;
			bool restoreZoom = false;
			float currentZoom = 0.0f;
			float targetZoom = 0.0f;
			{
				std::scoped_lock l{ lock };
				// Another imposition (or an active native free-cam / exit glide handback) still owns the camera.
				if (holdCount > 0 || overrideCount > 0 || !baselineCaptured ||
					nativeFreeCamActive.load(std::memory_order_acquire) ||
					exitGlideActive.load(std::memory_order_acquire)) {
					return;
				}
				wantFirst = baselineWasFirstPerson;
				priorState = baselineStateIndex;
				restoreZoom = baselineHasThirdPersonZoom;
				currentZoom = baselineCurrentZoom;
				targetZoom = baselineTargetZoom;
				baselineHasThirdPersonZoom = false;
				baselineCaptured = false;
			}
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			if (wantFirst) {
				if (!camera->IsInFirstPerson()) {
					if (PlayerIsPilot()) {
						// ForceFirstPerson bails for a seated pilot; set the cockpit state directly.
						camera->SetCameraState(RE::CameraState::kFirstPerson);
						REX::DEBUG("[Camera] restored cockpit first person after scene camera release (pilot)");
					} else {
						camera->ForceFirstPerson();
						REX::DEBUG("[Camera] restored to first person after scene camera release");
					}
				}
				return;
			}
			// A scene can capture bleedout before the player recovers; check life state at release.
			if (priorState == RE::CameraState::kBleedout) {
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (!player) return;
				// ActorState documents the life-state field in actorState1 bits 17-20.
				const auto lifeState = static_cast<RE::ACTOR_LIFE_STATE>((player->actorState1 >> 17) & 0xF);
				if (lifeState != RE::ACTOR_LIFE_STATE::kBleedOut && lifeState != RE::ACTOR_LIFE_STATE::kEssentialDown) {
					priorState = RE::CameraState::kThirdPerson;
					REX::DEBUG("[Camera] discarded stale bleedout camera after scene camera release (life state {})", static_cast<std::uint32_t>(lifeState));
				}
			}
			// Hand engine-owned states (ship exterior, vehicle, furniture) back exactly; forcing on-foot third person strands the camera.
			const bool engineAltState = priorState < RE::CameraState::kTotal &&
			                            priorState != RE::CameraState::kFirstPerson &&
			                            priorState != RE::CameraState::kThirdPerson &&
			                            priorState != RE::CameraState::kPCTransition &&
			                            priorState != RE::CameraState::kFreeFly &&
			                            priorState != RE::CameraState::kFreeWalk &&
			                            priorState != RE::CameraState::kAutoVanity;
			if (engineAltState) {
				if (!camera->QCameraEquals(static_cast<RE::CameraState>(priorState))) {
					camera->SetCameraState(static_cast<RE::CameraState>(priorState));
					REX::DEBUG("[Camera] restored prior camera state {} after scene camera release", priorState);
				}
			} else if (!camera->IsInThirdPerson()) {
				camera->ForceThirdPerson();
				REX::DEBUG("[Camera] restored to third person after scene camera release");
			}
			if (restoreZoom) {
				// Native free-camera entry and POV changes reset these fields. Restore after the
				// mode handback, including when the engine already returned to third person.
				if (auto* thirdPerson = static_cast<RE::ThirdPersonState*>(camera->cameraStates[RE::CameraState::kThirdPerson])) {
					thirdPerson->currentZoomOffset = currentZoom;
					thirdPerson->targetZoomOffset = targetZoom;
					REX::DEBUG("[Camera] restored third-person zoom {} (target {})", currentZoom, targetZoom);
				}
			}
		});
	}

	void CameraService::SetStandaloneLock(bool a_enable)
	{
		if (a_enable) {
			{
				std::scoped_lock l{ lock };
				if (++holdCount != 1) {
					return;
				}
			}
			CancelExitHandback();
			QueueTask([this]() {
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (!camera) return;
				{
					std::scoped_lock l{ lock };
					if (holdCount == 0) return;
					CaptureBaseline(*camera);
					holdArmed.store(true, std::memory_order_relaxed);
				}
				if (suppressBounce.load(std::memory_order_relaxed)) {
					return;
				}
				if (nativeFreeCamActive.exchange(false, std::memory_order_acq_rel)) {
					Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
					SetNativeFreeCam(false);
					Player::PlayerInputLockService::GetSingleton().ClearAIDriven();
				}
				if (!camera->IsInThirdPerson()) {
					camera->ForceThirdPerson();
					REX::DEBUG("[Camera] forced to third person for standalone lock");
				}
			});
		} else {
			{
				std::scoped_lock l{ lock };
				if (holdCount == 0) {
					return;
				}
				if (--holdCount != 0) {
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
			if (PlayerIsPilot()) {
				REX::DEBUG("[Camera] first-person kick skipped — player is piloting a ship");
				return;
			}
			camera->ForceThirdPerson();
			// ForceThirdPerson resets zoom to 0, which re-trips ForceFirstPerson; snap the pull-back.
			SeedThirdPersonZoom(0.0f, /*snapCurrent*/ true);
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
			? std::clamp(a_distance, kThirdPersonZoomMin, kThirdPersonZoomMax)
			: kThirdPersonZoomMax;
		QueueTask([this, seed, a_snapCurrent]() {
			if (suppressBounce.load(std::memory_order_relaxed)) {
				return;
			}
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera) {
				return;
			}
			// Write the state directly; a tween frame mid-ForceThirdPerson must not skip the seed.
			auto* thirdPerson = static_cast<RE::ThirdPersonState*>(camera->cameraStates[RE::CameraState::kThirdPerson]);
			if (!thirdPerson) {
				return;
			}
			thirdPerson->targetZoomOffset = seed;
			if (a_snapCurrent) {
				thirdPerson->currentZoomOffset = seed;
			}
			REX::TRACE("[Camera] third-person start zoom seeded to {} (snapCurrent={})", seed, a_snapCurrent);
		});
	}

	void CameraService::AcquireStateOverride()
	{
		{
			std::scoped_lock l{ lock };
			if (++overrideCount != 1) {
				return;
			}
			suppressBounce.store(true, std::memory_order_relaxed);
		}
		CancelExitHandback();
		QueueTask([this]() {
			if (auto* camera = RE::PlayerCamera::GetSingleton()) {
				std::scoped_lock l{ lock };
				if (overrideCount > 0) CaptureBaseline(*camera);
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
				const bool wasDriving = orbitDriving.load(std::memory_order_relaxed);
				// Capture the live camera pose BEFORE switching to kFreeFly so fresh enters swoop seamlessly.
				bool liveCamValid = false;
				Vec3 liveCamPos{};
				Vec3 liveCamFwd{};
				if (!wasDriving && camera->cameraRoot) {
					const auto& world = camera->cameraRoot->world;
					// NiNode row 1 = world forward (+Y in model space; Starfield uses row-vector transforms).
					liveCamPos = { world.translate.x, world.translate.y, world.translate.z };
					liveCamFwd = { world.rotate[1][0], world.rotate[1][1], world.rotate[1][2] };
					liveCamValid =
						std::isfinite(liveCamPos.x) && std::isfinite(liveCamPos.y) && std::isfinite(liveCamPos.z) &&
						std::isfinite(liveCamFwd.x) && std::isfinite(liveCamFwd.y) && std::isfinite(liveCamFwd.z);
				}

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
					} else if ((!wasDriving || trackedSubjects.empty()) && player) {
						trackedSubjects = { player->formID };
					}

					const CastSample sample = SampleCastGeometry(trackedSubjects, /*a_withSpreadAndAxis*/ true);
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

					const OrbitCollisionProbe probe = userSettings.wallCollision ? &ProbeWorldCollision : nullptr;
					orbitCamera.Enter(seed, probe, camera);
					if (!wasDriving) {
						lastDriveNs = 0;
						prevKeyA = false;
						prevKeyD = false;
					}
					lastOrbitPoseValid = false;
					lastOrbitState = nullptr;

					// Seed frame 0 immediately so FreeFly and SceneOrbitPose start valid without a 1-frame gap.
					if (void* state = camera->cameraStates[RE::CameraState::kFreeFly]) {
						ZeroFreeFlyIntegration(state);
						const OrbitPose p0 = orbitCamera.Step(0.0f, {});
						const RE::NiQuaternion q0 = OrientationQuat(p0.yaw, p0.pitch);
						WriteFreeFlyTransform(state, { p0.position.x, p0.position.y, p0.position.z }, p0.yaw, p0.pitch);
						lastOrbitState = state;
						lastOrbitPos[0] = p0.position.x;
						lastOrbitPos[1] = p0.position.y;
						lastOrbitPos[2] = p0.position.z;
						lastOrbitFwd[0] = p0.forward.x;
						lastOrbitFwd[1] = p0.forward.y;
						lastOrbitFwd[2] = p0.forward.z;
						lastOrbitQuat[0] = q0.w;
						lastOrbitQuat[1] = q0.x;
						lastOrbitQuat[2] = q0.y;
						lastOrbitQuat[3] = q0.z;
						lastOrbitYaw = p0.yaw;
						lastOrbitPitch = p0.pitch;
						lastOrbitPoseValid = true;
					}
				}
				orbitDriving.store(true, std::memory_order_release);
				Input::InputService::GetSingleton().SetMouseCapture(true);
				REX::DEBUG("[Camera] native-assisted scene orbit engaged");
			});
			return;
		}
		// Stop any TFC driver before vanity; the exit is queued unconditionally to cover a pending enter task.
		if (orbitDriving.exchange(false, std::memory_order_acq_rel)) {
			Input::InputService::GetSingleton().SetMouseCapture(false);
			std::scoped_lock dl{ driveLock };
			exitHandback = {};
			lastOrbitPoseValid = false;
			lastOrbitState = nullptr;
		}
		NativeFreeCamExit();
		QueueTask([this, myModeEpoch]() {
			if (!suppressBounce.load(std::memory_order_relaxed) ||
			    modeEpoch.load(std::memory_order_acquire) != myModeEpoch) {
				return;
			}
			if (orbitDriving.exchange(false, std::memory_order_acq_rel)) {
				Input::InputService::GetSingleton().SetMouseCapture(false);
				std::scoped_lock dl{ driveLock };
				exitHandback = {};
				lastOrbitPoseValid = false;
				lastOrbitState = nullptr;
			}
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
			bool  hadOrbitPose = false;
			Vec3  orbitPos{};
			float orbitYaw = 0.0f;
			float orbitPitch = 0.0f;
			if (a_gamepadPassthrough && orbitDriving.exchange(false, std::memory_order_acq_rel)) {
				Input::InputService::GetSingleton().SetMouseCapture(false);
				std::scoped_lock dl{ driveLock };
				if (lastOrbitPoseValid) {
					hadOrbitPose = true;
					orbitPos = { lastOrbitPos[0], lastOrbitPos[1], lastOrbitPos[2] };
					orbitYaw = lastOrbitYaw;
					orbitPitch = lastOrbitPitch;
				}
				lastOrbitPoseValid = false;
				lastOrbitState = nullptr;
			}
			if (nativeFreeCamActive.exchange(true, std::memory_order_relaxed)) {
				// orbit -> pure freefly must restore kFreeWalk; freefly -> orbit is finished by the caller's FreeFly task.
				if (a_gamepadPassthrough) {
					if (auto* camera = RE::PlayerCamera::GetSingleton()) {
						if (hadOrbitPose) {
							WriteFreeWalkPose(camera->cameraStates[RE::CameraState::kFreeWalk], orbitPos, orbitYaw, orbitPitch);
						}
						camera->SetCameraState(RE::CameraState::kFreeWalk);
					}
				}
				return;  // toggling again would exit
			}
			// Switch the on-foot player model before TFC changes the camera state.
			// After TFC, IsInFirstPerson() is false even if the first-person skin (floating arms) is still selected.
			if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && camera->IsInFirstPerson() && !PlayerIsPilot()) {
				camera->ForceThirdPerson();
			}
			SetNativeFreeCam(true);
			REX::DEBUG("[Camera] native free camera entered (ToggleFreeCameraMode, state {}, input={})", kNativeFreeCamState, a_gamepadPassthrough ? "native" : "OSF orbit");
		});
	}

	void CameraService::CancelExitHandback()
	{
		const bool wasGliding = exitGlideActive.exchange(false, std::memory_order_acq_rel);
		{
			std::scoped_lock dl{ driveLock };
			exitHandback = {};
			if (wasGliding) {
				exitGlide.Cancel();
				exitGlideLastNs = 0;
				exitGlideFinishing = false;
				lastOrbitPoseValid = false;
				lastOrbitState = nullptr;
			}
		}
		if (pendingSyncArmed.exchange(false, std::memory_order_acq_rel)) {
			std::scoped_lock l{ lock };
			pendingThirdPersonSync = {};
		}
	}

	void CameraService::FinishFirstPersonExitGlide()
	{
		if (!exitGlideActive.exchange(false, std::memory_order_acq_rel)) {
			return;
		}
		{
			std::scoped_lock dl{ driveLock };
			exitGlide.Cancel();
			exitGlideLastNs = 0;
			exitGlideFinishing = false;
			lastOrbitPoseValid = false;
			lastOrbitState = nullptr;
		}
		nativeFreeCamActive.store(false, std::memory_order_release);
		Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
		SetNativeFreeCam(false);
		Player::PlayerInputLockService::GetSingleton().ClearAIDriven();

		{
			std::scoped_lock l{ lock };
			if (holdCount > 0 || overrideCount > 0) {
				return;
			}
			baselineHasThirdPersonZoom = false;
			baselineCaptured = false;
		}
		if (auto* camera = RE::PlayerCamera::GetSingleton();
			camera && camera->QCameraEquals(RE::CameraState::kFreeFly)) {
			if (PlayerIsPilot()) {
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
		if (!l.owns_lock() || !exitGlideActive.load(std::memory_order_acquire)) {
			return;
		}
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!RawLayoutSupport() || !camera || !camera->QCameraEquals(RE::CameraState::kFreeFly)) {
			if (!exitGlideFinishing) {
				exitGlideFinishing = true;
				QueueTask([this]() { FinishFirstPersonExitGlide(); });
			}
			return;
		}
		void* state = a_state ? a_state : camera->cameraStates[RE::CameraState::kFreeFly];
		if (!state || state != camera->cameraStates[RE::CameraState::kFreeFly]) {
			return;
		}

		ZeroFreeFlyIntegration(state);

		const std::uint64_t nowNs = Util::MonotonicNs();
		float dt = (exitGlideLastNs == 0 || nowNs <= exitGlideLastNs)
			? 0.0f
			: static_cast<float>(static_cast<double>(nowNs - exitGlideLastNs) * 1e-9);
		exitGlideLastNs = nowNs;
		dt = std::clamp(dt, 0.0f, 0.1f);

		Vec3  targetPos = exitGlide.startPos;
		Quat4 targetQuat = exitGlide.startQuat;
		const bool hasTarget = SamplePlayerEyeTarget(RE::PlayerCharacter::GetSingleton(), targetPos, targetQuat);

		Vec3  curPos{};
		Quat4 curQuat{};
		const bool done = !hasTarget || exitGlide.Step(dt, targetPos, targetQuat, curPos, curQuat);
		if (hasTarget) {
			WriteFreeFlyPose(state, curPos, curQuat);
			lastOrbitState = state;
			lastOrbitPos[0] = curPos.x;
			lastOrbitPos[1] = curPos.y;
			lastOrbitPos[2] = curPos.z;
			lastOrbitQuat[0] = curQuat.w;
			lastOrbitQuat[1] = curQuat.x;
			lastOrbitQuat[2] = curQuat.y;
			lastOrbitQuat[3] = curQuat.z;
			lastOrbitPoseValid = true;
		}
		if (done && !exitGlideFinishing) {
			exitGlideFinishing = true;
			QueueTask([this]() { FinishFirstPersonExitGlide(); });
		}
	}

	void CameraService::NativeFreeCamExit()
	{
		// Scene cleanup can release the hold before this task drains. Resolve the handback
		// directly here so seamless transitions consume the exit snapshot without a 1-frame snap.
		QueueTask([this]() {
			if (!nativeFreeCamActive.load(std::memory_order_acquire)) {
				return;
			}
			Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);

			ExitHandbackSnapshot snap{};
			{
				std::scoped_lock dl{ driveLock };
				snap = exitHandback;
				exitHandback = {};
			}

			auto* camera = RE::PlayerCamera::GetSingleton();
			if (suppressBounce.load(std::memory_order_acquire) || !camera) {
				nativeFreeCamActive.store(false, std::memory_order_release);
				SetNativeFreeCam(false);
				Player::PlayerInputLockService::GetSingleton().ClearAIDriven();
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
				Vec3 livePos{}, liveFwd{};
				if (ReadLiveCameraRay(*camera, livePos, liveFwd)) {
					const float yaw = std::atan2(-liveFwd.x, liveFwd.y);
					const float pitch = std::asin(std::clamp(liveFwd.z, -0.999f, 0.999f));
					const RE::NiQuaternion q = OrientationQuat(yaw, pitch);
					snap.valid = true;
					snap.pos = livePos;
					snap.quat = { q.w, q.x, q.y, q.z };
					snap.yaw = yaw;
					snap.pitch = pitch;
				} else {
					snap = {};
				}
			}

			const auto armPendingThirdPersonSync = [this](float a_yaw, bool a_restoreZoom, float a_curZoom, float a_tgtZoom) {
				{
					std::scoped_lock l{ lock };
					pendingThirdPersonSync.active = true;
					pendingThirdPersonSync.yaw = a_yaw;
					pendingThirdPersonSync.restoreZoom = a_restoreZoom;
					pendingThirdPersonSync.currentZoom = a_curZoom;
					pendingThirdPersonSync.targetZoom = a_tgtZoom;
					pendingThirdPersonSync.armedNs = Util::MonotonicNs();
				}
				pendingSyncArmed.store(true, std::memory_order_release);
			};

			bool hasHold = false;
			{
				std::scoped_lock l{ lock };
				hasHold = holdCount > 0;
			}
			if (hasHold) {
				nativeFreeCamActive.store(false, std::memory_order_release);
				SetNativeFreeCam(false);
				Player::PlayerInputLockService::GetSingleton().ClearAIDriven();
				float syncedYaw = 0.0f;
				if (snap.valid && inFreeCam &&
					StartThirdPersonExitTransition(*camera, snap.pos, snap.quat, snap.yaw, snap.pitch,
						/*a_restoreZoom*/ true, kThirdPersonZoomMax, kThirdPersonZoomMax, syncedYaw)) {
					armPendingThirdPersonSync(syncedYaw, true, kThirdPersonZoomMax, kThirdPersonZoomMax);
					REX::DEBUG("[Camera] seamless exit glide to third-person hold ({} ms, yaw={:.2f})",
						kExitThirdPersonGlideMs, syncedYaw);
				} else {
					if (!camera->IsInThirdPerson()) {
						camera->ForceThirdPerson();
						REX::DEBUG("[Camera] handed back to third-person hold after native free cam exit");
					}
					SeedThirdPersonZoom(0.0f, /*snapCurrent*/ true);
				}
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}

			bool          hasBaseline = false;
			bool          wantFirst = false;
			std::uint32_t priorState = 0xFFFFFFFFu;
			bool          restoreZoom = false;
			float         currentZoom = 0.0f;
			float         targetZoom = 0.0f;
			{
				std::scoped_lock l{ lock };
				if (holdCount == 0 && overrideCount == 0 && baselineCaptured) {
					hasBaseline = true;
					wantFirst = baselineWasFirstPerson;
					priorState = baselineStateIndex;
					restoreZoom = baselineHasThirdPersonZoom;
					currentZoom = baselineCurrentZoom;
					targetZoom = baselineTargetZoom;
				}
			}

			// First-person baseline: swoop smoothly into live C_Head eye position inside FreeFly hooks
			// BEFORE calling ForceFirstPerson() (avoids instant body-to-arms swap mid-air).
			if (hasBaseline && wantFirst && !PlayerIsPilot() && snap.valid && RawLayoutSupport() &&
				freeFlyHooksInstalled.load(std::memory_order_acquire) && inFreeCam) {
				if (inFreeWalk) {
					camera->SetCameraState(RE::CameraState::kFreeFly);
				}
				if (void* freeFlyState = camera->cameraStates[RE::CameraState::kFreeFly]) {
					{
						std::scoped_lock dl{ driveLock };
						exitGlide.Start(snap.pos, snap.quat, kExitFirstPersonGlideSecs);
						exitGlideLastNs = 0;
						exitGlideFinishing = false;
						ZeroFreeFlyIntegration(freeFlyState);
						WriteFreeFlyPose(freeFlyState, snap.pos, snap.quat);
						lastOrbitState = freeFlyState;
						lastOrbitPos[0] = snap.pos.x;
						lastOrbitPos[1] = snap.pos.y;
						lastOrbitPos[2] = snap.pos.z;
						lastOrbitQuat[0] = snap.quat.w;
						lastOrbitQuat[1] = snap.quat.x;
						lastOrbitQuat[2] = snap.quat.y;
						lastOrbitQuat[3] = snap.quat.z;
						lastOrbitPoseValid = true;
					}
					// Keep nativeFreeCamActive & baselineCaptured true until FinishFirstPersonExitGlide completes.
					exitGlideActive.store(true, std::memory_order_release);
					REX::DEBUG("[Camera] starting seamless first-person exit glide ({:.0f} ms)",
						kExitFirstPersonGlideSecs * 1000.0f);
					return;
				}
			}

			nativeFreeCamActive.store(false, std::memory_order_release);
			SetNativeFreeCam(false);
			// tfc sets the player AI-driven; toggling off doesn't reliably clear it for a pinned participant.
			Player::PlayerInputLockService::GetSingleton().ClearAIDriven();

			if (!hasBaseline) {
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}
			{
				std::scoped_lock l{ lock };
				if (holdCount > 0 || overrideCount > 0 || !baselineCaptured) {
					REX::DEBUG("[Camera] native free camera exited");
					return;
				}
				baselineHasThirdPersonZoom = false;
				baselineCaptured = false;
			}

			if (wantFirst) {
				if (!camera->IsInFirstPerson()) {
					if (PlayerIsPilot()) {
						camera->SetCameraState(RE::CameraState::kFirstPerson);
						REX::DEBUG("[Camera] restored cockpit first person after scene camera release (pilot)");
					} else {
						camera->ForceFirstPerson();
						REX::DEBUG("[Camera] restored to first person after scene camera release");
					}
				}
				REX::DEBUG("[Camera] native free camera exited");
				return;
			}

			if (priorState == RE::CameraState::kBleedout) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					const auto lifeState = static_cast<RE::ACTOR_LIFE_STATE>((player->actorState1 >> 17) & 0xF);
					if (lifeState != RE::ACTOR_LIFE_STATE::kBleedOut && lifeState != RE::ACTOR_LIFE_STATE::kEssentialDown) {
						priorState = RE::CameraState::kThirdPerson;
						REX::DEBUG("[Camera] discarded stale bleedout camera after scene camera release (life state {})",
							static_cast<std::uint32_t>(lifeState));
					}
				}
			}

			const bool engineAltState = priorState < RE::CameraState::kTotal &&
			                            priorState != RE::CameraState::kFirstPerson &&
			                            priorState != RE::CameraState::kThirdPerson &&
			                            priorState != RE::CameraState::kPCTransition &&
			                            priorState != RE::CameraState::kFreeFly &&
			                            priorState != RE::CameraState::kFreeWalk &&
			                            priorState != RE::CameraState::kAutoVanity;
			if (engineAltState) {
				if (!camera->QCameraEquals(static_cast<RE::CameraState>(priorState))) {
					camera->SetCameraState(static_cast<RE::CameraState>(priorState));
					REX::DEBUG("[Camera] restored prior camera state {} after scene camera release", priorState);
				}
			} else {
				float syncedYaw = 0.0f;
				if (snap.valid && inFreeCam &&
					StartThirdPersonExitTransition(*camera, snap.pos, snap.quat, snap.yaw, snap.pitch,
						restoreZoom, currentZoom, targetZoom, syncedYaw)) {
					armPendingThirdPersonSync(syncedYaw, restoreZoom, currentZoom, targetZoom);
					REX::DEBUG("[Camera] seamless exit glide to third person ({} ms, yaw={:.2f}, restoreZoom={})",
						kExitThirdPersonGlideMs, syncedYaw, restoreZoom);
					REX::DEBUG("[Camera] native free camera exited");
					return;
				}
				if (!camera->IsInThirdPerson()) {
					camera->ForceThirdPerson();
					REX::DEBUG("[Camera] restored to third person after scene camera release");
				}
				if (restoreZoom) {
					if (auto* thirdPerson = static_cast<RE::ThirdPersonState*>(camera->cameraStates[RE::CameraState::kThirdPerson])) {
						thirdPerson->currentZoomOffset = currentZoom;
						thirdPerson->targetZoomOffset = targetZoom;
						REX::DEBUG("[Camera] restored third-person zoom {} (target {})", currentZoom, targetZoom);
					}
				}
			}

			REX::DEBUG("[Camera] native free camera exited");
		});
	}

	void CameraService::RestoreAfterPlayerFreeCam(PlayerFreeCamReturn a_mode)
	{
		if (a_mode == PlayerFreeCamReturn::kNone) {
			return;
		}
		if (a_mode == PlayerFreeCamReturn::kSceneOrbit) {
			// Keep TFC's renderer flags, return the gamepad to OSF, and swoop smoothly from the live
			// FreeWalk pose back into the retained scene orbit in kFreeFly (zero snap on MMB-OFF).
			QueueTask([this]() {
				if (!suppressBounce.load(std::memory_order_relaxed) ||
				    !nativeFreeCamActive.load(std::memory_order_relaxed) ||
				    !orbitDriving.load(std::memory_order_relaxed)) {
					return;
				}
				Input::InputService::GetSingleton().SetNativeFreeCamGamepad(false);
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (!camera) {
					return;
				}
				Vec3 livePos{}, liveFwd{};
				const bool hasLive = ReadLiveCameraRay(*camera, livePos, liveFwd);
				camera->SetCameraState(RE::CameraState::kFreeFly);
				{
					std::scoped_lock dl{ driveLock };
					lastDriveNs = 0;  // do not absorb time spent in free-fly into the first orbit dt
					prevKeyA = false;
					prevKeyD = false;
					if (hasLive) {
						orbitCamera.ResumeFromLivePose(livePos, liveFwd);
					}
					if (void* state = camera->cameraStates[RE::CameraState::kFreeFly]) {
						ZeroFreeFlyIntegration(state);
						const OrbitPose p0 = orbitCamera.Step(0.0f, {});
						const RE::NiQuaternion q0 = OrientationQuat(p0.yaw, p0.pitch);
						WriteFreeFlyTransform(state, { p0.position.x, p0.position.y, p0.position.z }, p0.yaw, p0.pitch);
						lastOrbitState = state;
						lastOrbitPos[0] = p0.position.x;
						lastOrbitPos[1] = p0.position.y;
						lastOrbitPos[2] = p0.position.z;
						lastOrbitFwd[0] = p0.forward.x;
						lastOrbitFwd[1] = p0.forward.y;
						lastOrbitFwd[2] = p0.forward.z;
						lastOrbitQuat[0] = q0.w;
						lastOrbitQuat[1] = q0.x;
						lastOrbitQuat[2] = q0.y;
						lastOrbitQuat[3] = q0.z;
						lastOrbitYaw = p0.yaw;
						lastOrbitPitch = p0.pitch;
						lastOrbitPoseValid = true;
					}
				}
				Input::InputService::GetSingleton().SetMouseCapture(true);
				REX::DEBUG("[Camera] native free camera smoothly handed back to the prior native-assisted scene orbit");
			});
			return;
		}
		// The scene still holds vanity, so releasing only the ref-count would leave TFC live; exit it explicitly.
		NativeFreeCamExit();
		QueueTask([this, a_mode]() {
			if (!suppressBounce.load(std::memory_order_relaxed)) {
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
			orbitDriving.store(false, std::memory_order_relaxed);
			return;
		}
		std::unique_lock l{ driveLock, std::try_to_lock };
		if (!l.owns_lock() || !orbitDriving.load(std::memory_order_acquire)) {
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
		ZeroFreeFlyIntegration(state);

		float dt = (lastDriveNs == 0 || nowNs <= lastDriveNs)
			? 0.0f
			: static_cast<float>(static_cast<double>(nowNs - lastDriveNs) * 1e-9);
		lastDriveNs = nowNs;
		dt = std::clamp(dt, 0.0f, 0.1f);

		float mdx = 0.0f, mdy = 0.0f, wheel = 0.0f;
		auto& input = Input::InputService::GetSingleton();
		input.DrainMouseDelta(mdx, mdy);
		input.DrainWheelDelta(wheel);
		const auto pad = input.ReadGamepadState();

		// GetAsyncKeyState is desktop-wide; ignore keys when unfocused or when UI/menus own input.
		static std::uint64_t focusCheckedNs = 0;
		static bool          gameFocused = false;
		if (nowNs - focusCheckedNs >= kFocusCheckIntervalNs || nowNs < focusCheckedNs) {
			DWORD foregroundPid = 0;
			GetWindowThreadProcessId(GetForegroundWindow(), &foregroundPid);
			gameFocused = foregroundPid == GetCurrentProcessId();
			focusCheckedNs = nowNs;
		}
		const bool allowKeys = gameFocused && input.KeyboardPanAllowed();
		const auto keyDown = [allowKeys](int a_vk) {
			return allowKeys && (GetAsyncKeyState(a_vk) & 0x8000) != 0;
		};

		OrbitInput orbitIn;
		orbitIn.mouseDx = mdx;
		orbitIn.mouseDy = mdy;
		orbitIn.mouseWheel = wheel;
		orbitIn.mouseSensScale = MouseSensitivityScale();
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
			orbitIn.invertY = InvertLookY();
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
		if (const CastSample live = SampleCastGeometry(trackedSubjects, /*a_withSpreadAndAxis*/ false); live.valid) {
			orbitIn.hasLiveCentroid = true;
			orbitIn.liveCentroid = live.centroid;
			orbitIn.hasLiveFloorZ = true;
			orbitIn.liveFloorZ = live.minFeetZ;
			orbitIn.actors = live.actors;
			orbitIn.actorCount = live.actorCount;
		}

		const OrbitCollisionProbe probe = userSettings.wallCollision ? &ProbeWorldCollision : nullptr;
		const OrbitPose pose = orbitCamera.Step(dt, orbitIn, probe, camera);
		const RE::NiQuaternion q = OrientationQuat(pose.yaw, pose.pitch);
		WriteFreeFlyTransform(state, { pose.position.x, pose.position.y, pose.position.z }, pose.yaw, pose.pitch);

		lastOrbitState = state;
		lastOrbitPos[0] = pose.position.x;
		lastOrbitPos[1] = pose.position.y;
		lastOrbitPos[2] = pose.position.z;
		lastOrbitFwd[0] = pose.forward.x;
		lastOrbitFwd[1] = pose.forward.y;
		lastOrbitFwd[2] = pose.forward.z;
		lastOrbitQuat[0] = q.w;
		lastOrbitQuat[1] = q.x;
		lastOrbitQuat[2] = q.y;
		lastOrbitQuat[3] = q.z;
		lastOrbitYaw = pose.yaw;
		lastOrbitPitch = pose.pitch;
		lastOrbitPoseValid = true;
	}

	bool CameraService::SceneOrbitPose(float (&a_pos)[3], float (&a_fwd)[3])
	{
		if (!orbitDriving.load(std::memory_order_relaxed)) {
			return false;
		}
		std::unique_lock l{ driveLock, std::try_to_lock };
		if (!l.owns_lock() || !lastOrbitPoseValid) {
			return false;
		}
		std::copy(std::begin(lastOrbitPos), std::end(lastOrbitPos), a_pos);
		std::copy(std::begin(lastOrbitFwd), std::end(lastOrbitFwd), a_fwd);
		return true;
	}

	void CameraService::ReleaseStateOverride()
	{
		bool released = false;
		bool inspectionHandback = false;
		bool hasHold = false;
		{
			std::scoped_lock l{ lock };
			if (overrideCount == 0) {
				return;
			}
			if (--overrideCount != 0) {
				// Only the inspection hold remains after a scene released a non-orbit camera: hand back to the inspection orbit.
				inspectionHandback = overrideCount == 1 &&
				                     inspectionOrbitHolds != 0 &&
				                     !orbitDriving.load(std::memory_order_relaxed) &&
				                     !nativeFreeCamActive.load(std::memory_order_relaxed);
			} else {
				released = true;
				hasHold = holdCount > 0;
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
		if (orbitDriving.exchange(false, std::memory_order_acq_rel)) {
			Input::InputService::GetSingleton().SetMouseCapture(false);
			std::scoped_lock dl{ driveLock };
			if (lastOrbitPoseValid) {
				exitHandback.valid = true;
				exitHandback.pos = { lastOrbitPos[0], lastOrbitPos[1], lastOrbitPos[2] };
				exitHandback.quat = { lastOrbitQuat[0], lastOrbitQuat[1], lastOrbitQuat[2], lastOrbitQuat[3] };
				exitHandback.yaw = lastOrbitYaw;
				exitHandback.pitch = lastOrbitPitch;
			} else {
				exitHandback = {};
			}
			lastOrbitPoseValid = false;
			lastOrbitState = nullptr;
		}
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
					stillHeld = overrideCount == 0 && holdCount > 0;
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
			const bool orbitActive = orbitDriving.load(std::memory_order_relaxed);
			if (nativeActive && !orbitActive) {
				playerFreeCamHeld.store(false, std::memory_order_relaxed);
				REX::DEBUG("[Camera] player free camera toggle ignored — scene free-fly already active");
				return;
			}
			PlayerFreeCamReturn returnMode = PlayerFreeCamReturn::kNone;
			// A node may have retargeted a retained orbit to vanity; prefer the live camera state.
			if (auto* camera = RE::PlayerCamera::GetSingleton(); camera && camera->QCameraEquals(RE::CameraState::kAutoVanity)) {
				returnMode = PlayerFreeCamReturn::kVanityOrbit;
			} else if (orbitDriving.load(std::memory_order_relaxed)) {
				returnMode = PlayerFreeCamReturn::kSceneOrbit;
			}
			playerFreeCamReturn.store(returnMode, std::memory_order_relaxed);
			AcquireStateOverride();
			if (returnMode == PlayerFreeCamReturn::kSceneOrbit && nativeActive) {
				// Orbit state is retained (FreeFly hook pauses outside kFreeFly); seed FreeWalk from our
				// live orbit pose so MMB-ON starts right at the current shot with zero jump.
				Input::InputService::GetSingleton().SetMouseCapture(false);
				Input::InputService::GetSingleton().SetNativeFreeCamGamepad(true);
				QueueTask([this]() {
					if (suppressBounce.load(std::memory_order_relaxed) &&
					    nativeFreeCamActive.load(std::memory_order_relaxed)) {
						if (auto* camera = RE::PlayerCamera::GetSingleton()) {
							bool  hasPose = false;
							Vec3  pos{};
							float yaw = 0.0f;
							float pitch = 0.0f;
							{
								std::scoped_lock dl{ driveLock };
								if (lastOrbitPoseValid) {
									hasPose = true;
									pos = { lastOrbitPos[0], lastOrbitPos[1], lastOrbitPos[2] };
									yaw = lastOrbitYaw;
									pitch = lastOrbitPitch;
								}
							}
							if (!hasPose) {
								Vec3 fwd{};
								if (ReadLiveCameraRay(*camera, pos, fwd)) {
									hasPose = true;
									yaw = std::atan2(-fwd.x, fwd.y);
									pitch = std::asin(std::clamp(fwd.z, -0.999f, 0.999f));
								}
							}
							if (hasPose) {
								WriteFreeWalkPose(camera->cameraStates[RE::CameraState::kFreeWalk], pos, yaw, pitch);
							}
							camera->SetCameraState(RE::CameraState::kFreeWalk);
						}
					}
				});
			} else {
				SetLiveCameraState(CameraMode::kFreeFly);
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
		if (playerFreeCamHeld.exchange(false, std::memory_order_relaxed)) {
			RestoreAfterPlayerFreeCam(playerFreeCamReturn.exchange(PlayerFreeCamReturn::kNone, std::memory_order_relaxed));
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
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			if (auto* ship = player->GetSpaceship()) {
				// Not IsSpaceshipLanded/Docked: placeholder-0 IDs in this CommonLibSF (crash on lookup).
				if (ship->IsInSpace(true)) {
					REX::DEBUG("[Camera] scene orbit unavailable — aboard a ship in space");
					return false;
				}
				REX::DEBUG("[Camera] scene orbit available — ship is landed");
			}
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
			if (++inspectionOrbitHolds != 1) {
				return true;
			}
		}
		const bool wasExitGliding = exitGlideActive.load(std::memory_order_acquire);
		AcquireStateOverride();
		// A live scene camera keeps its framing; retargeting would yank it from the user.
		if (!wasExitGliding &&
			(orbitDriving.load(std::memory_order_relaxed) || nativeFreeCamActive.load(std::memory_order_relaxed))) {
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
			if (inspectionOrbitHolds != 0 && --inspectionOrbitHolds == 0) {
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
		if (orbitDriving.exchange(false, std::memory_order_acq_rel)) {
			Input::InputService::GetSingleton().SetMouseCapture(false);
		}
		exitGlideActive.store(false, std::memory_order_release);
		pendingSyncArmed.store(false, std::memory_order_release);
		{
			std::scoped_lock dl{ driveLock };
			frameSubjects.clear();  // a stale seed must not frame a post-load scene
			trackedSubjects.clear();
			lastDriveNs = 0;
			lastOrbitPoseValid = false;
			lastOrbitState = nullptr;
			prevKeyA = false;
			prevKeyD = false;
			exitHandback = {};
			exitGlide.Cancel();
			exitGlideLastNs = 0;
			exitGlideFinishing = false;
			orbitCamera.Reset();
		}
		if (nativeFreeCamActive.exchange(false, std::memory_order_relaxed)) {
			QueueTask([]() { SetNativeFreeCam(false); });
		}
		playerFreeCamHeld.store(false, std::memory_order_relaxed);
		playerFreeCamReturn.store(PlayerFreeCamReturn::kNone, std::memory_order_relaxed);
		std::scoped_lock l{ lock };
		inspectionOrbitHolds = 0;
		holdCount = 0;
		overrideCount = 0;
		baselineCaptured = false;
		baselineHasThirdPersonZoom = false;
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
			SetNativeFreeCam(false);
			if (PlayerIsPilot()) {
				camera->SetCameraState(RE::CameraState::kFirstPerson);  // Force* strands a seated pilot
				REX::INFO("[Camera] recovered a leaked scene-camera state after load (restored cockpit)");
			} else {
				// A saved free-camera pose survives a direct third-person handback. Re-enter
				// first person for one game update to reset the native camera, then pull back.
				camera->ForceFirstPerson();
				QueueTask([this]() {
					auto* cam = RE::PlayerCamera::GetSingleton();
					if (!cam) {
						return;
					}
					cam->ForceThirdPerson();
					if (auto* thirdPerson = static_cast<RE::ThirdPersonState*>(cam->cameraStates[RE::CameraState::kThirdPerson])) {
						thirdPerson->targetZoomOffset = kThirdPersonZoomMax;
						thirdPerson->currentZoomOffset = kThirdPersonZoomMax;
						thirdPerson->savedZoomOffset = kThirdPersonZoomMax;
					}
					REX::INFO("[Camera] recovered a leaked scene-camera state after load (reset third person)");
				});
			}
		});
	}

	void CameraService::Tick()
	{
		if (orbitDriving.load(std::memory_order_relaxed) && !freeFlyHooksInstalled.load(std::memory_order_acquire)) {
			DriveSceneOrbit();
		}
		if (exitGlideActive.load(std::memory_order_acquire)) {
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
			} else {
				const std::uint64_t nowNs = Util::MonotonicNs();
				void* tpRaw = camera->cameraStates[RE::CameraState::kThirdPerson];
				const bool validTp = tpRaw && VptrMatches(tpRaw, RE::VTABLE::ThirdPersonState[0]);

				if (camera->QCameraEquals(RE::CameraState::kPCTransition)) {
					std::scoped_lock l{ lock };
					if (!pendingThirdPersonSync.active ||
						(nowNs > pendingThirdPersonSync.armedNs && nowNs - pendingThirdPersonSync.armedNs > kPendingSyncTimeoutNs)) {
						pendingThirdPersonSync = {};
						pendingSyncArmed.store(false, std::memory_order_release);
					} else if (validTp) {
						// Preserve any live mouse turn or scroll wheel change the player made during the glide.
						const auto* tpBytes = reinterpret_cast<const std::byte*>(tpRaw);
						const float liveYaw = *reinterpret_cast<const float*>(tpBytes + kThirdPersonCurrentYawOffset);
						if (std::isfinite(liveYaw)) {
							pendingThirdPersonSync.yaw = liveYaw;
						}
						const auto* tp = static_cast<const RE::ThirdPersonState*>(tpRaw);
						if (std::isfinite(tp->currentZoomOffset) && std::isfinite(tp->targetZoomOffset)) {
							pendingThirdPersonSync.currentZoom = tp->currentZoomOffset;
							pendingThirdPersonSync.targetZoom = tp->targetZoomOffset;
							pendingThirdPersonSync.restoreZoom = true;
						}
					}
				} else if (camera->QCameraEquals(RE::CameraState::kThirdPerson)) {
					PendingThirdPersonSync sync{};
					{
						std::scoped_lock l{ lock };
						sync = pendingThirdPersonSync;
						pendingThirdPersonSync = {};
						pendingSyncArmed.store(false, std::memory_order_release);
					}
					if (sync.active && validTp) {
						// kPCTransition just handed off to kThirdPerson and ran ThirdPersonState::Begin(),
						// which resets yaw to player->data.angle.z. Re-apply our tracked yaw before the next update.
						auto* tpBytes = reinterpret_cast<std::byte*>(tpRaw);
						*reinterpret_cast<float*>(tpBytes + kThirdPersonTargetYawOffset) = sync.yaw;
						*reinterpret_cast<float*>(tpBytes + kThirdPersonCurrentYawOffset) = sync.yaw;
						*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotXOffset) = 0.0f;
						*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotYOffset) = 0.0f;
						if (sync.restoreZoom) {
							auto* tp = static_cast<RE::ThirdPersonState*>(tpRaw);
							tp->currentZoomOffset = sync.currentZoom;
							tp->targetZoomOffset = sync.targetZoom;
							tp->savedZoomOffset = sync.currentZoom;
						}
						REX::TRACE("[Camera] re-synced third-person yaw ({:.3f} rad) after kPCTransition handoff", sync.yaw);
					}
				} else {
					std::scoped_lock l{ lock };
					pendingThirdPersonSync = {};
					pendingSyncArmed.store(false, std::memory_order_release);
				}
			}
		}
		if (!holdArmed.load(std::memory_order_relaxed)) {
			return;
		}
		if (suppressBounce.load(std::memory_order_relaxed)) {
			return;
		}

		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!camera) {
			return;
		}

		if (!camera->IsInFirstPerson()) {
			return;
		}

		camera->ForceThirdPerson();
		REX::TRACE("[Camera] bounced back to third person mid-lock");
	}
}
