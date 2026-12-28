#include "Scene/SceneRuntime.h"
#include "Audio/SoundPlayback.h"

#include "Audio/SoundService.h"
#include "Camera/CameraService.h"
#include "Matchmaking/Matchmaker.h"
#include "Profiling/Profile.h"
#include "Profiling/ProfilerHost.h"
#include "Registry/ContentRegistry.h"
#include "Registry/SoundRegistry.h"
#include "Scene/SceneEventRelay.h"
#include "UI/FadeService.h"
#include "UI/Subtitle.h"
#include "Util/FormRef.h"
#include "Util/StringUtil.h"
#include "Weapon/WeaponService.h"

#include <spdlog/spdlog.h>

namespace OSF::Scene
{
	bool SceneRuntime::LifecycleValidLocked(const Slot* a_slot, std::string_view a_node, bool a_enter)
	{
		return a_slot && a_slot->node == a_node &&
			!(a_slot->preparation && (a_slot->preparation->cancelled || a_slot->preparation->reset)) &&
			(!a_enter || !a_slot->transitioning || (a_slot->cover && a_slot->cover->committed && !a_slot->cover->cancelled));
	}

	bool SceneRuntime::LifecycleValid(std::int32_t a_handle, std::string_view a_node, bool a_enter)
	{
		std::lock_guard l{ _lock };
		return LifecycleValidLocked(Resolve(a_handle), a_node, a_enter);
	}

	void SceneRuntime::DispatchLifecycleTracks(std::int32_t a_handle, std::string_view a_node, bool a_enter)
	{
		SlotView view;
		bool     preparedExit = false;
		{
			std::lock_guard l{ _lock };
			const auto*     s = Resolve(a_handle);
			if (!LifecycleValidLocked(s, a_node, a_enter)) {
				return;
			}
			view = s->MakeView();
			preparedExit = static_cast<bool>(s->preparation);
		}
		const auto* node = view.definition.get();
		if (!node) {
			return;
		}

		const auto wantPos = a_enter ? Registry::TrackPos::kEnter : Registry::TrackPos::kExit;
		const char* const posName = a_enter ? "enter" : "exit";
		const bool hasPlayer = HasPlayer(view.participants);
		bool dispatchedAny = false;
		const auto stillValid = [&]() {
			return !dispatchedAny || LifecycleValid(a_handle, a_node, a_enter);
		};

		// Lane order: action -> camera -> sound -> cue.
		for (const auto& act : node->actions) {
			if (act.pos != wantPos || ((a_enter || preparedExit) && PreparedEquipmentAction(act.kind))) {
				continue;
			}
			if (!stillValid()) return;
			RunAction(a_handle, a_node, act, posName, hasPlayer);
			dispatchedAny = true;
		}

		if (view.cameraOverridden) {
			if (!node->cameras.empty()) {
				REX::DEBUG("[Scene] scene {:#010x} node '{}' authored cameras suppressed — per-start camera override active", a_handle, a_node);
			}
		} else {
			for (const auto& cam : node->cameras) {
				if (cam.pos != wantPos) {
					continue;
				}
				if (!stillValid()) return;
				RunCamera(a_handle, cam.state, hasPlayer, a_enter ? cam.distance : -1.0f);
				dispatchedAny = true;
			}
		}

		for (const auto& snd : node->sounds) {
			if (snd.pos != wantPos) {
				continue;
			}
			if (!stillValid()) return;
			PlaySound(a_handle, snd.spec, snd.role, snd.emitter);
			dispatchedAny = true;
		}

		for (const auto& cue : node->cues) {
			if (cue.pos != wantPos) {
				continue;
			}
			if (!stillValid()) return;
			DispatchCue(a_handle, a_node, cue.id, cue.role, posName, -1.0f, 0, cue.nativeOnly);
			dispatchedAny = true;
		}
	}

	void SceneRuntime::Fire(std::int32_t a_handle, std::int32_t a_event, std::string_view a_node, std::string_view a_trackPosition,
		std::string_view a_edge)
	{
		OSF_PROFILE_SCOPE("Scene.Fire");
		// Replay before dispatch so SCENE_END listeners see restored actors. Load teardown bypasses this.
		if (a_event == Event::kSceneEnd) {
			ReplayLedger(a_handle);
		}

		// Exit entries run before NODE_EXIT, enter entries after NODE_ENTER; lane order action -> camera -> sound -> cue.
		if (a_event == Event::kNodeExit) {
			DispatchLifecycleTracks(a_handle, a_node, false);
			if (!LifecycleValid(a_handle, a_node, false)) {
				return;
			}
		}

		if (spdlog::should_log(spdlog::level::debug)) {
			REX::DEBUG("[Scene] scene {:#010x} event {:#x} node='{}' trackPosition='{}'", a_handle, a_event, a_node, a_trackPosition);
		}
		SceneEvent e;
		e.scene = a_handle;
		e.event = a_event;
		if (a_event == Event::kSceneEnd) {
			{
				std::lock_guard l{ _lock };
				if (const auto* s = Resolve(a_handle)) {
					e.cause = static_cast<std::int32_t>(s->terminationCause);
				}
			}
			REX::INFO("[Scene] end id='{}' handle={:#010x} cause={}", a_node, a_handle, TerminationCauseName(static_cast<TerminationCause>(e.cause)));
			OSF_PROFILE_HOST_SCENE_END(a_node);
		}
		e.node = std::string(a_node);
		e.edge = std::string(a_edge);
		e.trackPosition = std::string(a_trackPosition);
		e.nativeOnly = (a_event == Event::kCoverBlack);
		SceneEventRelay::GetSingleton().Dispatch(e);

		if (a_event == Event::kNodeEnter) {
			DispatchLifecycleTracks(a_handle, a_node, true);
		}

		// The observer defers to the task queue, so it sees the slot ReleaseSlot retires next.
		if (a_event == Event::kNodeEnter || a_event == Event::kSceneEnd) {
			NotifySceneObserver();
		}
	}

	void SceneRuntime::DispatchCue(std::int32_t a_handle, std::string_view a_node, std::string_view a_cue,
		std::string_view a_role, std::string_view a_trackPosition, float a_time, std::uint64_t a_detectedNs, bool a_nativeOnly)
	{
		OSF_PROFILE_SCOPE("Scene.DispatchCue");
		if (spdlog::should_log(spdlog::level::debug)) {
			REX::DEBUG("[Scene] scene {:#010x} CUE '{}' node='{}' role='{}' trackPosition='{}' time={:.3f}",
				a_handle, a_cue, a_node, a_role, a_trackPosition, a_time);
		}
		SceneEvent e;
		e.scene = a_handle;
		e.event = Event::kCue;
		e.node = std::string(a_node);
		e.cue = std::string(a_cue);
		e.trackPosition = std::string(a_trackPosition);
		e.time = a_time;
		e.detectedNs = a_detectedNs;
		e.nativeOnly = a_nativeOnly;
		if (!a_role.empty()) {
			e.role = std::string(a_role);
			e.actor = ResolveRoleActor(a_handle, a_role);
		}
		SceneEventRelay::GetSingleton().Dispatch(e);
	}

	void SceneRuntime::PlaySound(std::int32_t a_handle, std::string_view a_spec, std::string_view a_role,
		Registry::SoundEmitter a_emitter)
	{
		OSF_PROFILE_SCOPE("Scene.PlaySound");
		RE::Actor* actor = ResolveRoleActor(a_handle, a_role);

		Audio::SoundPlayback::Play(actor, static_cast<std::uint32_t>(a_handle), a_spec, a_emitter,
			std::format("scene {:#010x}", a_handle));
	}

	void SceneRuntime::RunCamera(std::int32_t a_handle, Registry::CameraState a_state, bool a_hasPlayer, float a_distance)
	{
		OSF_PROFILE_SCOPE("Scene.RunCamera");
		const auto stateName = Registry::CameraStateName(a_state);
		// NPC-only scenes must not seize the player's camera.
		if (!a_hasPlayer) {
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — no player participant, no-op", a_handle, stateName);
			return;
		}
		auto& camera = Camera::CameraService::GetSingleton();
		if (a_state == Registry::CameraState::kSceneOrbit && !camera.SceneOrbitAvailable()) {
			// A previous authored free camera must hand back to the engine-owned ship camera.
			UndoMechanism(a_handle, Mechanism::kCameraState);
			RecordMechanism(a_handle, Mechanism::kShipOrbitFallback);
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — scene orbit skipped aboard a ship in space", a_handle, stateName);
			return;
		}
		UndoMechanism(a_handle, Mechanism::kShipOrbitFallback);
		if (a_state == Registry::CameraState::kThirdPersonHold) {
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — third-person hold engaged", a_handle, stateName);
			RecordMechanism(a_handle, Mechanism::kCamera);
			// After the lock, so the seed lands in the live third-person state. 0 = max zoom-out,
			// < 0 = don't seed. Not ledger-tracked; scene end restores the POV.
			camera.SeedThirdPersonZoom(a_distance);
		} else if (a_state == Registry::CameraState::kFreeFly) {
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — free-fly engaged (native, ToggleFreeCameraMode)", a_handle, stateName);
			RecordCameraState(a_handle, Camera::CameraMode::kFreeFly);
		} else if (a_state == Registry::CameraState::kSceneOrbit) {
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — scene orbit engaged (mouse-steered)", a_handle, stateName);
			RecordCameraState(a_handle, Camera::CameraMode::kSceneOrbit);
		} else if (a_state == Registry::CameraState::kVanityOrbit) {
			REX::DEBUG("[Scene] scene {:#010x} camera '{}' — vanity orbit engaged", a_handle, stateName);
			RecordCameraState(a_handle, Camera::CameraMode::kVanityOrbit);
		} else {
			REX::DEBUG("[Scene] scene {:#010x} camera 'none' — vanilla camera untouched", a_handle);
		}
	}

	void SceneRuntime::DispatchAction(std::int32_t a_handle, std::string_view a_node, std::string_view a_type,
		std::string_view a_role, std::string_view a_trackPosition)
	{
		if (spdlog::should_log(spdlog::level::debug)) {
			REX::DEBUG("[Scene] scene {:#010x} ACTION '{}' node='{}' role='{}' trackPosition='{}'",
				a_handle, a_type, a_node, a_role, a_trackPosition);
		}
		SceneEvent e;
		e.scene = a_handle;
		e.event = Event::kAction;
		e.node = std::string(a_node);
		e.actionType = std::string(a_type);
		e.role = std::string(a_role);
		e.trackPosition = std::string(a_trackPosition);
		if (!a_role.empty()) {
			e.actor = ResolveRoleActor(a_handle, a_role);
		}
		SceneEventRelay::GetSingleton().Dispatch(e);
	}

	RE::Actor* SceneRuntime::ResolveRoleActor(std::int32_t a_handle, std::string_view a_role)
	{
		std::lock_guard l{ _lock };
		const Slot*     s = Resolve(a_handle);
		if (!s || s->participants.empty()) {
			return nullptr;
		}
		const auto roleIndex = FindRoleIndex(s->definition.get(), a_role);
		if (!roleIndex || *roleIndex >= s->participants.size()) {
			return nullptr;
		}
		return s->participants[*roleIndex];
	}

	void SceneRuntime::RunAction(std::int32_t a_handle, std::string_view a_node, const Registry::ActionEntry& a_action,
		std::string_view a_trackPosition, bool a_hasPlayer)
	{
		OSF_PROFILE_SCOPE("Scene.RunAction");
		using K = Registry::ActionKind;
		switch (a_action.kind) {
		case K::kControlLock:
			if (a_hasPlayer) {
				REX::DEBUG("[Scene] scene {:#010x} action osf.control.lock engaged player input lock (role '{}')", a_handle, a_action.role);
				RecordMechanism(a_handle, Mechanism::kPlayerInputLock);
			} else {
				REX::DEBUG("[Scene] scene {:#010x} osf.control.lock — no player participant, no-op", a_handle);
			}
			break;
		case K::kControlRelease:
			REX::DEBUG("[Scene] scene {:#010x} action osf.control.release", a_handle);
			UndoMechanism(a_handle, Mechanism::kPlayerInputLock);
			break;
		case K::kFadeOut:
			if (!a_hasPlayer) {
				REX::DEBUG("[Scene] scene {:#010x} osf.fade.out — no player participant, no-op", a_handle);
			} else {
				const float dur = a_action.duration > 0.0f ? a_action.duration : 0.5f;
				const bool posted = UI::FadeService::GetSingleton().FadeToBlack(dur, /*holdMaxSecs*/ 10.0f);
				REX::DEBUG("[Scene] scene {:#010x} osf.fade.out ({:.2f}s ramp, hold={}) — {}",
					a_handle, dur, a_action.hold, posted ? "posted" : "unavailable");
				// hold:true opts out of the cleanup fade-in; the bounded Tick cap still un-fades.
				if (posted && !a_action.hold) {
					RecordMechanism(a_handle, Mechanism::kFade);
				}
			}
			break;
		case K::kFadeIn:
			// Default ramp; `duration` is honoured on fade.out only.
			REX::DEBUG("[Scene] scene {:#010x} osf.fade.in", a_handle);
			UndoMechanism(a_handle, Mechanism::kFade);
			break;
		case K::kEquipmentHide:
			if (RE::Actor* actor = ResolveRoleActor(a_handle, a_action.role)) {
				ApplyHiddenEquipment(a_handle, actor, 0xFFFFFFFFu);
			} else {
				REX::DEBUG("[Scene] scene {:#010x} osf.equipment.hide — role '{}' resolved no actor, skipped",
					a_handle, a_action.role);
			}
			break;
		case K::kEquipmentRestore:
			// TODO: per-role restore; this restores the whole scene's hidden apparel.
			REX::DEBUG("[Scene] scene {:#010x} osf.equipment.restore", a_handle);
			UndoMechanism(a_handle, Mechanism::kEquipment);
			break;
		case K::kEquipmentEquip:
			// Item ref is "<plugin>|0xLOCAL"; the load-order byte is ignored.
			REX::DEBUG("[Scene] scene {:#010x} osf.equipment.equip — attempting (role '{}', item '{}')",
				a_handle, a_action.role, a_action.item);
			if (RE::Actor* actor = ResolveRoleActor(a_handle, a_action.role)) {
				if (auto* object = Util::ResolveBoundObject(a_action.item)) {
					if (!ApplyEquippedItem(a_handle, actor, object)) {
						REX::WARN("[Scene] scene {:#010x} authored equip '{}' could not acquire ownership", a_handle, a_action.item);
					}
				} else {
					REX::WARN("[Scene] scene {:#010x} osf.equipment.equip — item '{}' did not resolve to a loaded form, skipped",
						a_handle, a_action.item);
				}
			} else {
				REX::DEBUG("[Scene] scene {:#010x} osf.equipment.equip — role '{}' resolved no actor, skipped",
					a_handle, a_action.role);
			}
			break;
		case K::kEquipmentUnequip:
			REX::DEBUG("[Scene] scene {:#010x} osf.equipment.unequip", a_handle);
			UndoMechanism(a_handle, Mechanism::kEquipItem);
			break;
		case K::kPropAttach:
			AttachSceneProp(a_handle, a_action);
			break;
		case K::kPropDestroy:
			DestroySceneProp(a_handle, a_action.prop);
			break;
		case K::kWeaponSheathe:
			// Re-draw on cleanup is unconditional, so author this only on an armed role.
			if (RE::Actor* actor = ResolveRoleActor(a_handle, a_action.role)) {
				if (Weapon::WeaponService::GetSingleton().Sheathe(actor)) {
					REX::DEBUG("[Scene] scene {:#010x} osf.weapon.sheathe (role '{}')", a_handle, a_action.role);
					RecordSheathedWeapon(a_handle, actor);
				} else {
					REX::DEBUG("[Scene] scene {:#010x} osf.weapon.sheathe — unavailable on this build, skipped", a_handle);
				}
			} else {
				REX::DEBUG("[Scene] scene {:#010x} osf.weapon.sheathe — role '{}' resolved no actor, skipped",
					a_handle, a_action.role);
			}
			break;
		case K::kWeaponRestore:
			REX::DEBUG("[Scene] scene {:#010x} osf.weapon.restore", a_handle);
			UndoMechanism(a_handle, Mechanism::kWeapon);
			break;
		case K::kVoicePlay:
			if (a_action.set.empty()) {
				REX::WARN("[Scene] scene {:#010x} osf.voice.play — missing 'set' spec, skipped", a_handle);
			} else {
				REX::DEBUG("[Scene] scene {:#010x} osf.voice.play (role '{}', set '{}')", a_handle, a_action.role, a_action.set);
				PlaySound(a_handle, a_action.set, a_action.role, a_action.emitter);
			}
			break;
		case K::kCustom:
		default:
			DispatchAction(a_handle, a_node, a_action.type, a_action.role, a_trackPosition);
			break;
		}
	}
}
