#include "Camera/StarfieldCameraBridge.h"

#include "Util/Hooking.h"
#include "REL/THook.h"
#include "RE/P/ThirdPersonState.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <optional>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace OSF::Camera::Bridge
{
	namespace
	{
		std::atomic<bool> g_rawCameraLayoutsAvailable{ false };
		std::atomic<bool> g_freeFlyHooksInstalled{ false };

		// PlayerCamera free-cam flags: +0x2dd = authoritative active gate, +0x2e5 = entered.
		constexpr std::ptrdiff_t kFreeCamGateOffset = 0x2dd;
		constexpr std::ptrdiff_t kFreeCamEnteredOffset = 0x2e5;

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
		using CheckCameraCollision_t = bool (*)(
			RE::PlayerCamera*   a_camera,
			const RE::NiPoint3* a_start,
			RE::NiPoint3*       a_inOutEnd,
			float               a_sphereRadius,
			void**              a_outHitRef,
			const RE::NiPoint3* a_midPoint,
			float               a_minDist);
		constexpr REL::ID                      kCheckCameraCollisionId{ 113412 };
		constexpr std::array<std::uint8_t, 11> kCheckCameraCollisionPrologue{
			0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18
		};
		std::atomic<CheckCameraCollision_t>    g_checkCameraCollision{ nullptr };

		FreeFlyHookCallbacks                                  g_callbacks{};
		std::optional<REL::THookVFT<FreeFlyUpdate_t>>         g_freeFlyUpdateHook;
		std::optional<REL::THookVFT<FreeFlyGetRotation_t>>    g_freeFlyGetRotHook;
		std::optional<REL::THookVFT<FreeFlyGetTranslation_t>> g_freeFlyGetTransHook;

		constexpr float         kDefaultIniMouseSens = 0.0212f;
		constexpr std::uint64_t kFocusCheckIntervalNs = 250'000'000ULL;

		template <std::uint64_t VtblId>
		bool VptrMatches(const void* a_obj)
		{
			if (!a_obj) {
				return false;
			}
			static const std::uintptr_t expected = REL::ID(VtblId).address();
			return *reinterpret_cast<const std::uintptr_t*>(a_obj) == expected;
		}

		void WriteThirdPersonYawRaw(void* a_tpRaw, float a_sfYaw)
		{
			auto* tpBytes = reinterpret_cast<std::byte*>(a_tpRaw);
			*reinterpret_cast<float*>(tpBytes + kThirdPersonTargetYawOffset) = a_sfYaw;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonCurrentYawOffset) = a_sfYaw;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotXOffset) = 0.0f;
			*reinterpret_cast<float*>(tpBytes + kThirdPersonFreeRotYOffset) = 0.0f;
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

		void FreeFlyUpdateThunk(void* a_this, void* a_nextState)
		{
			if (g_callbacks.onUpdate) {
				g_callbacks.onUpdate(a_this);
			}
			(*g_freeFlyUpdateHook)(a_this, a_nextState);
		}

		void FreeFlyGetRotationThunk(void* a_this, void* a_outQuat)
		{
			if (a_outQuat && g_callbacks.onGetRotation) {
				Quat4 q{};
				if (g_callbacks.onGetRotation(a_this, q)) {
					auto* out = reinterpret_cast<float*>(a_outQuat);
					out[0] = q.w;
					out[1] = q.x;
					out[2] = q.y;
					out[3] = q.z;
					// Keep [a_this + 0x7c] aligned with our exact quaternion after Update's internal delta step.
					auto* rot = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(a_this) + kFreeFlyRotOffset);
					rot[0] = q.w;
					rot[1] = q.x;
					rot[2] = q.y;
					rot[3] = q.z;
					return;
				}
			}
			(*g_freeFlyGetRotHook)(a_this, a_outQuat);
		}

		void FreeFlyGetTranslationThunk(void* a_this, void* a_outPos)
		{
			if (a_outPos && g_callbacks.onGetTranslation) {
				Vec3 p{};
				if (g_callbacks.onGetTranslation(a_this, p)) {
					auto* out = reinterpret_cast<float*>(a_outPos);
					out[0] = p.x;
					out[1] = p.y;
					out[2] = p.z;
					auto* pos = reinterpret_cast<float*>(reinterpret_cast<std::byte*>(a_this) + kFreeFlyPosOffset);
					pos[0] = p.x;
					pos[1] = p.y;
					pos[2] = p.z;
					return;
				}
			}
			(*g_freeFlyGetTransHook)(a_this, a_outPos);
		}

		// Interned once; leaked intentionally so process teardown never releases into a destroyed string pool.
		const RE::BSFixedString& HipsBoneName()
		{
			static const auto* const name = new RE::BSFixedString("C_Hips");
			return *name;
		}

		const RE::BSFixedString& HeadBoneName()
		{
			static const auto* const name = new RE::BSFixedString("C_Head");
			return *name;
		}

		RE::NiPointer<RE::NiAVObject> LoadActorRoot3D(const RE::Actor* a_actor)
		{
			RE::NiPointer<RE::NiAVObject> root;
			const auto loaded = a_actor->loadedData.LockRead();
			if (*loaded) {
				root = (*loaded)->data3D;
			}
			return root;
		}

		bool ReadValidBonePos(
			const RE::NiAVObject* a_obj,
			const RE::NiPoint3&   a_actorLoc,
			RE::NiPoint3&         a_outPt) noexcept
		{
			if (!a_obj) {
				return false;
			}
			const RE::NiPoint3 p = a_obj->world.translate;
			if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
				return false;
			}
			// Reject uninitialized origin bones or 1-frame stale post-teleport 3D.
			const float dx = p.x - a_actorLoc.x;
			const float dy = p.y - a_actorLoc.y;
			const float dz = p.z - a_actorLoc.z;
			if (dx * dx + dy * dy + dz * dz > 6.25f) {
				return false;
			}
			a_outPt = p;
			return true;
		}

		bool SampleActorBone(
			RE::NiAVObject&          a_root,
			const RE::BSFixedString& a_boneName,
			const RE::NiPoint3&      a_actorLoc,
			RE::NiPoint3&            a_outPt)
		{
			return ReadValidBonePos(a_root.GetObjectByName(a_boneName), a_actorLoc, a_outPt);
		}

		CastBoneCacheEntry* FindOrCreateBoneCacheEntry(CastBoneCache& a_cache, std::uint32_t a_formId) noexcept
		{
			for (std::uint8_t i = 0; i < a_cache.count; ++i) {
				if (a_cache.entries[i].formId == a_formId) {
					return &a_cache.entries[i];
				}
			}
			if (a_cache.count < kMaxOrbitActors) {
				auto& slot = a_cache.entries[a_cache.count++];
				slot = {};
				slot.formId = a_formId;
				return &slot;
			}
			return nullptr;
		}

		bool SampleActorAnchor(const RE::Actor* a_actor, OrbitActorAnchor& a_out, CastBoneCache* a_cache)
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

			if (auto root = LoadActorRoot3D(a_actor)) {
				RE::NiAVObject* hipsObj = nullptr;
				RE::NiAVObject* headObj = nullptr;
				CastBoneCacheEntry* cached = a_cache ? FindOrCreateBoneCacheEntry(*a_cache, a_actor->formID) : nullptr;
				if (cached && cached->rootPtr == root.get()) {
					if (cached->hips && (cached->hips->parent != nullptr || cached->hips.get() == root.get())) {
						hipsObj = cached->hips.get();
					}
					if (cached->head && (cached->head->parent != nullptr || cached->head.get() == root.get())) {
						headObj = cached->head.get();
					}
				} else if (cached) {
					cached->rootPtr = root.get();
					cached->hips.reset();
					cached->head.reset();
				}

				if (!hipsObj) {
					hipsObj = root->GetObjectByName(HipsBoneName());
					if (cached && hipsObj) {
						cached->hips.reset(hipsObj);
					}
				}
				if (!headObj) {
					// Search under C_Hips first (much smaller subtree than the full character + worn gear).
					headObj = hipsObj ? hipsObj->GetObjectByName(HeadBoneName()) : nullptr;
					if (!headObj) {
						headObj = root->GetObjectByName(HeadBoneName());
					}
					if (cached && headObj) {
						cached->head.reset(headObj);
					}
				}

				RE::NiPoint3 hips{}, head{};
				const bool hasHips = ReadValidBonePos(hipsObj, loc, hips);
				const bool hasHead = ReadValidBonePos(headObj, loc, head);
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
	}

	void SetRawLayoutSupport(bool a_enabled)
	{
		g_rawCameraLayoutsAvailable.store(a_enabled, std::memory_order_release);
	}

	bool RawLayoutSupport()
	{
		return g_rawCameraLayoutsAvailable.load(std::memory_order_acquire);
	}

	bool FreeFlyHooksInstalled()
	{
		return g_freeFlyHooksInstalled.load(std::memory_order_acquire);
	}

	bool InstallFreeFlyHooks(const FreeFlyHookCallbacks& a_callbacks)
	{
		if (g_freeFlyHooksInstalled.load(std::memory_order_acquire)) {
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

		g_callbacks = a_callbacks;
		g_freeFlyUpdateHook.emplace("[Camera] FreeFlyCameraState::Update", kFreeFlyVtbl, kFreeFlyUpdateSlot, &FreeFlyUpdateThunk);
		g_freeFlyGetRotHook.emplace("[Camera] FreeFlyCameraState::GetRotation", kFreeFlyVtbl, kFreeFlyGetRotationSlot, &FreeFlyGetRotationThunk);
		g_freeFlyGetTransHook.emplace("[Camera] FreeFlyCameraState::GetTranslation", kFreeFlyVtbl, kFreeFlyGetTranslationSlot, &FreeFlyGetTranslationThunk);

		if (!g_freeFlyUpdateHook->Enable() || !g_freeFlyGetRotHook->Enable() || !g_freeFlyGetTransHook->Enable()) {
			if (g_freeFlyUpdateHook->GetEnabled()) g_freeFlyUpdateHook->Disable();
			if (g_freeFlyGetRotHook->GetEnabled()) g_freeFlyGetRotHook->Disable();
			if (g_freeFlyGetTransHook->GetEnabled()) g_freeFlyGetTransHook->Disable();
			g_freeFlyUpdateHook.reset();
			g_freeFlyGetRotHook.reset();
			g_freeFlyGetTransHook.reset();
			g_callbacks = {};
			REX::WARN("[Camera] failed to enable FreeFlyCameraState vfunc hooks");
			return false;
		}

		g_freeFlyHooksInstalled.store(true, std::memory_order_release);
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

	float ProbeWorldCollision(const Vec3& a_pivot, const Vec3& a_desiredPos, float a_sphereRadius, void* a_userData)
	{
		if (!std::isfinite(a_pivot.x) || !std::isfinite(a_pivot.y) || !std::isfinite(a_pivot.z) ||
			!std::isfinite(a_desiredPos.x) || !std::isfinite(a_desiredPos.y) || !std::isfinite(a_desiredPos.z) ||
			!std::isfinite(a_sphereRadius) || a_sphereRadius < 0.0f) {
			return 0.0f;
		}
		const float dx = a_desiredPos.x - a_pivot.x;
		const float dy = a_desiredPos.y - a_pivot.y;
		const float dz = a_desiredPos.z - a_pivot.z;
		const float desiredDist = std::sqrt(dx * dx + dy * dy + dz * dz);
		if (!std::isfinite(desiredDist) || desiredDist <= 1e-3f) {
			return std::isfinite(desiredDist) ? desiredDist : 0.0f;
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

	void SetNativeFreeCam(bool a_on)
	{
		if (!g_rawCameraLayoutsAvailable.load(std::memory_order_acquire)) {
			return;
		}
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!camera) {
			return;
		}
		auto* base = reinterpret_cast<std::byte*>(camera);
		auto* gate = reinterpret_cast<std::uint8_t*>(base + kFreeCamGateOffset);
		auto* entered = reinterpret_cast<std::uint8_t*>(base + kFreeCamEnteredOffset);
		if (a_on) {
			if (*entered == 0) {
				camera->ToggleFreeCameraMode(kNativeFreeCamState, false);
			}
			return;
		}
		*gate = 0;
		*entered = 0;
	}

	Quat4 OrientationQuat(float a_yaw, float a_pitch)
	{
		const RE::NiQuaternion qYaw = RE::NiQuaternion::AngleAxis(a_yaw, RE::NiPoint3{ 0.0f, 0.0f, 1.0f });
		const RE::NiQuaternion qPitch = RE::NiQuaternion::AngleAxis(a_pitch, RE::NiPoint3{ 1.0f, 0.0f, 0.0f });
		const RE::NiQuaternion q = qYaw * qPitch;
		return { q.w, q.x, q.y, q.z };
	}

	void WriteFreeFlyPose(void* a_state, const Vec3& a_pos, const Quat4& a_quat)
	{
		if (!RawLayoutSupport() || !a_state ||
			!std::isfinite(a_pos.x) || !std::isfinite(a_pos.y) || !std::isfinite(a_pos.z) ||
			!std::isfinite(a_quat.w) || !std::isfinite(a_quat.x) || !std::isfinite(a_quat.y) || !std::isfinite(a_quat.z)) {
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

	void ZeroFreeFlyIntegration(void* a_state)
	{
		if (!a_state) {
			return;
		}
		// FreeFlyCameraState::Update integrates move (SPEED @+0xac), roll (+0x8c/+0x90), lift (+0x94/+0x98),
		// accumulators (+0x9c..+0xa8), and FOV zoom (+0x68/+0x6c). Zero them so our lockstep pose is authoritative.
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

	bool WriteFreeWalkPose(void* a_state, const Vec3& a_pos, float a_orbitYaw, float a_orbitPitch)
	{
		if (!RawLayoutSupport() || !VptrMatches<RE::VTABLE::FreeWalkCameraState[0].id()>(a_state) ||
			!std::isfinite(a_pos.x) || !std::isfinite(a_pos.y) || !std::isfinite(a_pos.z) ||
			!std::isfinite(a_orbitYaw) || !std::isfinite(a_orbitPitch)) {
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

	bool ReadLiveCameraRay(const RE::PlayerCamera& a_camera, Vec3& a_outPos, Vec3& a_outFwd)
	{
		if (!a_camera.cameraRoot) {
			return false;
		}
		// NiNode row 1 = world forward (+Y in model space; Starfield uses row-vector NiMatrix3).
		const auto& world = a_camera.cameraRoot->world;
		const Vec3  pos{ world.translate.x, world.translate.y, world.translate.z };
		const Vec3  fwd{ world.rotate[1][0], world.rotate[1][1], world.rotate[1][2] };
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

	void ApplyThirdPersonZoom(RE::PlayerCamera& a_camera, float a_curZoom, float a_targetZoom, bool a_snapCurrent)
	{
		auto* tp = static_cast<RE::ThirdPersonState*>(a_camera.cameraStates[RE::CameraState::kThirdPerson]);
		if (!tp) {
			return;
		}
		tp->targetZoomOffset = a_targetZoom;
		if (a_snapCurrent) {
			tp->currentZoomOffset = a_curZoom;
			tp->savedZoomOffset = a_curZoom;
		}
	}

	bool ReadThirdPersonTransitionLive(
		RE::PlayerCamera& a_camera,
		float&            a_inOutYaw,
		float&            a_outCurZoom,
		float&            a_outTgtZoom,
		bool&             a_outHasZoom)
	{
		if (!RawLayoutSupport()) {
			return false;
		}
		void* tpRaw = a_camera.cameraStates[RE::CameraState::kThirdPerson];
		if (!VptrMatches<RE::VTABLE::ThirdPersonState[0].id()>(tpRaw)) {
			return false;
		}
		const auto* tpBytes = reinterpret_cast<const std::byte*>(tpRaw);
		const float liveYaw = *reinterpret_cast<const float*>(tpBytes + kThirdPersonCurrentYawOffset);
		if (std::isfinite(liveYaw)) {
			a_inOutYaw = liveYaw;
		}
		const auto* tp = static_cast<const RE::ThirdPersonState*>(tpRaw);
		if (std::isfinite(tp->currentZoomOffset) && std::isfinite(tp->targetZoomOffset)) {
			a_outCurZoom = tp->currentZoomOffset;
			a_outTgtZoom = tp->targetZoomOffset;
			a_outHasZoom = true;
		}
		return true;
	}

	bool ApplyThirdPersonPostTransition(
		RE::PlayerCamera& a_camera,
		float             a_sfYaw,
		bool              a_restoreZoom,
		float             a_curZoom,
		float             a_tgtZoom)
	{
		if (!RawLayoutSupport()) {
			return false;
		}
		void* tpRaw = a_camera.cameraStates[RE::CameraState::kThirdPerson];
		if (!VptrMatches<RE::VTABLE::ThirdPersonState[0].id()>(tpRaw)) {
			return false;
		}
		WriteThirdPersonYawRaw(tpRaw, a_sfYaw);
		if (a_restoreZoom) {
			ApplyThirdPersonZoom(a_camera, a_curZoom, a_tgtZoom, /*a_snapCurrent*/ true);
		}
		return true;
	}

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
		if (!RawLayoutSupport()) {
			return false;
		}
		void* freeFly = a_camera.cameraStates[RE::CameraState::kFreeFly];
		void* thirdPerson = a_camera.cameraStates[RE::CameraState::kThirdPerson];
		void* transition = a_camera.cameraStates[RE::CameraState::kPCTransition];
		if (!VptrMatches<RE::VTABLE::FreeFlyCameraState[0].id()>(freeFly) ||
			!VptrMatches<RE::VTABLE::ThirdPersonState[0].id()>(thirdPerson) ||
			!VptrMatches<RE::VTABLE::PlayerCameraTransitionState[0].id()>(transition)) {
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
			ApplyThirdPersonZoom(a_camera, a_curZoom, a_tgtZoom, /*a_snapCurrent*/ true);
		} else if (!std::isfinite(tp->targetZoomOffset) || tp->targetZoomOffset < kThirdPersonZoomMin) {
			ApplyThirdPersonZoom(a_camera, kThirdPersonZoomMin, kThirdPersonZoomMin, /*a_snapCurrent*/ true);
		}

		float sfYaw = 0.0f;
		float sfPitch = 0.0f;
		OrbitToStarfieldAngles(a_orbitYaw, a_orbitPitch, sfYaw, sfPitch);
		WriteThirdPersonYawRaw(thirdPerson, sfYaw);
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			player->data.angle.x = sfPitch;
		}
		a_outSfYaw = sfYaw;

		a_camera.SetCameraState(RE::CameraState::kPCTransition);
		return true;
	}

	CameraBaseline CaptureBaselineFromEngine(RE::PlayerCamera& a_camera)
	{
		CameraBaseline out;
		out.captured = true;
		out.wasFirstPerson = a_camera.IsInFirstPerson();
		out.stateIndex = 0xFFFFFFFFu;
		for (std::uint32_t i = 0; i < RE::CameraState::kTotal; ++i) {
			if (a_camera.QCameraEquals(static_cast<RE::CameraState>(i))) {
				out.stateIndex = i;
				break;
			}
		}
		// Restarting a scene during a third-person exit transition should capture third person, never kPCTransition.
		if (out.stateIndex == RE::CameraState::kPCTransition) {
			out.stateIndex = RE::CameraState::kThirdPerson;
		}
		if (out.stateIndex == RE::CameraState::kThirdPerson) {
			const auto* tp = static_cast<RE::ThirdPersonState*>(a_camera.cameraStates[RE::CameraState::kThirdPerson]);
			if (tp && std::isfinite(tp->currentZoomOffset) && std::isfinite(tp->targetZoomOffset)) {
				out.currentZoom = tp->currentZoomOffset;
				out.targetZoom = tp->targetZoomOffset;
				out.hasThirdPersonZoom = true;
			}
		}
		return out;
	}

	std::uint32_t ResolveEffectivePriorState(const CameraBaseline& a_baseline)
	{
		std::uint32_t priorState = a_baseline.stateIndex;
		// A scene can capture bleedout before the player recovers; check life state at release.
		if (priorState == RE::CameraState::kBleedout) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				// ActorState documents the life-state field in actorState1 bits 17-20.
				const auto lifeState = static_cast<RE::ACTOR_LIFE_STATE>((player->actorState1 >> 17) & 0xF);
				if (lifeState != RE::ACTOR_LIFE_STATE::kBleedOut && lifeState != RE::ACTOR_LIFE_STATE::kEssentialDown) {
					REX::DEBUG("[Camera] discarded stale bleedout camera after scene camera release (life state {})",
						static_cast<std::uint32_t>(lifeState));
					return RE::CameraState::kThirdPerson;
				}
			}
		}
		return priorState;
	}

	bool IsEngineAltState(std::uint32_t a_stateIndex)
	{
		return a_stateIndex < RE::CameraState::kTotal &&
		       a_stateIndex != RE::CameraState::kFirstPerson &&
		       a_stateIndex != RE::CameraState::kThirdPerson &&
		       a_stateIndex != RE::CameraState::kPCTransition &&
		       a_stateIndex != RE::CameraState::kFreeFly &&
		       a_stateIndex != RE::CameraState::kFreeWalk &&
		       a_stateIndex != RE::CameraState::kAutoVanity;
	}

	void RestoreBaselineToEngine(RE::PlayerCamera& a_camera, const CameraBaseline& a_baseline)
	{
		if (a_baseline.wasFirstPerson) {
			if (!a_camera.IsInFirstPerson()) {
				if (PlayerIsPilot()) {
					// ForceFirstPerson bails for a seated pilot; set the cockpit state directly.
					a_camera.SetCameraState(RE::CameraState::kFirstPerson);
					REX::DEBUG("[Camera] restored cockpit first person after scene camera release (pilot)");
				} else {
					a_camera.ForceFirstPerson();
					REX::DEBUG("[Camera] restored to first person after scene camera release");
				}
			}
			return;
		}

		// Preserve prior null-player guard when restoring a bleedout camera baseline.
		if (a_baseline.stateIndex == RE::CameraState::kBleedout && !RE::PlayerCharacter::GetSingleton()) {
			return;
		}
		const std::uint32_t priorState = ResolveEffectivePriorState(a_baseline);
		if (IsEngineAltState(priorState)) {
			if (!a_camera.QCameraEquals(static_cast<RE::CameraState>(priorState))) {
				a_camera.SetCameraState(static_cast<RE::CameraState>(priorState));
				REX::DEBUG("[Camera] restored prior camera state {} after scene camera release", priorState);
			}
			return;
		}

		if (!a_camera.IsInThirdPerson()) {
			a_camera.ForceThirdPerson();
			REX::DEBUG("[Camera] restored to third person after scene camera release");
		}
		if (a_baseline.hasThirdPersonZoom) {
			// Native free-camera entry and POV changes reset these fields. Restore after the
			// mode handback, including when the engine already returned to third person.
			ApplyThirdPersonZoom(a_camera, a_baseline.currentZoom, a_baseline.targetZoom, /*a_snapCurrent*/ true);
			REX::DEBUG("[Camera] restored third-person zoom {} (target {})", a_baseline.currentZoom, a_baseline.targetZoom);
		}
	}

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
		if (auto root = LoadActorRoot3D(a_player)) {
			RE::NiPoint3 head{};
			if (SampleActorBone(*root, HeadBoneName(), loc, head)) {
				// Offset slightly up from C_Head base toward eye level.
				eyePos = { head.x, head.y, head.z + 0.08f };
			}
		}

		const float yaw = std::isfinite(a_player->data.angle.z) ? -a_player->data.angle.z : 0.0f;
		const float pitch = std::isfinite(a_player->data.angle.x)
			? -std::clamp(a_player->data.angle.x, -1.25f, 1.25f)
			: 0.0f;
		a_outPos = eyePos;
		a_outQuat = OrientationQuat(yaw, pitch);
		return true;
	}

	CastSample SampleCastGeometry(
		const std::vector<std::uint32_t>& a_ids,
		bool                              a_withSpreadAndAxis,
		CastBoneCache*                    a_cache)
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
				if (SampleActorAnchor(subject, anchor, a_cache)) {
					if (a_withSpreadAndAxis) {
						pts[out.actorCount] = {
							anchor.hips.x * 0.65f + anchor.head.x * 0.35f,
							anchor.hips.y * 0.65f + anchor.head.y * 0.35f,
							anchor.hips.z * 0.65f + anchor.head.z * 0.35f
						};
					}
					out.actors[out.actorCount++] = anchor;
					minFeetZ = std::min(minFeetZ, anchor.feetZ);
				}
			}
		}
		if (out.actorCount == 0) {
			return out;
		}
		out.valid = true;
		out.minFeetZ = minFeetZ;

		if (a_withSpreadAndAxis) {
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
			out.centroid = { cx, cy, cz };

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

	bool PlayerIsPilot()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return false;
		}
		auto* ship = player->GetSpaceship();
		return ship && ship->GetSpaceshipPilot() == player;
	}

	bool PlayerShipInSpace()
	{
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			if (auto* ship = player->GetSpaceship()) {
				// Not IsSpaceshipLanded/Docked: placeholder-0 IDs in this CommonLibSF (crash on lookup).
				if (ship->IsInSpace(true)) {
					return true;
				}
			}
		}
		return false;
	}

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

	bool IsGameWindowFocused(std::uint64_t a_nowNs)
	{
		static std::uint64_t focusCheckedNs = 0;
		static bool          gameFocused = false;
		if (a_nowNs - focusCheckedNs >= kFocusCheckIntervalNs || a_nowNs < focusCheckedNs) {
			DWORD foregroundPid = 0;
			GetWindowThreadProcessId(GetForegroundWindow(), &foregroundPid);
			gameFocused = foregroundPid == GetCurrentProcessId();
			focusCheckedNs = a_nowNs;
		}
		return gameFocused;
	}

	bool IsVirtualKeyDown(int a_vk)
	{
		return (GetAsyncKeyState(a_vk) & 0x8000) != 0;
	}
}
