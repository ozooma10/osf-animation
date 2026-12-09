#include "Scene/SceneRuntime.h"
#include "Profiling/Profile.h"

#include "Animation/GraphManager.h"
#include "Input/InputService.h"
#include "Matchmaking/Matchmaker.h"
#include "Registry/ContentRegistry.h"
#include "Scene/SceneEventRelay.h"
#include "Scene/SceneNavigation.h"
#include "Scene/SceneTiming.h"
#include "UI/FadeService.h"
#include "UI/HudMessage.h"
#include "Util/FormRef.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>

namespace OSF::Scene
{
	namespace
	{
		// Opaque to the playback layer; ascending lane = same-tick order action -> camera -> sound -> cue.
		constexpr std::uint8_t kLaneAction = 0;
		constexpr std::uint8_t kLaneCamera = 1;
		constexpr std::uint8_t kLaneSound = 2;
		constexpr std::uint8_t kLaneCue = 3;

		// `atFrame` entries use absolute `seconds` so they land on the authored frame at any clip length.
		// Enter/exit entries are fired by lifecycle dispatch, not here.
		template <class Entry>
		void ScheduleMarks(Animation::PlaybackPlan& a_plan, const std::vector<Entry>& a_entries, std::uint8_t a_lane)
		{
			for (std::size_t i = 0; i < a_entries.size(); i++) {
				const auto& e = a_entries[i];
				auto stage = a_plan.stages.size() - 1;
				if constexpr (requires { e.stage; }) {
					stage = e.stage.value_or(stage);
				}
				auto& marks = a_plan.stages.at(stage).marks;
				if (e.pos == Registry::TrackPos::kFraction) {
					marks.push_back({ .fraction = e.fraction, .seconds = Registry::TrackSeconds(e),
						.everyLoop = e.everyLoop, .atEnd = false, .lane = a_lane, .token = std::to_string(i) });
				} else if (e.pos == Registry::TrackPos::kEnd) {
					marks.push_back({ .atEnd = true, .lane = a_lane, .token = std::to_string(i) });
				}
			}
		}

		bool ParseIndexToken(std::string_view a_token, std::size_t a_count, std::size_t& a_out)
		{
			std::size_t idx = 0;
			const auto* first = a_token.data();
			const auto [ptr, ec] = std::from_chars(first, first + a_token.size(), idx);
			if (ec != std::errc{} || idx >= a_count) {
				return false;
			}
			a_out = idx;
			return true;
		}

		void ApplyNodeMarks(Animation::PlaybackPlan& a_plan, const Registry::NodeDef& a_node)
		{
			if (a_plan.stages.empty()) {
				return;
			}
			// Every lane's token is the entry index into the node's lane.
			ScheduleMarks(a_plan, a_node.cues, kLaneCue);
			ScheduleMarks(a_plan, a_node.actions, kLaneAction);
			ScheduleMarks(a_plan, a_node.sounds, kLaneSound);
			ScheduleMarks(a_plan, a_node.cameras, kLaneCamera);
		}

		// Highest priority wins; ties keep declaration order.
		const Registry::SceneEdge* SelectAutoEdge(const Registry::NodeDef& a_node, Registry::EdgeWhen a_when)
		{
			const Registry::SceneEdge* best = nullptr;
			for (const auto& e : a_node.edges) {
				if (e.when == a_when && (!best || e.priority > best->priority)) {
					best = &e;
				}
			}
			return best;
		}
	}

	void SceneRuntime::OnTimedMarks(Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_participants,
		const std::vector<Animation::FiredMark>& a_marks)
	{
		OSF_PROFILE_SCOPE("Scene.OnTimedMarks");
		OSF_PROFILE_GAUGE("Scene.OnTimedMarks.Batch", a_marks.size());
		(void)a_participants;
		if (a_marks.empty()) {
			return;
		}

		// Lane order action -> camera -> sound -> cue. Batches usually arrive ordered (one mark, or one lane), so copy
		// and stable-sort only when they don't.
		const auto byLane = [](const Animation::FiredMark& a_lhs, const Animation::FiredMark& a_rhs) { return a_lhs.lane < a_rhs.lane; };
		std::vector<Animation::FiredMark> sortedMarks;
		const std::vector<Animation::FiredMark>* ordered = &a_marks;
		if (!std::is_sorted(a_marks.begin(), a_marks.end(), byLane)) {
			sortedMarks = a_marks;
			std::stable_sort(sortedMarks.begin(), sortedMarks.end(), byLane);
			ordered = &sortedMarks;
		}

		std::int32_t handle = 0;
		std::string oldNode;
		std::vector<RE::Actor*> participants;
		Registry::NodeRef definition;
		bool cameraOverridden = false;
		{
			std::lock_guard l{ _lock };
			Slot* s = FindSlotForPlayback(a_playbackId, &handle);
			if (!s || s->transitioning) {
				return;  // standalone playback, preparing, or stale task from a replaced node
			}
			oldNode = s->node;
			participants = s->participants;
			definition = s->definition;
			cameraOverridden = s->cameraOverridden;
		}

		const auto def = definition;
		const auto* node = def.get();
		const bool hasPlayer = HasPlayer(participants);

		// Cues are deferred until the tick's other entries have run. `def` pins the definition, so node entries stay valid.
		std::vector<const Registry::CueEntry*> cues;
		std::vector<const Animation::FiredMark*> cueMarks;
		for (const auto& m : *ordered) {
			if (!LifecycleValid(handle, oldNode, true))
				return;
			if (m.lane == kLaneCue) {
				std::size_t idx = 0;
				if (node && ParseIndexToken(m.token, node->cues.size(), idx)) {
					cues.push_back(&node->cues[idx]);
					cueMarks.push_back(&m);
				}
			} else if (m.lane == kLaneAction && node) {
				std::size_t idx = 0;
				if (ParseIndexToken(m.token, node->actions.size(), idx)) {
					RunAction(handle, oldNode, node->actions[idx], "", hasPlayer);
				}
			} else if (m.lane == kLaneSound && node) {
				std::size_t idx = 0;
				if (ParseIndexToken(m.token, node->sounds.size(), idx)) {
					const auto& snd = node->sounds[idx];
#ifdef OSF_ANIMATION_SMOKE
					Testing::D3AudioProbe::BeginMark(handle, a_playbackId, oldNode, m.lane, m.token, m.detectedNs, m.d3MotionLateNs, m.d3InputDelta);
#endif
					PlaySound(handle, snd.spec, snd.role, snd.emitter);
#ifdef OSF_ANIMATION_SMOKE
					Testing::D3AudioProbe::EndMark();
#endif
				}
			} else if (m.lane == kLaneCamera && node && !cameraOverridden) {
				std::size_t idx = 0;
				if (ParseIndexToken(m.token, node->cameras.size(), idx)) {
					RunCamera(handle, node->cameras[idx].state, hasPlayer, node->cameras[idx].distance);
				}
			}
		}

		// TODO: thread the fired fraction back from the Scene; time is sent as -1.
		for (std::size_t cueIndex = 0; cueIndex < cues.size(); ++cueIndex) {
			if (!LifecycleValid(handle, oldNode, true))
				return;
			const auto& cue = *cues[cueIndex];
			const auto& mark = *cueMarks[cueIndex];
#ifdef OSF_ANIMATION_SMOKE
			Testing::D3AudioProbe::BeginMark(handle, a_playbackId, oldNode, mark.lane, mark.token, mark.detectedNs, mark.d3MotionLateNs, mark.d3InputDelta);
#endif
			DispatchCue(handle, oldNode, cue.id, cue.role, "", -1.0f, mark.detectedNs, cue.nativeOnly);
#ifdef OSF_ANIMATION_SMOKE
			Testing::D3AudioProbe::EndMark();
#endif
		}

		// First fired cue with a matching trigger edge wins. Re-resolve: an action above may have
		// ended the scene or changed the node.
		std::string newNode;
		bool triggered = false;
		bool end = false;
		bool covered = false;
		{
			std::lock_guard l{ _lock };
			Slot* s = Resolve(handle);
			if (s && s->playbackId == a_playbackId && s->node == oldNode && !s->transitioning) {
				const auto d = s->definition;
				const auto* n = d.get();
				if (n) {
					for (const auto* cue : cues) {
						const Registry::SceneEdge* edge = nullptr;
						for (const auto& e : n->edges) {
							if (e.when == Registry::EdgeWhen::kTrigger && Util::IEquals(e.trigger, cue->id)) {
								edge = &e;
								break;
							}
						}
						if (edge) {
							triggered = true;
							covered = edge->covered;
							if (edge->to == "$end" || s->singleStage) {
								end = true;
							} else {
								newNode = edge->to;
							}
							s->transitioning = true;
							if (end) s->ending = true;
							break;
						}
					}
				}
			}
		}
		if (triggered) {
			REX::DEBUG("[Scene] scene {:#010x} cue-trigger node '{}' -> {}", handle, oldNode, end ? "$end" : newNode);
			ApplyTransition(handle, oldNode, newNode, end, TransitionOrigin::TimedCue, covered);
		}
	}

	bool SceneRuntime::PreparePlayback(const std::shared_ptr<PreparedTransition>& p)
	{
		OSF_PROFILE_SCOPE("Scene.PreparePlayback");
		if (p->context.kind == Preparation::Kind::Stage || p->context.kind == Preparation::Kind::Refresh)
			return true; // this session already owns its active playback timeline
		if (p->cast.empty() || !PreparationValid(p)) return false;
		// Definitions and destination cast are pinned by the attempt. No slot identity or
		// alignment state changes until the prepared resources pass final admission.
		float loopScale = 1.0f;
		bool autoAdvance = true;
		std::optional<Animation::WorldPlacementMode> placementOverride;
		AnchorOverride anchor;
		AnchorOverride frozenAnchor;
		ActorBaseline baseline;
		{
			std::lock_guard l{ _lock };
			const auto* s = Resolve(p->context.scene);
			if (!s || s->preparation != p) return false;
			anchor = p->context.kind == Preparation::Kind::Transition ? p->anchor : s->anchor;
			frozenAnchor = s->frozenAnchor;
			baseline = s->baseline;
			loopScale = s->loopScale;
			autoAdvance = p->autoAdvanceOverride.value_or(s->autoAdvance);
			placementOverride = s->worldPlacement;
		}
		auto plan = p->plan;
		if (!plan) {
			const auto* node = p->target.get();
			if (!node || node->stages.empty()) return false;
			// Clip warm-up usually built it already.
			plan = p->nodePlan ? std::move(p->nodePlan) : Registry::ContentRegistry::GetSingleton().BuildNodePlan(p->target, p->cast.size());
			p->nodePlan.reset();
			if (!plan) {
				REX::WARN("[Scene] node '{}' not playable for {} participant(s)", p->context.toNode, p->cast.size());
				return false;
			}
			ApplyNodeTiming(*plan, *node, loopScale);
			plan->autoAdvance = autoAdvance;
			ApplyNodeMarks(*plan, *node);
		}
		if ((p->context.kind == Preparation::Kind::Start || p->context.kind == Preparation::Kind::Transition) &&
			p->overrides.blendIn && std::isfinite(*p->overrides.blendIn) && *p->overrides.blendIn >= 0.0f) {
			plan->blendIn = *p->overrides.blendIn;
			if (p->context.toStage >= 0 && static_cast<std::size_t>(p->context.toStage) < plan->stages.size()) {
				plan->stages[static_cast<std::size_t>(p->context.toStage)].blendIn = *p->overrides.blendIn;
			}
		}
		if (p->startTime > 0.0f && std::isfinite(p->startTime) &&
			p->context.toStage >= 0 && static_cast<std::size_t>(p->context.toStage) < plan->stages.size()) {
			plan->stages[static_cast<std::size_t>(p->context.toStage)].startTime = p->startTime;
		}
		ApplyScenePlacement(*plan, anchor, frozenAnchor, baseline, p->cast);
		if (placementOverride) plan->SetWorldPlacementMode(*placementOverride);
		p->playback = Animation::GraphManager::GetSingleton().PrepareSynchronized(p->cast, *plan,
			p->context.toStage, _playbackSinkId);
		return p->playback && PreparationValid(p);
	}

	void SceneRuntime::StopGraph(const std::vector<RE::Actor*>& a_participants,
		Animation::PlaybackId a_expectedPlayback)
	{
		if (!a_participants.empty() && a_participants.front()) {
			Animation::GraphManager::GetSingleton().StopScene(a_participants.front(), a_expectedPlayback);
		}
	}

	void SceneRuntime::EngageDefaultPlayerInputLock(std::int32_t a_handle, bool a_playerInputLock,
		const std::vector<RE::Actor*>& a_participants)
	{
		if (!HasPlayer(a_participants)) {
			return;
		}
		if (!a_playerInputLock) {
			UndoMechanism(a_handle, Mechanism::kPlayerInputLock);
			REX::DEBUG("[Scene] scene {:#010x} default player input lock skipped — opted out (playerInputLock:false)", a_handle);
			return;
		}
		REX::DEBUG("[Scene] scene {:#010x} default player input lock engaged — player is a participant", a_handle);
		RecordMechanism(a_handle, Mechanism::kPlayerInputLock);
	}

	void SceneRuntime::EngageDefaultCamera(std::int32_t a_handle,
		bool a_playerInputLock, std::string_view a_cameraOverride, const std::vector<RE::Actor*>& a_participants)
	{
		if (!HasPlayer(a_participants)) {
			return;
		}
		// Same gate as the input lock: opting out keeps the free camera too.
		if (!a_playerInputLock) {
			REX::DEBUG("[Scene] scene {:#010x} default camera skipped — player input lock disabled", a_handle);
			return;
		}

		if (!a_cameraOverride.empty()) {
			REX::DEBUG("[Scene] scene {:#010x} camera overridden at start -> '{}'", a_handle, a_cameraOverride);
			const auto state = Registry::ParseCameraState(a_cameraOverride);
			if (!state) {
				REX::DEBUG("[Scene] scene {:#010x} camera override '{}' is unknown — no-op", a_handle, a_cameraOverride);
				return;
			}
			RunCamera(a_handle, *state, true, 0.0f);
			return;
		}
		// An authored entry-node enter camera wins; DispatchLifecycleTracks engages it.
		{
			std::lock_guard l{ _lock };
			const Slot*     s = Resolve(a_handle);
			if (const auto* node = s ? s->definition.get() : nullptr) {
				for (const auto& cam : node->cameras) {
					if (cam.pos == Registry::CameraPos::kEnter) {
						return;
					}
				}
			}
		}
		REX::DEBUG("[Scene] scene {:#010x} default camera engaged — no authored camera, framing cast with native-assisted orbit", a_handle);
		RunCamera(a_handle, Registry::CameraState::kSceneOrbit, true, 0.0f);
	}

	void SceneRuntime::FadeSceneStart(std::int32_t a_handle, bool a_fade, const std::vector<RE::Actor*>& a_participants)
	{
		if (!HasPlayer(a_participants)) {
			return;
		}
		if (!a_fade) {
			REX::DEBUG("[Scene] scene {:#010x} default start fade skipped — opted out (fade:false)", a_handle);
			return;
		}
		const bool posted = UI::FadeService::GetSingleton().FadeToBlack(/*fadeSecs*/ 0.5f, /*holdMaxSecs*/ 1.0f);
		REX::DEBUG("[Scene] scene {:#010x} default start fade — {}", a_handle, posted ? "posted" : "unavailable");
	}

	void SceneRuntime::CompleteStart(std::int32_t a_handle, std::string_view a_node,
		const std::vector<RE::Actor*>& a_participants, bool a_playerInputLock, bool a_fade, const StartOverrides& a_over)
	{
		const std::string_view cameraOverride = a_over.camera ? std::string_view(*a_over.camera) : std::string_view{};
		EngageDefaultPlayerInputLock(a_handle, a_playerInputLock, a_participants);
		EngageDefaultCamera(a_handle, a_playerInputLock, cameraOverride, a_participants);
		FadeSceneStart(a_handle, a_fade, a_participants);
		EngageDefaultSceneControls(a_handle, a_node, a_over.sceneControls, a_playerInputLock, a_participants);
		REX::INFO("[Scene] start id='{}' handle={:#010x}", a_node.empty() ? "<ad-hoc>" : a_node, a_handle);
		Fire(a_handle, Event::kSceneBegin, a_node, "");
		{
			std::lock_guard l{ _lock };
			const auto*     slot = Resolve(a_handle);
			if (!slot || slot->transitioning || slot->node != a_node)
				return;
		}
		Fire(a_handle, Event::kNodeEnter, a_node, "enter");
	}

	void SceneRuntime::EngageDefaultSceneControls(std::int32_t a_handle, std::string_view a_defId, std::optional<bool> a_controlOverride, bool a_playerInputLock, const std::vector<RE::Actor*>& a_participants)
	{
		Registry::SceneControls      controls;  // default: enabled, all capabilities, unlocked
		std::optional<std::uint32_t> explicitCapabilities;
		std::optional<bool>          explicitLocked;
		{
			std::lock_guard l{ _lock };
			if (const Slot* s = Resolve(a_handle)) {
				if (!a_defId.empty() && s->definition) {
					controls = s->definition->sceneControls;
				}
				explicitCapabilities = s->sceneControlCapabilitiesOverride;
				explicitLocked = s->sceneControlLockedOverride;
			}
		}
		const auto resolved = Input::ResolveSceneControls(
			controls.enabled, controls.capabilities, controls.locked,
			a_controlOverride, a_playerInputLock, explicitCapabilities, explicitLocked);
		if (!resolved.enabled || resolved.capabilities == 0) {
			UndoMechanism(a_handle, Mechanism::kInputChannel);
			Input::InputService::GetSingleton().Release(a_handle);
			REX::DEBUG("[Scene] scene {:#010x} scene controls disabled by config", a_handle);
			return;
		}
		if (!HasPlayer(a_participants)) {
			return;
		}
		Input::Grant grant;
		grant.handle = a_handle;
		grant.capabilities = resolved.capabilities;
		grant.driver = RE::PlayerCharacter::GetSingleton();
		grant.locked = resolved.locked;
		RecordInputChannel(a_handle, grant);
		REX::DEBUG("[Scene] scene {:#010x} scene controls engaged (capabilities {:#x}, locked {})", a_handle, grant.capabilities, grant.locked);
	}

	bool SceneRuntime::SetControlCapabilities(std::int32_t a_scene, std::uint32_t a_capabilities, bool a_locked)
	{
		if ((a_capabilities & ~Input::kAllCapabilities) != 0) {
			return false;
		}
		std::string             node;
		std::optional<bool>     controlOverride;
		bool                    playerInputLock = true;
		std::vector<RE::Actor*> participants;
		bool                    live = false;
		{
			std::lock_guard l{ _lock };
			Slot* s = Resolve(a_scene);
			if (!s) {
				return false;
			}
			s->sceneControlCapabilitiesOverride = a_capabilities;
			s->sceneControlLockedOverride = a_locked;
			if (s->playbackId != 0) {
				live = true;
				node = s->node;
				controlOverride = s->sceneControlsOverride;
				playerInputLock = s->playerInputLockOverride.value_or(s->definition ? s->definition->playerInputLock : true);
				participants = s->participants;
			}
		}
		if (live) {
			EngageDefaultSceneControls(a_scene, node, controlOverride, playerInputLock, participants);
		}
		return true;
	}

	void SceneRuntime::ApplyTransition(std::int32_t handle, std::string_view oldNode, std::string_view newNode, bool end, TransitionOrigin origin, bool covered)
	{
		OSF_PROFILE_SCOPE("Scene.ApplyTransition");
		SlotView old;
		if (!SnapshotSlot(handle, old) || old.node != oldNode)
			return;
		if (end) {
			auto pins = std::make_shared<std::vector<RE::NiPointer<RE::Actor>>>();
			for (auto* actor : old.participants) pins->emplace_back(actor);
			Util::NativeMainThreadQueue::Post([this, handle, old, pins] {
				SlotView live;
				if (!SnapshotSlot(handle, live) || live.playbackId != old.playbackId)
					return;
				Fire(handle, Event::kNodeExit, old.node, "exit");
				if (!SnapshotSlot(handle, live) || live.playbackId != old.playbackId)
					return;
				StopGraph(old.participants, old.playbackId);
				Fire(handle, Event::kSceneEnd, old.node, "");
				ReleaseSlot(handle);
			});
			return;
		}
		ReplaceOptions options;
		options.covered = covered;
		AdmitTransition(handle, newNode, {}, options, origin, &old);
	}

	void SceneRuntime::EndTransition(std::int32_t a_handle)
	{
		{
			std::lock_guard l{ _lock };
			if (Slot* s = Resolve(a_handle)) {
				s->transitioning = false;
			}
		}
		FlushPendingStop(a_handle);
	}

	bool SceneRuntime::FlushPendingStop(std::int32_t a_handle)
	{
		std::string oldNode;
		{
			std::lock_guard l{ _lock };
			Slot*           s = Resolve(a_handle);
			if (!s || s->ending || s->preparation || s->cover || s->transitioning) {
				return false;
			}
			TerminationCause cause = TerminationCause::kCancelled;
			if (!s->pendingStop.Consume(cause)) {
				return false;
			}
			s->terminationCause = cause;
			s->transitioning = true;
			s->ending = true;
			oldNode = s->node;
		}
		ApplyTransition(a_handle, oldNode, "", true, TransitionOrigin::Caller);
		return true;
	}

	std::int32_t SceneRuntime::QueueStartSlot(
		std::string_view                             a_node,
		std::int32_t                                 a_startStage,
		const std::vector<RE::Actor*>&               a_participants,
		const Registry::NodeRef&                     a_definition,
		std::optional<Animation::PlaybackPlan>       a_plan,
		const AnchorOverride&                        a_anchor,
		const StartOverrides&                        a_over,
		float                                        a_defaultSpeed,
		bool                                         a_playerInputLock,
		bool                                         a_fade,
		std::optional<Animation::WorldPlacementMode> a_worldPlacement)
	{
		const std::int32_t handle = MintSlot(a_node, a_participants);
		if (!handle) {
			return 0;
		}
		// Store before the first play; plans are rebuilt per node, so these re-apply rather than compound.
		{
			std::lock_guard l{ _lock };
			if (Slot* s = Resolve(handle)) {
				s->definition = a_definition;
				s->anchorRef.reset(a_over.anchorRef);
				s->anchorBase = a_over.anchorBase;
				if (a_anchor.set) {
					s->anchor = a_anchor;
				}
				s->loopScale = a_over.loopScale;
				s->speed.Set(a_over.speed.value_or(a_defaultSpeed));
				if (a_plan) {
					s->speed.Apply(*a_plan);
				}
				s->worldPlacement = a_worldPlacement;
				s->cameraOverridden = a_over.camera.has_value();
				s->playerInputLockOverride = a_over.playerInputLock;
				s->sceneControlsOverride = a_over.sceneControls;
			}
		}
		auto p = std::make_shared<PreparedTransition>();
		p->context.scene = handle;
		p->context.kind = Preparation::Kind::Start;
		p->context.toNode = std::string(a_node);
		p->context.toStage = a_startStage;
		p->old = { std::string(a_node), a_participants, 0, a_definition, a_over.camera.has_value() };
		p->cast = a_participants;
		p->target = a_definition;
		p->plan = std::move(a_plan);
		p->overrides = a_over;
		p->defaults = true;
		p->playerInputLock = a_playerInputLock;
		p->fade = a_fade;
		if (!QueuePreparation(p)) {
			ReleaseSlot(handle);
			return 0;
		}
		return handle;  // reserved; SCENE_BEGIN is emitted only after preparation/playback commit
	}

	std::int32_t SceneRuntime::Start(const Registry::NodeRef& a_definition, std::int32_t a_startStage,
		const std::vector<RE::Actor*>& a_participants, const AnchorOverride& a_anchor, const StartOverrides& a_over,
		const std::vector<std::string>* a_roles)
	{
		OSF_PROFILE_SCOPE("Scene.Start");
		if (!a_definition) {
			return 0;
		}
		auto& registry = Registry::ContentRegistry::GetSingleton();
		auto  selected = a_definition;
		if (selected->legacyStages && !selected->legacyStages->empty() && a_startStage > 0) {
			if (static_cast<std::size_t>(a_startStage) >= selected->legacyStages->size()) {
				return 0;
			}
			selected = registry.Find((*selected->legacyStages)[a_startStage], selected);
			a_startStage = 0;
		}
		const auto definition = registry.ResolveLoopGlobals(selected);
		if (!definition) {
			return 0;
		}
		std::vector<RE::Actor*>        boundCast;
		const std::vector<RE::Actor*>* cast = &a_participants;
		if (a_roles) {
			if (a_participants.size() != a_roles->size()) {
				REX::ERROR("[Scene] StartSceneRoles '{}': {} actor(s) vs {} role name(s)",
					definition->id, a_participants.size(), a_roles->size());
				return 0;
			}
			std::string bindingError;
			if (!Matchmaking::BindSceneRoles(*definition, a_participants, *a_roles, boundCast, bindingError)) {
				REX::ERROR("[Scene] StartSceneRoles '{}': {}", definition->id, bindingError);
				return 0;
			}
			cast = &boundCast;
		}
		if (cast->empty() || cast->size() != definition->roles.size() ||
			a_startStage < 0 || static_cast<std::size_t>(a_startStage) >= definition->stages.size()) {
			return 0;
		}
		const auto& id = definition->id;
		// Every def start funnels here: participants[i] must satisfy roles[i]'s filters.
		for (std::size_t i = 0; i < cast->size(); ++i) {
			if (!Matchmaking::RoleAccepts(definition->roles[i], (*cast)[i])) {
				REX::WARN("[Scene] start '{}' refused — actor {:X} fails role '{}' filters",
					id, (*cast)[i] ? (*cast)[i]->formID : 0, definition->roles[i].name);
				return 0;
			}
		}

		return QueueStartSlot(
			id, a_startStage, *cast, definition, std::nullopt, a_anchor, a_over,
			/*a_defaultSpeed*/ 1.0f,
			a_over.playerInputLock.value_or(definition->playerInputLock),
			a_over.fade.value_or(definition->fade),
			a_over.worldPlacement);
	}

	bool SceneRuntime::Stop(std::int32_t a_scene)
	{
		return StopWithCause(a_scene, TerminationCause::kCancelled);
	}

	bool SceneRuntime::StopWithCause(std::int32_t a_scene, TerminationCause a_cause)
	{
		std::string oldNode;
		{
			std::lock_guard l{ _lock };
			Slot*           s = Resolve(a_scene);
			if (!s)
				return false;
			if (s->ending)
				return true;
			s->followUp.Clear();
			if (s->cover) {
				s->cover->cancelled = true;
				RecordStopCause(s->cover->cancelCause, a_cause, TerminationCause::kInterrupted);
				if (!s->preparation) s->transitioning = false;
			}
			if (s->preparation) {
				const auto p = s->preparation;
				p->cancelled = true;
				RecordStopCause(p->cancelCause, a_cause, TerminationCause::kInterrupted);
				if (a_cause == TerminationCause::kInterrupted) p->interrupted = true;
				Util::NativeMainThreadQueue::Post([this, p] {
					if (p->context.attempt)
						_preparers.Cancel(p->context.attempt, p->reset ? Preparation::Outcome::WorldReset : Preparation::Outcome::Cancelled);
				});
				return true;
			}
			if (s->transitioning) {
				s->pendingStop.Latch(a_cause, TerminationCause::kInterrupted);
				return true;
			}
			oldNode = s->node;
			s->terminationCause = a_cause;
			s->transitioning = true;
			s->ending = true;
		}

		ApplyTransition(a_scene, oldNode, /*a_newNode*/ "", /*a_end*/ true, TransitionOrigin::Caller);
		return true;
	}

	bool SceneRuntime::StopForActor(RE::Actor* a_actor)
	{
		std::int32_t handle = 0;
		{
			std::lock_guard l{ _lock };
			if (!FindSlotForActor(a_actor, &handle)) {
				return false;
			}
		}
		return Stop(handle);
	}

	std::int32_t SceneRuntime::StartFromPlan(const std::vector<RE::Actor*>& a_participants, Animation::PlaybackPlan a_plan,
		std::int32_t a_startStage, const AnchorOverride& a_anchor, const StartOverrides& a_over)
	{
		if (a_participants.empty() || a_plan.stages.empty()) {
			return 0;
		}
		if (a_startStage < 0 || static_cast<std::size_t>(a_startStage) >= a_plan.stages.size()) {
			return 0;
		}
		if (!Animation::HasValidRolePolicyShape(a_plan, a_participants.size())) {
			return 0;
		}
		auto* player = static_cast<RE::Actor*>(RE::PlayerCharacter::GetSingleton());
		for (std::size_t i = 0; i < a_participants.size(); ++i) {
			const auto skeleton = i < a_plan.skeletonTargets.size()
				? a_plan.skeletonTargets[i]
				: Animation::SkeletonTarget::kThirdPerson;
			if (!Animation::SkeletonTargetAcceptsActor(skeleton, player && a_participants[i] == player)) {
				REX::WARN("[Scene] StartFromPlan refused — actor {:X} cannot use first-person skeleton (player only)",
					a_participants[i] ? a_participants[i]->formID : 0);
				return 0;
			}
		}
		const auto placement = a_over.worldPlacement.value_or(a_plan.anchored
			? Animation::WorldPlacementMode::kAnchorAndPin
			: Animation::WorldPlacementMode::kFollowActor);
		const float defaultSpeed = a_plan.speed;
		return QueueStartSlot(
			"$adhoc", a_startStage, a_participants, {}, std::move(a_plan), a_anchor, a_over,
			defaultSpeed,
			a_over.playerInputLock.value_or(true),
			a_over.fade.value_or(false),
			placement);
	}

	bool SceneRuntime::TakeEdge(std::int32_t a_scene,
		const std::function<const Registry::SceneEdge*(const Registry::NodeDef&)>& a_selectEdge)
	{
		std::string oldNode;
		std::string newNode;
		bool end = false;
		bool covered = false;
		{
			std::lock_guard l{ _lock };
			Slot* s = Resolve(a_scene);
			if (!s) {
				return false;
			}
			if (s->transitioning) {
				REX::DEBUG("[Scene] edge on scene {:#010x} ignored — a transition is already in flight", a_scene);
				return false;
			}
			const auto def = s->definition;
			const auto* node = def.get();
			if (!node) {
				return false;
			}
			const Registry::SceneEdge* edge = a_selectEdge(*node);
			if (!edge) {
				return false;
			}
			covered = edge->covered;
			oldNode = s->node;
			if (edge->to == "$end") {
				end = true;
			} else if (s->singleStage) {
				// Single-stage: leaving the node is a cancel; an authored $end stays a completion.
				end = true;
				s->terminationCause = TerminationCause::kCancelled;
			} else {
				newNode = edge->to;
			}
			s->transitioning = true;
			if (end) s->ending = true;
		}

		ApplyTransition(a_scene, oldNode, newNode, end, TransitionOrigin::ManualEdge, covered);
		return true;
	}

	bool SceneRuntime::CanAdvanceToNext(std::int32_t a_scene, Animation::PlaybackId a_playback,
		std::int32_t a_stage, std::int32_t a_stageCount)
	{
		std::lock_guard l{ _lock };
		const auto* slot = Resolve(a_scene);
		if (!slot || !a_playback || slot->playbackId != a_playback || slot->transitioning || slot->singleStage)
			return false;
		const auto target = SelectAdvanceTarget(slot->definition.get(), a_stage, a_stageCount, false);
		return target.kind == AdvanceTarget::NextSegment || target.kind == AdvanceTarget::DefaultEdge;
	}

	bool SceneRuntime::Advance(std::int32_t a_scene)
	{
		SlotView view;
		bool singleStage = false;
		{
			std::lock_guard l{ _lock };
			const auto* s = Resolve(a_scene);
			if (!s || s->transitioning || !s->playbackId || s->participants.empty()) return false;
			view = s->MakeView();
			singleStage = s->singleStage;
		}
		auto& gm = Animation::GraphManager::GetSingleton();
		const auto current = gm.GetScenePlayback(view.participants.front(), view.playbackId);
		if (!current) return false;
		const auto target = SelectAdvanceTarget(view.definition.get(), current->stage, current->stageCount, singleStage);
		switch (target.kind) {
		case AdvanceTarget::None: return false;
		case AdvanceTarget::Stop: return Stop(a_scene);
		case AdvanceTarget::NextSegment:
			return gm.SetSceneStage(view.participants.front(), current->stage + 1, view.playbackId);
		case AdvanceTarget::DefaultEdge:
			return TakeEdge(a_scene, [&](const Registry::NodeDef& node) {
				return &node == view.definition.get() ? target.edge : nullptr;
			});
		case AdvanceTarget::Finish: break;
		}
		{
			std::lock_guard l{ _lock };
			auto* s = Resolve(a_scene);
			if (!s || s->transitioning || s->playbackId != view.playbackId || s->node != view.node) return false;
			s->transitioning = true;
			s->ending = true;
		}
		ApplyTransition(a_scene, view.node, {}, true, TransitionOrigin::Caller);
		return true;
	}

	bool SceneRuntime::Navigate(std::int32_t a_scene, std::string_view a_edgeId)
	{
		OSF_PROFILE_SCOPE("Scene.Navigate");
		return TakeEdge(a_scene, [a_edgeId](const Registry::NodeDef& a_node) -> const Registry::SceneEdge* {
			for (const auto& e : a_node.edges) {
				if (e.when == Registry::EdgeWhen::kAdvance && Util::IEquals(e.id, a_edgeId)) {
					return &e;
				}
			}
			return nullptr;
		});
	}

	bool SceneRuntime::OnGraphAutoEnd(Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_participants,
		Animation::PlaybackEndReason a_reason)
	{
		(void)a_participants;  // the slot is selected by playback id, not actors
		std::int32_t handle = 0;
		std::string oldNode;
		std::string newNode;
		bool end = false;
		bool covered = false;
		bool tookEdge = false;
		std::optional<Slot::FollowUpTarget> followUp;
		SlotView oldView;
		{
			std::lock_guard l{ _lock };

			// Actors may already belong to a replacement scene by the time this deferred task runs.
			Slot* s = FindSlotForPlayback(a_playbackId, &handle);
			if (!s) {
				return false;  // standalone scene, or stale task
			}
			if (s->transitioning) {
				// Completion makes resuming the source unsafe. Interruption also cancels admission.
				if (s->preparation) {
					s->preparation->automatic = true;
					if (a_reason == Animation::PlaybackEndReason::kInterrupted) {
						s->preparation->interrupted = true;
						s->preparation->cancelled = true;
					}
				}
				// The in-flight transition owns teardown; don't leave an ended source on veto.
				REX::DEBUG("[Scene] auto-end for scene {:#010x} skipped — a transition is already in flight", handle);
				return true;
			}

			oldNode = s->node;

			// Files scenes have no edges and end here; returning false instead would leak the handle.
			const auto def = s->definition;
			const auto* node = def.get();
			if (a_reason == Animation::PlaybackEndReason::kInterrupted) {
				s->terminationCause = TerminationCause::kInterrupted;
				end = true;  // unloaded / AI-disabled; never advance an edge
			} else if (!node) {
				end = true;
			} else {
				const auto wantWhen = (a_reason == Animation::PlaybackEndReason::kTimerComplete && node->timerSec >= 0.0f)
					? Registry::EdgeWhen::kTimer
					: (node->loopMode == Registry::LoopMode::kCount ? Registry::EdgeWhen::kLoops : Registry::EdgeWhen::kEnd);
				const Registry::SceneEdge* edge = SelectAutoEdge(*node, wantWhen);
				if (edge) {
					tookEdge = true;
					covered = edge->covered;
					if (edge->to == "$end" || s->singleStage) {
						end = true;
					} else {
						newNode = edge->to;
					}
				} else {
					end = true;  // terminal completion
				}
			}
			if (auto consumed = s->followUp.ConsumeOnCompletion(
					end, a_reason == Animation::PlaybackEndReason::kInterrupted, s->singleStage)) {
				end = false;
				oldView = s->MakeView();
				followUp = std::move(consumed);
			}
			s->transitioning = true;
			if (end) s->ending = true;
		}

		if (followUp) {
			REX::DEBUG("[Scene] scene {:#010x} auto-end node '{}' -> follow-up '{}'",
				handle, oldNode, followUp->nodeId);
			AdmitTransition(handle, followUp->nodeId, followUp->roles, followUp->options,
				TransitionOrigin::PlaybackCompletion, &oldView);
			return true;
		}

		const char* reasonStr = a_reason == Animation::PlaybackEndReason::kTimerComplete ? "timer"
			: (a_reason == Animation::PlaybackEndReason::kInterrupted ? "interrupted" : "loops");
		REX::DEBUG("[Scene] scene {:#010x} auto-end (reason={}) node '{}' -> {}{}",
			handle, reasonStr, oldNode, end ? "$end" : newNode, tookEdge ? "" : " (terminal, no edge)");

		ApplyTransition(handle, oldNode, newNode, end, TransitionOrigin::PlaybackCompletion, covered);
		return true;
	}

	std::vector<SceneRuntime::AdvanceEdgeInfo> SceneRuntime::AdvanceEdges(std::int32_t a_scene)
	{
		std::vector<AdvanceEdgeInfo> out;
		std::lock_guard l{ _lock };
		const Slot* s = Resolve(a_scene);
		const auto* node = s ? s->definition.get() : nullptr;
		if (!node) {
			return out;
		}
		for (const auto& e : node->edges) {
			// Only explicitly named advance edges can be navigated by ID.
			if (IsNamedAdvanceEdge(e)) {
				out.push_back({ e.id, EdgeDisplayLabel(e), e.to, e.isDefault });
			}
		}
		return out;
	}

	std::int32_t SceneRuntime::EdgeCount(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		const Slot* s = Resolve(a_scene);
		const auto* node = s ? s->definition.get() : nullptr;
		if (!node) {
			return 0;
		}
		std::int32_t count = 0;
		for (const auto& e : node->edges) {
			if (IsNamedAdvanceEdge(e)) {
				++count;
			}
		}
		return count;
	}

	std::string SceneRuntime::EdgeId(std::int32_t a_scene, std::int32_t a_index)
	{
		std::lock_guard l{ _lock };
		const Slot* s = Resolve(a_scene);
		const auto* node = s ? s->definition.get() : nullptr;
		const auto* edge = node ? FindNamedAdvanceEdge(*node, a_index) : nullptr;
		return edge ? edge->id : std::string{};
	}

	std::string SceneRuntime::EdgeLabel(std::int32_t a_scene, std::int32_t a_index)
	{
		std::lock_guard l{ _lock };
		const Slot* s = Resolve(a_scene);
		const auto* node = s ? s->definition.get() : nullptr;
		const auto* edge = node ? FindNamedAdvanceEdge(*node, a_index) : nullptr;
		return edge ? EdgeDisplayLabel(*edge) : std::string{};
	}
}
