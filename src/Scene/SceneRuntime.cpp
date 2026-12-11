#include "API/EngineServices.h"
#include "Scene/SceneRuntime.h"

#include "Animation/GraphManager.h"
#include "Camera/CameraService.h"
#include "Input/InputService.h"
#include "Profiling/Profile.h"
#include "Registry/ContentRegistry.h"
#include "Util/MonotonicClock.h"

#include <algorithm>
#include <chrono>

// Handle table here; see also SceneRuntime_Graph / _Dispatch / _Ledger / _Props.

namespace OSF::Scene
{
	namespace
	{
		constexpr std::size_t kMaxRetiredRosters = 256;

		std::int32_t ReadPlaybackStage(RE::Actor* actor, Animation::PlaybackId playback)
		{
			if (!playback) return -1;  // A reserved handle does not own the actor's current graph yet.
			const auto state = Animation::GraphManager::GetSingleton().GetScenePlayback(actor, playback);
			return state ? state->stage : -1;
		}

		// Bails if the scene ended since the keypress, keeping us off a stale driver Actor*.
		void DispatchInputVerb(Input::Verb a_verb, const Input::Grant& a_grant)
		{
			auto& rt = SceneRuntime::GetSingleton();
			if (!rt.AcceptInput(a_grant, a_verb)) {
				REX::DEBUG("[Scene] input verb {} dropped — scene {:#010x} grant expired", static_cast<int>(a_verb), a_grant.handle);
				return;
			}
			constexpr float kSpeedStep = 0.25f;
			constexpr float kSpeedMin = 0.1f;
			constexpr float kSpeedMax = 5.0f;
			switch (a_verb) {
			case Input::Verb::kAdvance: {
				// Single-stage: advance cancels, undebounced; same locked gate as kEnd.
				if (rt.IsSingleStage(a_grant.handle)) {
					if (!a_grant.locked) {
						rt.Stop(a_grant.handle);
					}
					break;
				}
				// Mashing advance would otherwise skip several stages before the player sees one.
				using clock = std::chrono::steady_clock;
				constexpr auto      kAdvanceCooldown = std::chrono::seconds(3);
				static std::int32_t s_lastAdvanceHandle = 0;  // game-thread only
				static clock::time_point s_lastAdvance{};
				const auto               now = clock::now();
				if (a_grant.handle == s_lastAdvanceHandle && now - s_lastAdvance < kAdvanceCooldown) {
					REX::DEBUG("[Scene] Advance scene {:#010x} debounced (within {}s cooldown)",
						a_grant.handle,
						std::chrono::duration_cast<std::chrono::seconds>(kAdvanceCooldown).count());
					break;
				}
				// Arm only on a real transition.
				if (rt.Advance(a_grant.handle)) {
					s_lastAdvanceHandle = a_grant.handle;
					s_lastAdvance = now;
				}
				break;
			}
			case Input::Verb::kFreecam: {
				using clock = std::chrono::steady_clock;
				constexpr auto           kFreecamCooldown = std::chrono::milliseconds(500);
				static clock::time_point s_lastFreecam{};  // game-thread only
				const auto               now = clock::now();
				if (now - s_lastFreecam < kFreecamCooldown) {
					REX::DEBUG("[Scene] freecam toggle debounced (within {}ms cooldown)",
						std::chrono::duration_cast<std::chrono::milliseconds>(kFreecamCooldown).count());
					break;
				}
				s_lastFreecam = now;
				Camera::CameraService::GetSingleton().ToggleFreeCam();  // kFreecam cap enforced in InputService
				break;
			}
			case Input::Verb::kEnd:
				rt.Stop(a_grant.handle);  // Grant.locked enforced in InputService
				break;
			// Speed down has no upper clamp, so an authored speed above kSpeedMax still slows gradually.
			case Input::Verb::kSpeedUp:
				rt.SetSpeed(a_grant.handle, std::clamp(rt.GetSpeed(a_grant.handle) + kSpeedStep, kSpeedMin, kSpeedMax));
				break;
			case Input::Verb::kSpeedDown:
				rt.SetSpeed(a_grant.handle, std::max(rt.GetSpeed(a_grant.handle) - kSpeedStep, kSpeedMin));
				break;
			case Input::Verb::kSpeedReset:
				rt.SetSpeed(a_grant.handle, 1.0f);
				break;
			case Input::Verb::kPause: {
				rt.TogglePause(a_grant.handle);
				break;
			}
			default:
				if (Input::RequiredCapability(a_verb) == Input::CapabilityBit("align")) rt.AlignmentInput(a_grant.handle, a_verb);
				break;
			}
		}
	}

	SceneRuntime& SceneRuntime::GetSingleton()
	{
		// Process lifetime: retains engine NiPointers (e.g. retiredParticipantRefs) and must not
		// decrement engine refcounts during DLL_PROCESS_DETACH after Starfield tears down world/memory pools.
		static auto* const singleton = new SceneRuntime();
		return *singleton;
	}

	bool SceneRuntime::AcceptInput(const Input::Grant& a_grant, Input::Verb a_verb)
	{
		std::lock_guard l{ _lock };
		const auto* s = Resolve(a_grant.handle);
		return s && (!s->transitioning || (s->preparation && a_verb == Input::Verb::kEnd)) && Input::GrantAllows(a_grant, s->grant, a_verb);
	}

	void SceneRuntime::RegisterWithGraphManager()
	{
		auto& gm = Animation::GraphManager::GetSingleton();
		if (_playbackSinkId != 0) {
			return;
		}
		Animation::GraphManager::PlaybackSink sink;
		sink.autoEnd = [](Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_actors, Animation::PlaybackEndReason a_reason) {
				return SceneRuntime::GetSingleton().OnGraphAutoEnd(a_playbackId, a_actors, a_reason);
			};
		// Handles hold raw Actor* participants; drop them on load teardown.
		sink.setSpeed = [](Animation::PlaybackId a_playbackId, float a_speed) {
			auto& rt = GetSingleton();
			std::int32_t handle = 0;
			{
				std::lock_guard l{ rt._lock };
				if (!rt.FindSlotForPlayback(a_playbackId, &handle)) return false;
			}
			return rt.SetSpeed(handle, a_speed);
		};
		sink.prepareStage = [](Animation::PlaybackId id, std::int32_t stage, bool automatic) { return GetSingleton().OnPlaybackStage(id, stage, automatic); };
		sink.clear = []() { SceneRuntime::GetSingleton().Clear(); };
		sink.timedMarks = [](Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_actors,
			const std::vector<Animation::FiredMark>& a_marks) {
			SceneRuntime::GetSingleton().OnTimedMarks(a_playbackId, a_actors, a_marks);
		};
		_playbackSinkId = gm.RegisterPlaybackSink(std::move(sink));
		Input::InputService::GetSingleton().SetVerbHandler(
			[](Input::Verb a_verb, const Input::Grant& a_grant) { DispatchInputVerb(a_verb, a_grant); });
	}

	SceneRuntime::Slot* SceneRuntime::Resolve(std::int32_t a_handle, bool a_includeEnded)
	{
		if (a_handle == 0) {
			return nullptr;
		}
		const auto slot = static_cast<std::uint16_t>(a_handle & 0xFFFF);
		const auto gen = static_cast<std::uint16_t>((a_handle >> 16) & 0xFFFF);
		if (gen == 0 || slot >= _slots.size() || _slots[slot].generation != gen) {
			return nullptr;
		}
		if (_slots[slot].ended && !a_includeEnded) {
			return nullptr;
		}
		return &_slots[slot];
	}

	SceneRuntime::Slot* SceneRuntime::FindSlotForActor(RE::Actor* a_actor, std::int32_t* a_token)
	{
		if (!a_actor) {
			return nullptr;
		}
		for (std::uint16_t slot = 0; slot < _slots.size(); slot++) {
			Slot& s = _slots[slot];
			if (s.generation == 0 || s.ended) {
				continue;
			}
			if (std::find(s.participants.begin(), s.participants.end(), a_actor) != s.participants.end()) {
				if (a_token) {
					*a_token = MakeToken(s.generation, slot);
				}
				return &s;
			}
		}
		return nullptr;
	}

	SceneRuntime::Slot* SceneRuntime::FindSlotForPlayback(Animation::PlaybackId a_playbackId, std::int32_t* a_token)
	{
		if (a_playbackId == 0) {
			return nullptr;
		}
		for (std::uint16_t slot = 0; slot < _slots.size(); slot++) {
			Slot& s = _slots[slot];
			if (s.generation == 0 || s.ended || s.playbackId != a_playbackId) {
				continue;
			}
			if (a_token) {
				*a_token = MakeToken(s.generation, slot);
			}
			return &s;
		}
		return nullptr;
	}

	bool SceneRuntime::HasPlayer(const std::vector<RE::Actor*>& a_participants)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		return player &&
			std::find(a_participants.begin(), a_participants.end(), static_cast<RE::Actor*>(player)) != a_participants.end();
	}

	bool SceneRuntime::SnapshotSlot(std::int32_t a_handle, SlotView& a_out)
	{
		std::lock_guard l{ _lock };
		Slot* s = Resolve(a_handle);
		if (!s) {
			return false;
		}
		a_out = s->MakeView();
		return true;
	}

	std::int32_t SceneRuntime::MintSlot(std::string_view a_node, const std::vector<RE::Actor*>& a_participants)
	{
		std::lock_guard l{ _lock };

		// Null or duplicate actors would break the one-actor-one-scene invariant.
		for (std::size_t i = 0; i < a_participants.size(); i++) {
			if (!a_participants[i]) {
				REX::ERROR("[Scene] null actor in start '{}'", a_node);
				return 0;
			}
			for (std::size_t j = i + 1; j < a_participants.size(); j++) {
				if (a_participants[i] == a_participants[j]) {
					REX::ERROR("[Scene] actor {:X} passed twice in start '{}'", a_participants[i]->formID, a_node);
					return 0;
				}
			}
		}

		// A busy actor fails the start; aliasing would make actor lookup and auto-end resolution ambiguous.
		for (auto* a : a_participants) {
			std::int32_t busy = 0;
			if (FindSlotForActor(a, &busy)) {
				REX::WARN("[Scene] actor {:X} already in live scene {:#010x} — refusing start '{}' (Stop it first)",
					a->formID, busy, a_node);
				return 0;
			}
		}

		std::uint16_t slot = 0;
		bool reused = false;
		for (; slot < _slots.size(); slot++) {
			// Retired slots aren't reclaimed here: Papyrus dispatch is async. ReleaseSlot expires them FIFO.
			if (_slots[slot].generation == 0) {
				reused = true;
				break;
			}
		}
		if (!reused) {
			if (_slots.size() >= 0xFFFF) {
				// 65k-slot pressure valve; live scenes are never displaced.
				for (slot = 0; slot < _slots.size(); slot++) {
					if (_slots[slot].ended) {
						reused = true;
						REX::WARN("[Scene] handle table exhausted — reclaiming an ended roster tombstone");
						break;
					}
				}
				if (!reused) {
					REX::ERROR("[Scene] handle table full of live scenes");
					return 0;
				}
			} else {
				_slots.emplace_back();
			}
		}

		const std::uint16_t gen = _nextGen++;
		if (_nextGen == 0) {
			_nextGen = 1;  // 0 = empty-slot marker
		}

		Slot& s = _slots[slot];
		s = Slot{};
		s.generation = gen;
		s.node = std::string(a_node);
		s.participants = a_participants;
		for (auto* actor : a_participants) {
			s.baseline.push_back({ actor, { actor->data.location, actor->data.angle.z } });
		}
		return MakeToken(gen, slot);
	}

	void SceneRuntime::ReleaseSlot(std::int32_t a_handle)
	{
		ActorState::Report(ActorState::Get().CloseSession(static_cast<std::uint32_t>(a_handle)), "release session");
		std::lock_guard l{ _lock };
		if (Slot* s = Resolve(a_handle)) {
			// Clear NiPointers on any detached preparation/cover so _covers/_starting cannot
			// pin old-world actors across a reset before the next TickPreparation().
			if (s->cover) {
				s->cover->pins.clear();
				s->cover->anchorRef.reset();
				s->cover->playback.reset();
			}
			if (s->preparation) {
				s->preparation->pins.clear();
				s->preparation->anchorRef.reset();
				s->preparation->playback.reset();
			}
			// Keep only the roster, for async SCENE_END consumers; bounded FIFO.
			const std::uint16_t gen = s->generation;
			auto                                  result = std::move(s->preparationResult), error = std::move(s->preparationError);
			std::vector<RE::Actor*> roster = std::move(s->participants);
			std::vector<RE::NiPointer<RE::Actor>> retained;
			retained.reserve(roster.size());
			for (auto* actor : roster) {
				retained.emplace_back(actor);
			}
			*s = Slot{};
			s->generation = gen;
			s->ended = true;
			s->preparationResult = std::move(result);
			s->preparationError = std::move(error);
			s->participants = std::move(roster);
			s->retiredParticipantRefs = std::move(retained);
			_retiredHandles.push_back(a_handle);

			while (_retiredHandles.size() > kMaxRetiredRosters) {
				const auto expiredHandle = _retiredHandles.front();
				_retiredHandles.pop_front();
				if (Slot* expired = Resolve(expiredHandle, true); expired && expired->ended) {
					*expired = Slot{};
				}
			}
		}
	}
	std::string SceneRuntime::GetNode(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		Slot* s = Resolve(a_scene);
		return s ? s->node : std::string{};
	}

	bool SceneRuntime::SetSpeed(std::int32_t a_scene, float a_speed)
	{
		if (!std::isfinite(a_speed)) return false;
		RE::Actor*            first = nullptr;
		Animation::PlaybackId playbackId = 0;
		SceneSpeed            next{};
		{
			std::lock_guard l{ _lock };
			auto* s = Resolve(a_scene);
			if (!s || s->participants.empty()) return false;
			s->speedRamp.Cancel();
			next = s->speed;
			next.Set(a_speed);
			if (!s->playbackId) {
				s->speed = next;
				return true;
			}
			first = s->participants.front();
			playbackId = s->playbackId;
		}
		if (!Animation::GraphManager::GetSingleton().SetPlaybackSpeed(first, playbackId, next.value)) {
			return false;
		}
		std::lock_guard l{ _lock };
		auto* s = Resolve(a_scene);
		if (!s || s->playbackId != playbackId) return false;
		s->speedRamp.Cancel();
		s->speed = next;
		return true;
	}

	bool SceneRuntime::SetSpeedRamped(std::int32_t a_scene, float a_targetSpeed, float a_durationSec)
	{
		if (!std::isfinite(a_targetSpeed) || a_targetSpeed < 0.0f ||
			!std::isfinite(a_durationSec) || a_durationSec < 0.0f) {
			return false;
		}
		if (a_durationSec == 0.0f) {
			return SetSpeed(a_scene, a_targetSpeed);
		}
		const auto now = Util::FrameTime::Get().ActiveNow();
		bool       snapImmediate = false;
		{
			std::lock_guard l{ _lock };
			auto* s = Resolve(a_scene);
			if (!s || s->participants.empty()) return false;
			SceneSpeedRamp ramp;
			if (!ramp.Start(s->speed.value, a_targetSpeed, now, a_durationSec)) {
				return false;
			}
			if (!ramp.active) {
				snapImmediate = true;
			} else {
				if (ramp.to <= 0.0f && s->speed.value > 0.0f) {
					s->speed.prePause = s->speed.value;
				}
				s->speedRamp = ramp;
				_hasActiveSpeedRamps.store(true, std::memory_order_release);
				return true;
			}
		}
		return snapImmediate ? SetSpeed(a_scene, a_targetSpeed) : false;
	}

	void SceneRuntime::TickSpeedRamps()
	{
		if (!_hasActiveSpeedRamps.load(std::memory_order_acquire)) {
			return;
		}
		OSF_PROFILE_SCOPE("Scene.TickSpeedRamps");
		const auto now = Util::FrameTime::Get().ActiveNow();
		struct PendingUpdate
		{
			RE::Actor*            actor;
			Animation::PlaybackId playbackId;
			float                 speed;
		};
		std::vector<PendingUpdate> updates;
		{
			std::lock_guard l{ _lock };
			bool anyActive = false;
			for (auto& s : _slots) {
				if (s.generation == 0 || s.ended || !s.speedRamp.active) {
					continue;
				}
				const auto step = s.speedRamp.Advance(now);
				s.speed.value = std::clamp(step.speed, 0.0f, 100.0f);
				if (s.playbackId && !s.participants.empty()) {
					updates.push_back({ s.participants.front(), s.playbackId, s.speed.value });
				}
				if (s.speedRamp.active) {
					anyActive = true;
				}
			}
			_hasActiveSpeedRamps.store(anyActive, std::memory_order_release);
		}
		auto& gm = Animation::GraphManager::GetSingleton();
		for (const auto& u : updates) {
			gm.SetPlaybackSpeed(u.actor, u.playbackId, u.speed);
		}
	}

	float SceneRuntime::GetSpeed(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		const auto* s = Resolve(a_scene);
		return s ? s->speed.value : -1.0f;
	}

	bool SceneRuntime::TogglePause(std::int32_t a_scene)
	{
		float next;
		{
			std::lock_guard l{ _lock };
			const auto* s = Resolve(a_scene);
			if (!s) return false;
			next = s->speed.ToggleValue();
		}
		return SetSpeed(a_scene, next);
	}

	bool SceneRuntime::SetAutoAdvance(std::int32_t a_scene, bool a_enabled)
	{
		SlotView view;
		{
			std::lock_guard l{ _lock };
			auto* s = Resolve(a_scene);
			if (!s || s->ending) return false;
			if (!s->playbackId || s->transitioning) {
				s->autoAdvance = a_enabled;
				if (s->preparation) {
					s->preparation->autoAdvanceOverride.reset();
				}
				return true;
			}
			view = s->MakeView();
		}
		if (view.participants.empty()) return false;

		if (!Animation::GraphManager::GetSingleton().SetSceneAutoAdvance(
			view.participants.front(), a_enabled, view.playbackId)) return false;
		std::lock_guard l{ _lock };
		auto* s = Resolve(a_scene);
		if (!s || s->ending || s->playbackId != view.playbackId) return false;
		s->autoAdvance = a_enabled;
		return true;
	}

	bool SceneRuntime::GetAutoAdvance(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		const auto* s = Resolve(a_scene);
		return !s || s->autoAdvance;
	}

	void SceneRuntime::SetSingleStage(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		if (Slot* s = Resolve(a_scene)) {
			s->singleStage = true;
			REX::DEBUG("[Scene] scene {:#010x} pinned single-stage — leaving the playback segment or node '{}' ends it", a_scene, s->node);
		}
	}

	bool SceneRuntime::IsSingleStage(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		Slot* s = Resolve(a_scene);
		return s && s->singleStage;
	}

	std::vector<RE::Actor*> SceneRuntime::GetParticipants(std::int32_t a_scene)
	{
		std::lock_guard l{ _lock };
		Slot* s = Resolve(a_scene, true);
		return s ? s->participants : std::vector<RE::Actor*>{};
	}

	std::optional<std::size_t> SceneRuntime::FindRoleIndex(const Registry::NodeDef* a_def, std::string_view a_role) noexcept
	{
		if (a_role.empty()) {
			return 0;
		}
		if (!a_def) {
			return std::nullopt;
		}
		for (std::size_t i = 0; i < a_def->roles.size(); ++i) {
			if (Util::IEquals(a_def->roles[i].name, a_role)) {
				return i;
			}
		}
		return std::nullopt;
	}

	bool SceneRuntime::IsNamedAdvanceEdge(const Registry::SceneEdge& a_edge) noexcept
	{
		return a_edge.when == Registry::EdgeWhen::kAdvance && !a_edge.id.empty();
	}

	std::string SceneRuntime::EdgeDisplayLabel(const Registry::SceneEdge& a_edge)
	{
		return a_edge.labelKey.empty() ? a_edge.label : a_edge.labelKey;
	}

	const Registry::SceneEdge* SceneRuntime::FindNamedAdvanceEdge(const Registry::NodeDef& a_node, std::int32_t a_index) noexcept
	{
		if (a_index < 0) {
			return nullptr;
		}
		std::int32_t idx = 0;
		for (const auto& e : a_node.edges) {
			if (IsNamedAdvanceEdge(e)) {
				if (idx++ == a_index) {
					return &e;
				}
			}
		}
		return nullptr;
	}

	std::int32_t SceneRuntime::FindLegacyStageIndex(const Registry::NodeDef* a_def, std::string_view a_node) noexcept
	{
		if (!a_def || a_def->legacyScene.empty() || !a_def->legacyStages) {
			return -1;
		}
		const auto& stages = *a_def->legacyStages;
		for (std::size_t i = 0; i < stages.size(); ++i) {
			if (Util::IEquals(stages[i], a_node)) {
				return static_cast<std::int32_t>(i);
			}
		}
		return -1;
	}

	std::string SceneRuntime::LegacyEventNode(std::int32_t handle, std::string_view node)
	{
		Registry::NodeRef slotDef;
		{
			std::lock_guard l{ _lock };
			const auto*     slot = Resolve(handle, true);
			if (!slot || !slot->definition || slot->definition->legacyScene.empty())
				return std::string(node);
			slotDef = slot->definition;
		}
		const auto def = Registry::ContentRegistry::GetSingleton().Find(node, slotDef);
		return def && def->legacyScene == slotDef->legacyScene ? def->legacyNode : std::string(node);
	}

	std::int32_t SceneRuntime::GetStage(std::int32_t a_scene)
	{
		RE::Actor* first = nullptr;
		Animation::PlaybackId playback = 0;
		{
			std::lock_guard l{ _lock };
			const Slot*     s = Resolve(a_scene);
			if (!s) {
				return -1;
			}
			if (s->definition && !s->definition->legacyScene.empty() && s->definition->legacyStages) {
				return FindLegacyStageIndex(s->definition.get(), s->node);
			}
			first = s->participants.empty() ? nullptr : s->participants.front();
			playback = s->playbackId;
		}
		return ReadPlaybackStage(first, playback);
	}

	bool SceneRuntime::ReadControlState(std::int32_t a_scene, ControlStateSnapshot& a_out)
	{
		RE::Actor* first = nullptr;
		Animation::PlaybackId playback = 0;
		bool       isLegacy = false;
		{
			std::lock_guard l{ _lock };
			const Slot* s = Resolve(a_scene);
			if (!s || s->node.empty()) {
				return false;
			}
			a_out.node = s->node;
			a_out.automatic = s->autoAdvance;
			a_out.speed = s->speed.value;
			a_out.edges.clear();
			const auto* node = s->definition.get();
			if (node) {
				for (const auto& e : node->edges) {
					if (IsNamedAdvanceEdge(e)) {
						a_out.edges.push_back({ e.id, EdgeDisplayLabel(e), e.to, e.isDefault });
					}
				}
				if (!node->legacyScene.empty() && node->legacyStages) {
					isLegacy = true;
					a_out.stage = FindLegacyStageIndex(node, a_out.node);
				}
			}
			first = s->participants.empty() ? nullptr : s->participants.front();
			playback = s->playbackId;
		}
		if (!isLegacy) {
			a_out.stage = ReadPlaybackStage(first, playback);
		}
		return true;
	}

	bool SceneRuntime::ReadPlaybackTime(std::int32_t a_scene, PlaybackTimeSnapshot& a_out)
	{
		RE::Actor*            first = nullptr;
		Animation::PlaybackId playback = 0;
		{
			std::lock_guard l{ _lock };
			const Slot* s = Resolve(a_scene);
			if (!s || !s->playbackId || s->participants.empty()) {
				return false;
			}
			first = s->participants.front();
			playback = s->playbackId;
		}
		const auto state = Animation::GraphManager::GetSingleton().GetScenePlayback(first, playback);
		if (!state) {
			return false;
		}
		a_out.stage = state->stage;
		a_out.time = state->time;
		a_out.duration = state->duration;
		a_out.speed = state->speed;
		a_out.loopIndex = state->loopIndex;
		return true;
	}

	bool SceneRuntime::SetStage(std::int32_t a_scene, std::int32_t a_stage)
	{
		SlotView view;
		if (!SnapshotSlot(a_scene, view)) {
			return false;
		}
		if (view.definition && !view.definition->legacyScene.empty() && view.definition->legacyStages) {
			const auto& stages = *view.definition->legacyStages;
			if (a_stage < 0 || static_cast<std::size_t>(a_stage) >= stages.size())
				return false;
			ReplaceOptions options;
			options.legacyPublication = true;
			return AdmitTransition(a_scene, stages[a_stage], {}, options, TransitionOrigin::Caller);
		}
		RE::Actor* first = view.participants.empty() ? nullptr : view.participants.front();
		return view.playbackId && Animation::GraphManager::GetSingleton().SetSceneStage(first, a_stage, view.playbackId);
	}

	std::int32_t SceneRuntime::GetSceneForActor(RE::Actor* a_actor)
	{
		std::lock_guard l{ _lock };
		std::int32_t token = 0;
		return FindSlotForActor(a_actor, &token) ? token : 0;
	}

	std::vector<SceneRuntime::ActiveScene> SceneRuntime::ListScenes()
	{
		std::lock_guard l{ _lock };
		std::vector<ActiveScene> out;
		for (std::uint16_t slot = 0; slot < _slots.size(); slot++) {
			const Slot& s = _slots[slot];
			if (s.generation == 0 || s.ended) {
				continue;
			}
			out.push_back(ActiveScene{ MakeToken(s.generation, slot), s.node, s.participants, s.playbackId });
		}
		return out;
	}

	void SceneRuntime::NotifySceneObserver()
	{
		API::EngineServices::ScenesChanged();
	}

	void SceneRuntime::Clear()
	{
		ResetPreparation();
		ActorState::Get().Reset(); // no old-world inventory operations
		std::vector<ActiveProp> props;
		{
			std::lock_guard l{ _lock };
			for (auto& slot : _slots) {
				for (auto& prop : slot.props) {
					props.push_back(std::move(prop));
				}
			}
			_slots.clear();
			_retiredHandles.clear();
			_hasActiveSpeedRamps.store(false, std::memory_order_relaxed);
		}
		// Load teardown suppresses SCENE_END, so destroy props here while actor roots are valid.
		for (auto& prop : props) {
			std::string error;
			if (!Props::PropService::GetSingleton().Destroy(
					prop.instance, &error)) {
				REX::ERROR("[Scene] load prop cleanup '{}' failed: {}", prop.id, error);
			}
		}
		// _nextGen stays monotonic so pre-load handles read as dead. GraphManager::StopAll already
		// released the player input lock.
	}
}
