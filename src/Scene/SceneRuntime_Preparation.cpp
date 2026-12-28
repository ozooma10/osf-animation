#include "Equipment/GearRegistry.h"
#include "Animation/GraphManager.h"
#include "Animation/GraphManagerClipLoad.h"
#include "Profiling/Profile.h"
#include "Equipment/EquipmentService.h"
#include "Scene/SceneEventRelay.h"
#include "Scene/AlignmentStore.h"
#include "Scene/SceneRuntime.h"
#include "Util/FormRef.h"
#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/Actor3D.h"
#include "Util/StringUtil.h"
#include "UI/FadeService.h"

namespace OSF::Scene
{
	using namespace Preparation;
	namespace
	{
		// Longest a start or transition waits for the clip worker before decoding inline instead.
		constexpr std::uint64_t kClipWarmBudgetMs = 2000;

		// Starts decoding the destination's uncached clips off the frame drain. Without a caller plan
		// the node plan built here is kept in `nodePlan`, so PreparePlayback reuses it and finds the
		// clips in the import caches.
		std::shared_ptr<const std::atomic<bool>> WarmDestinationClips(const std::optional<Animation::PlaybackPlan>& adHoc,
			std::optional<Animation::PlaybackPlan>& nodePlan, const Registry::NodeRef& target, std::size_t actors)
		{
			if (!adHoc && target.get() && !target->stages.empty())
				nodePlan = Registry::ContentRegistry::GetSingleton().BuildNodePlan(target, actors);
			const auto& plan = adHoc ? adHoc : nodePlan;
			if (!plan)
				return {};
			std::vector<Animation::AnimationClipSpec> clips;
			for (const auto& stage : plan->stages)
				for (std::size_t i = 0; i < stage.files.size(); ++i)
					clips.push_back({
						stage.files[i],
						i < stage.animIds.size() ? stage.animIds[i] : std::string{},
						i < plan->skeletonTargets.size() ? plan->skeletonTargets[i] : Animation::SkeletonTarget::kThirdPerson
					});
			return Animation::GraphManagerClipLoad::Warm(clips);
		}

		// The one readiness rule shared by the ready poll and the final pre-commit check.
		enum class CastState { Ready, Unloaded, Unreconciled };
		Animation::SkeletonTarget SkeletonTargetFor(
			const std::optional<Animation::PlaybackPlan>& plan,
			const Registry::NodeRef& target, std::size_t index)
		{
			if (plan && index < plan->skeletonTargets.size())
				return plan->skeletonTargets[index];
			if (target && index < target->roles.size())
				return target->roles[index].skeleton;
			return Animation::SkeletonTarget::kThirdPerson;
		}

		CastState CheckCast(const std::vector<RE::Actor*>& cast,
			const std::optional<Animation::PlaybackPlan>& plan,
			const Registry::NodeRef& target)
		{
			auto* player = static_cast<RE::Actor*>(RE::PlayerCharacter::GetSingleton());
			for (std::size_t i = 0; i < cast.size(); ++i) {
				auto* actor = cast[i];
				const auto skeleton = SkeletonTargetFor(plan, target, i);
				if (!Animation::SkeletonTargetAcceptsActor(skeleton, player && actor == player))
					return CastState::Unreconciled;
				if (!Util::ResolveActor3D(actor, skeleton))
					return CastState::Unloaded;
				if (ActorState::Get().Reconcile(actor->GetFormID()) != ActorState::Status::Ok)
					return CastState::Unreconciled;
			}
			return CastState::Ready;
		}

		constexpr const char* OutcomeName(Outcome outcome)
		{
			constexpr const char* names[] = { "committed", "vetoed", "failed", "cancelled", "timed-out", "owner-withdrawn", "world-reset" };
			const auto index = static_cast<std::size_t>(outcome);
			return index < std::size(names) ? names[index] : "unknown";
		}
	}
	Token SceneRuntime::RegisterPreparer(Provider provider) { return Util::NativeMainThreadQueue::IsDraining() ? _preparers.Register(std::move(provider)) : 0; }
	bool  SceneRuntime::UnregisterPreparer(Token provider)
	{
		if (!Util::NativeMainThreadQueue::IsDraining() || !_preparers.Unregister(provider))
			return false;
		std::vector<std::int32_t> scenes;
		{
			std::lock_guard l{ _lock };
			for (std::uint16_t i = 0; i < _slots.size(); ++i)
				if (_slots[i].generation && !_slots[i].ended && (std::ranges::contains(_slots[i].preparedProviders, provider) ||
					(_slots[i].preparation && std::ranges::contains(_slots[i].preparation->providers, provider))))
					scenes.push_back(MakeToken(_slots[i].generation, i));
		}
		for (auto scene : scenes) Stop(scene);
		return true;
	}
	bool SceneRuntime::PlanEquipment(Token attempt, Token provider, const API::ActorEquipmentRequest& request)
	{
		if (!Util::NativeMainThreadQueue::IsDraining() || _preparers.CurrentProvider(attempt, Phase::Plan) != provider)
			return false;
		const auto it = _preparations.find(attempt);
		if (it == _preparations.end() || std::find(it->second->context.actors.begin(), it->second->context.actors.end(), request.actor->GetFormID()) == it->second->context.actors.end())
			return false;
		return it->second->equipment[provider].Add(request);
	}
	std::span<const API::PreparedEquipmentResult> SceneRuntime::EquipmentResults(Token attempt, Token provider)
	{
		const auto it = _preparations.find(attempt);
		if (it == _preparations.end()) return {};
		const auto& plans = it->second->equipment;
		const auto own = plans.find(provider);
		return own == plans.end() ? std::span<const API::PreparedEquipmentResult>{} : own->second.results;
	}
	bool SceneRuntime::PreparationFailure(Token attempt, Token provider, std::string_view reason)
	{
		if (!Util::NativeMainThreadQueue::IsDraining() || _preparers.CurrentProvider(attempt) != provider || reason.size() > 1024)
			return false;
		const auto it = _preparations.find(attempt);
		if (it == _preparations.end())
			return false;
		it->second->failureReason = reason;
		return true;
	}
	bool SceneRuntime::ReadPreparationState(std::int32_t scene, bool& pending, std::uint64_t& cover, std::string* reason)
	{
		std::lock_guard guard{_lock};
		const auto* slot = Resolve(scene, true);
		if (!slot) return false;
		if (reason) *reason = slot->preparationError;
		pending = static_cast<bool>(slot->preparation || slot->cover);
		cover = slot->cover ? slot->cover->coverToken : 0;
		return true;
	}
	std::string SceneRuntime::ReadPreparation(std::int32_t scene)
	{
		std::lock_guard l{ _lock };
		const auto*     s = Resolve(scene, true);
		if (!s)
			return {};
		nlohmann::json result = { { "scene", scene }, { "status", s->preparationResult }, { "reason", s->preparationError }, { "pending", static_cast<bool>(s->preparation) }, { "playing", !s->ended && s->playbackId != 0 } };
		if (s->preparation)
			result["attempt"] = s->preparation->context.attempt;
		result["pending"] = static_cast<bool>(s->preparation || s->cover);
		result["cover"] = s->cover ? nlohmann::json{{"phase",s->cover->coverState.Name()},
			{"token",s->cover->coverToken},{"startedMs",s->cover->coverState.started}} : nlohmann::json(nullptr);
		return result.dump();
	}
	bool SceneRuntime::PreparedEquipmentAction(Registry::ActionKind kind)
	{
		using K = Registry::ActionKind;
		return kind == K::kEquipmentEquip || kind == K::kEquipmentUnequip || kind == K::kEquipmentHide || kind == K::kEquipmentRestore;
	}
	bool SceneRuntime::PreparationValid(const std::shared_ptr<PreparedTransition>& p)
	{
		std::lock_guard l{ _lock };
		const auto*     slot = Resolve(p->context.scene);
		// A save window suspends an attempt (see SetEquipmentSaveWindow); it does not invalidate it.
		return !p->cancelled && !p->reset && slot && slot->preparation == p && slot->playbackId == (p->committed ? p->published : p->old.playbackId);
	}
	bool SceneRuntime::QueuePreparation(const std::shared_ptr<PreparedTransition>& p)
	{
		p->context.covered = p->covered;
		for (auto* actor : p->cast) {
			if (!actor)
				return false;
			p->pins.emplace_back(actor);
			p->context.actors.push_back(actor->GetFormID());
		}
		std::uint64_t acquiredCoverToken = 0;
		if (p->covered && p->failureReason.empty()) {
			acquiredCoverToken = UI::FadeService::GetSingleton().BeginTransition();
		}
		bool queued = false;
		bool flushPendingStop = false;
		{
			std::lock_guard l{ _lock };
			auto*           s = Resolve(p->context.scene);
			if (s && !s->ending && !s->pendingStop.pending && !s->preparation && !s->cover &&
				s->playbackId == p->old.playbackId && s->node == p->old.node) {
				if (p->covered && p->failureReason.empty()) {
					if (!acquiredCoverToken) {
						p->failureReason = "transition-cover-unavailable";
					} else {
						p->coverToken = acquiredCoverToken;
						acquiredCoverToken = 0;
						p->coverState.started = PreparationNow();
						s->cover = p;
					}
				}
				s->transitioning = true;
				s->preparation = p;
				s->preparationResult = "pending";
				s->preparationError.clear();
				queued = true;
			} else if (s && s->pendingStop.pending && !s->ending && !s->preparation && !s->cover &&
				s->playbackId == p->old.playbackId && s->node == p->old.node) {
				s->transitioning = false;
				flushPendingStop = true;
			}
		}
		if (!queued) {
			if (acquiredCoverToken) {
				UI::FadeService::GetSingleton().EndTransition(acquiredCoverToken);
			}
			if (flushPendingStop) {
				FlushPendingStop(p->context.scene);
			}
			return false;
		}
		// Even an unavailable cover finishes through the shared refusal policy: untouched
		// manual sources resume, consumed automatic boundaries terminate without stranding.
		if (!p->failureReason.empty()) {
			Util::NativeMainThreadQueue::Post([this, p] { FinishPreparation(p, Outcome::Failed, false); });
		} else {
			// The next frame's TickPreparation takes it from here.
			Util::NativeMainThreadQueue::Post([this, p] {
				_starting.push_back(p);
				if (p->covered) _covers.push_back(p);
			});
		}
		return true;
	}
	void SceneRuntime::TickPreparation()
	{
		if (_starting.empty() && _covers.empty() && !_preparers.PendingCount())
			return;
		OSF_PROFILE_SCOPE("Prep.Tick");
		// Each step may finish or reset other transitions, so walk copies.
		for (const auto& p : std::exchange(_starting, {}))
			if (StartPreparation(p)) _starting.push_back(p);
		if (!_preparationSaving)
			_preparers.Tick();
		for (const auto& p : std::vector{ _covers })
			if (!PollCover(p)) std::erase(_covers, p);
	}
	bool SceneRuntime::StartPreparation(const std::shared_ptr<PreparedTransition>& p)
	{
		OSF_PROFILE_SCOPE("Prep.Start");
		if (!PreparationValid(p)) {
			const auto outcome = p->reset ? Outcome::WorldReset : p->timedOut ? Outcome::TimedOut :
				p->interrupted ? Outcome::Failed : Outcome::Cancelled;
			FinishPreparation(p, outcome, false);
			return false;
		}
		// Hold the source before anything below waits. The slot is transitioning, so a source that
		// kept advancing would drop its timed marks and could complete with nobody to follow it.
		auto& gm = Animation::GraphManager::GetSingleton();
		if (!p->sourceHeld) {
			p->sourceHeld = true;
			if (p->old.playbackId && !gm.HoldForPreparation(p->old.participants.front(), p->old.playbackId, true)) {
				p->interrupted = true;
				p->cancelled = true;
				FinishPreparation(p, Outcome::Failed, false);
				return false;
			}
		}
		// Equipment is suspended for the save; admission waits for the window to close.
		if (_preparationSaving)
			return true;
		const auto now = PreparationNow();
		// Cold clips decode on the worker while the held source keeps its pose and any cover closes,
		// so preflight builds the session from the import caches instead of stalling this frame.
		// Past the budget the attempt proceeds and decodes whatever is still cold inline.
		if (!p->clipsRequested) {
			p->clipsRequested = true;
			if (p->context.kind != Kind::Stage && p->context.kind != Kind::Refresh)
				p->clipsWarm = WarmDestinationClips(p->plan, p->nodePlan, p->target, p->cast.size());
			p->clipsWarmUntil = now + kClipWarmBudgetMs;
		}
		const bool closing = p->covered && !p->coverState.PreparationReady(now);
		const bool decoding = p->clipsWarm && !p->clipsWarm->load(std::memory_order_acquire) && now < p->clipsWarmUntil;
		if (closing || decoding)
			return true;
		p->clipsWarm.reset();
		Hooks hooks;
		hooks.valid = [this, p] { return PreparationValid(p); };
		hooks.invalidReason = [p] {
			return p->reset ? Outcome::WorldReset : p->timedOut ? Outcome::TimedOut :
				p->interrupted ? Outcome::Failed : Outcome::Cancelled;
		};
		hooks.preflight = [this, p] { return BuildPreparationPlan(p); };
		hooks.apply = [this, p] {
			// Exit effects precede entry equipment. A callback can cancel/reset before any target mutation.
			if (p->context.kind != Kind::Start && p->context.kind != Kind::Stage && p->context.kind != Kind::Refresh) {
				p->exitFired = true;
				Fire(p->context.scene, Event::kNodeExit, p->old.node, "exit");
				if (!PreparationValid(p))
					return false;
			}
			std::vector<ActorState::Status> outcomes;
			const auto result = ActorState::Get().ApplyPlan(p->changes, &outcomes);
			if (result == ActorState::Status::Ok)
				for (auto& [provider, plan] : p->equipment) plan.Applied(outcomes);
			if (result != ActorState::Status::Ok && p->failureReason.empty())
				p->failureReason = "equipment application failed (status " + std::to_string(static_cast<unsigned>(result)) + ")";
			if (result != ActorState::Status::Ok)
				return false;
			if (p->covered) {
				Fire(p->context.scene, Event::kCoverBlack, p->context.toNode, "black", p->old.node);
				if (!PreparationValid(p))
					return false;
			}
			return true;
		};
		hooks.ready = [p] {
			switch (CheckCast(p->cast, p->plan, p->target)) {
			case CastState::Unloaded: return Decision::Pending;
			case CastState::Unreconciled: return Decision::Veto;
			default: return Decision::Approve;
			}
		};
		hooks.beforeCommit = [p] {
			p->validatedRevisions.clear();
			for (auto id : p->context.actors) p->validatedRevisions.emplace(id, ActorState::Get().ReadRevision(id));
			switch (CheckCast(p->cast, p->plan, p->target)) {
			case CastState::Unloaded: p->failureReason = "actor-unloaded-before-commit"; return false;
			case CastState::Unreconciled: p->failureReason = "equipment-reconcile-before-commit-failed"; return false;
			default: return true;
			}
		};
        hooks.checkCommit = [p] {
            for (const auto& [id, revision] : p->validatedRevisions)
                if (ActorState::Get().ReadRevision(id) != revision) { p->failureReason="actor-state-changed-after-validate"; return false; }
            return p->validatedRevisions.size() == p->cast.size();
        };
		hooks.commit = [this, p] { return CommitPreparation(p); };
		hooks.finish = [this, p](Outcome outcome, bool applied) { FinishPreparation(p, outcome, applied); };
		const auto id = _preparers.Begin(p->context, std::move(hooks));
		if (!id) {
			FinishPreparation(p, Outcome::Failed, false);
			return false;
		}
		p->context.attempt = id;
		_preparations.emplace(id, p);
		return false;
	}
	bool SceneRuntime::BuildPreparationPlan(const std::shared_ptr<PreparedTransition>& p)
	{
		OSF_PROFILE_SCOPE("Prep.BuildPlan");
		if (!PreparationValid(p))
			return false;
		auto&      state = ActorState::Get();
		auto&      backend = Equipment::EquipmentService::GetSingleton();
		const auto scope = EquipmentScope(p->context.scene);
		if (!scope)
			return false;
		{
			std::lock_guard l{ _lock };
			auto*           slot = Resolve(p->context.scene);
			if (!slot)
				return false;
			// Lanes are local to this scene. Release the old destination before reusing them.
			for (std::size_t i = 0; i < slot->preparedProviders.size(); ++i)
				p->changes.push_back({scope, {0, 0, ActorState::Operation::Equip, static_cast<std::uint32_t>(ActorState::FirstProvider + i)}, true});
			p->providers = _preparers.Providers(p->context.attempt);
		}
		// Settle the new destination's authored and provider claims before optional legacy gear.
		if (p->context.kind == Kind::Transition && p->old.definition && !p->old.definition->legacyScene.empty())
			p->changes.push_back({scope, {0, 0, ActorState::Operation::Equip, ActorState::LegacyGear}, true});
		const auto addEquip = [&](RE::Actor* actor, RE::TESBoundObject* object, bool optional = false) {
			if (!actor || !object)
				return false;
			p->changes.push_back({ scope, { actor->GetFormID(), object->GetFormID(), ActorState::Operation::Equip, ActorState::Authored, true }, false, true, optional });
			return true;
		};
		const auto hide = [&](RE::Actor* actor, std::vector<ActorState::Store::Change>& changes) {
			const auto inventory = backend.Read(actor->GetFormID());
			if (!inventory)
				return false;
			const auto hidden = state.Hidden(actor->GetFormID());
			for (const auto& item : *inventory) {
				if (item.skin || !item.count || (!item.worn && std::find(hidden.begin(), hidden.end(), item.object) == hidden.end()))
					continue;
				if (!(item.armor || item.weapon))
					continue;
				changes.push_back({ scope, { actor->GetFormID(), item.object, ActorState::Operation::HideOptional, ActorState::Apparel, false }, false, false, true });
			}
			return true;
		};
		const auto actions = [&](const Registry::NodeRef& def, const std::vector<RE::Actor*>& cast, Registry::ActionPos position) {
			const auto* node = def.get();
			if (!node)
				return true;
			for (const auto& action : node->actions) {
				if (action.pos != position || !PreparedEquipmentAction(action.kind))
					continue;
				const auto roleIndex = FindRoleIndex(node, action.role);
				RE::Actor* actor = (roleIndex && *roleIndex < cast.size()) ? cast[*roleIndex] : nullptr;
				using K = Registry::ActionKind;
				if (action.kind == K::kEquipmentEquip) {
					if (!addEquip(actor, Util::ResolveBoundObject(action.item)))
						return false;
				} else if (action.kind == K::kEquipmentHide) {
					if (!actor || !hide(actor, p->changes))
						return false;
				} else {
					const auto group = action.kind == K::kEquipmentRestore ? ActorState::Apparel : ActorState::Authored;
					p->changes.push_back({ scope, { 0, 0, ActorState::Operation::Equip, group }, true, false, false });
				}
			}
			return true;
		};
		if (p->context.kind != Kind::Start && p->context.kind != Kind::Stage && p->context.kind != Kind::Refresh &&
			!actions(p->old.definition, p->old.participants, Registry::ActionPos::kExit))
			return false;
		// Required consumer claims precede optional gear and hides. Prior claims are released
		// only by explicit exit actions or by the same provider's destination replacement.
		const auto addRequests = [&](int lane) {
			for (std::size_t i = 0; i < p->providers.size(); ++i) {
				for (auto& entry : p->equipment[p->providers[i]].requests) {
					const auto& r = entry.request;
					const bool optional = (r.flags & API::ActorEquipmentOptional) != 0;
					const auto operation = static_cast<ActorState::Operation>(r.operation);
					if ((optional ? 1 : operation == ActorState::Operation::HideOptional ? 2 : 0) != lane) continue;
					entry.changeIndex = p->changes.size();
					p->changes.push_back({scope, {r.actor->GetFormID(), r.object->GetFormID(), operation,
						static_cast<std::uint32_t>(ActorState::FirstProvider + i), (r.flags & API::ActorEquipmentAllowAdd) != 0}, false, false, optional});
				}
			}
		};
		addRequests(0);
		if (p->defaults && p->target) {
			for (std::size_t i = 0; i < p->cast.size() && i < p->target->roles.size(); ++i) {
				const auto& roleEquip = p->target->roles[i].equip;
				const auto& refs = roleEquip.ForGender(Matchmaking::ActorGenderTag(p->cast[i]));
				if (refs.empty())
					continue;
				auto* object = Registry::RoleEquip::ResolveFirst(refs, Util::ResolveBoundObject);
				if (!object) {
					std::string tried;
					for (std::size_t r = 0; r < refs.size(); ++r) {
						if (r > 0) tried += ", ";
						tried += refs[r];
					}
					// Published 1.4 and explicit optional equips skip when no candidate resolves.
					if (roleEquip.optional || !p->target->legacyScene.empty()) {
						REX::WARN("[Scene] scene {:#010x} role '{}' equip '{}' did not resolve to a loaded bound object; skipped",
							p->context.scene, p->target->roles[i].name, tried);
						continue;
					}
					p->failureReason = "role '" + p->target->roles[i].name + "' equip '" + tried + "' did not resolve to a loaded bound object";
					REX::WARN("[Scene] scene {:#010x} {}", p->context.scene, p->failureReason);
					return false;
				}
				if (!addEquip(p->cast[i], object, roleEquip.optional)) return false;
			}
		}
		std::vector<ActorState::Store::Change> apparel;
		// A published scene stripped its participants once on admission. Keep these claims
		// in the scene's apparel scope across local stage jumps and release them on teardown.
		if (p->context.kind == Kind::Start && p->target && p->target->ShouldStripLegacyApparel(p->overrides.legacyStripMode)) {
			for (auto* actor : p->cast)
				if (!hide(actor, apparel)) return false;
		}
		const auto beforeEntry = p->changes.size();
		if (p->context.kind != Kind::Stage && p->context.kind != Kind::Refresh && !actions(p->target, p->cast, Registry::ActionPos::kEnter))
			return false;
		std::vector<ActorState::Store::Change> gear;
		if (p->defaults && p->target && !p->target->legacyScene.empty()) {
			for (auto* actor : p->cast) {
				const auto actorId = actor->GetFormID();
				std::vector<std::string> taken;
				for (const auto& change : p->changes) {
					const auto& request = change.request;
					if (request.actor != actorId || (request.operation != ActorState::Operation::Equip &&
						request.operation != ActorState::Operation::Preserve)) continue;
					auto slot = Equipment::Gear::SlotOfForm(request.object);
					if (!slot.empty()) taken.push_back(std::move(slot));
				}
				const auto picks = Equipment::Gear::SelectForActor(actor, taken);
				// Already-worn gear was strip-exempt in 1.4. A pending hide would take it
				// off when a later destination releases the gear claim.
				std::erase_if(apparel, [&](const auto& change) {
					return change.request.actor == actorId && std::ranges::find(picks, change.request.object) != picks.end();
				});
				for (auto item : picks)
					gear.push_back({scope, {actorId, item, ActorState::Operation::Equip, ActorState::LegacyGear, false},
						false, false, true});
			}
		}
		p->changes.insert(p->changes.begin() + beforeEntry, apparel.begin(), apparel.end());
		addRequests(1);
		p->changes.insert(p->changes.end(), gear.begin(), gear.end());
		addRequests(2);
		const auto result = state.PreviewPlan(p->changes);
		if (result != ActorState::Status::Ok && p->failureReason.empty())
			p->failureReason = "equipment preflight refused (status " + std::to_string(static_cast<unsigned>(result)) + ")";
		if (result != ActorState::Status::Ok) return false;
		if (!PreparePlayback(p)) {
			if (p->failureReason.empty()) p->failureReason = "playback-resource-preparation-failed";
			return false;
		}
		return true;
	}
	bool SceneRuntime::CommitPreparation(const std::shared_ptr<PreparedTransition>& p)
	{
		OSF_PROFILE_SCOPE("Prep.Commit");
		if (!PreparationValid(p))
			return false;
		if (p->covered && (p->coverState.Expired(PreparationNow()) || !UI::FadeService::GetSingleton().OwnsTransition(p->coverToken))) {
			p->failureReason = "transition-cover-expired";
			return false;
		}
		const auto handle = p->context.scene;
		bool       committedAutoAdvance = true;
		if (p->context.kind == Kind::Refresh) {
			{
				std::lock_guard l{ _lock };
				const auto*     s = Resolve(handle);
				if (!s || s->preparation != p || s->playbackId != p->old.playbackId)
					return false;
				committedAutoAdvance = s->autoAdvance;
			}
			p->published = p->old.playbackId;
		} else if (p->context.kind == Kind::Stage) {
			if (!Animation::GraphManager::GetSingleton().CommitSceneStage(p->cast, p->context.toStage, p->old.playbackId))
				return false;
			p->published = p->old.playbackId;
			{
				std::lock_guard l{ _lock };
				const auto*     s = Resolve(handle);
				if (!s || s->preparation != p)
					return false;
				committedAutoAdvance = s->autoAdvance;
			}
		} else {
			float speed = 1.0f;
			std::optional<std::vector<Alignment::Delta>> alignment;
			const bool hasRoles = p->target && p->target->roles.size() == p->cast.size();
			const bool resetAlignment = p->context.kind == Kind::Transition &&
				!p->target.SamePublication(p->old.definition);
			{
				std::lock_guard l{ _lock };
				const auto*     s = Resolve(handle);
				if (!s || s->preparation != p)
					return false;
				speed = s->speed.value;
				if (hasRoles && !resetAlignment) {
					const auto it = s->align.nodes.find(p->context.toNode);
					if (it != s->align.nodes.end()) alignment = it->second;
				}
			}
			if (hasRoles && !alignment) {
				std::vector<std::string> roles;
				roles.reserve(p->target->roles.size());
				for (const auto& role : p->target->roles) roles.push_back(role.name);
				alignment = Alignment::Read(p->context.toNode, roles);
			}
			if (!Animation::GraphManager::GetSingleton().PlayPrepared(p->playback, speed, &p->published, p->old.playbackId))
				return false;
			if (alignment) {
				for (std::size_t i = 0; i < alignment->size(); ++i)
					Animation::GraphManager::GetSingleton().SetAlignmentDelta(p->cast[i], (*alignment)[i], p->published);
			}
			const auto playback = Animation::GraphManager::GetSingleton().GetScenePlayback(p->cast.front(), p->published);
			bool publishedToSlot = false;
			{
				std::lock_guard l{ _lock };
				auto*           s = Resolve(handle);
				if (s && s->preparation == p) {
					s->node = p->context.toNode;
					s->participants = p->cast;
					s->definition = p->target;
					if (p->autoAdvanceOverride.has_value()) {
						s->autoAdvance = *p->autoAdvanceOverride;
					}
					committedAutoAdvance = s->autoAdvance;
					if (p->context.kind == Kind::Transition) {
						s->anchor = p->anchor;
						s->anchorBase = p->anchorBase;
						s->anchorRef = p->anchorRef;
						if (resetAlignment) s->align = {};
						s->alignSelected = 0;
					}
					if (alignment) s->align.Enter(p->context.toNode, std::move(*alignment));
					s->playbackId = p->published;
					if (playback && !s->frozenAnchor.set)
						s->frozenAnchor = { true, playback->anchorPos, playback->anchorHeading };
					publishedToSlot = true;
				}
			}
			if (!publishedToSlot) {
				StopGraph(p->cast, p->published);
				return false;
			}
		}
		if (!p->cast.empty()) {
			(void)Animation::GraphManager::GetSingleton().SetSceneAutoAdvance(
				p->cast.front(), committedAutoAdvance, p->published);
		}
		p->committed = true;
		return true;
	}
	void SceneRuntime::FinishPreparation(const std::shared_ptr<PreparedTransition>& p, Outcome outcome, bool applied)
	{
		OSF_PROFILE_SCOPE("Prep.Finish");
		// Drop actor/ref NiPointers once the transition detaches from its slot so a pending _covers
		// entry cannot pin old-world actors across a reset before the next TickPreparation().
		struct ReleaseDetachedRefs
		{
			const std::shared_ptr<PreparedTransition>& p;
			std::vector<std::shared_ptr<PreparedTransition>>& covers;
			~ReleaseDetachedRefs()
			{
				if (!p) return;
				if (p->coverReleased || !p->covered || p->reset) {
					p->ClearRefs();
					std::erase(covers, p);
				} else {
					p->anchorRef.reset();
					p->playback.reset();
				}
			}
		} releaseDetached{ p, _covers };
		_preparations.erase(p->context.attempt);
		if (p->reset || outcome == Outcome::WorldReset) {
			if (p->covered) ReleaseCover(p);
			return;  // world reset already revoked scopes; never mutate old actors
		}
		bool live = false;
		{
			std::lock_guard l{ _lock };
			const auto*     s = Resolve(p->context.scene);
			live = s && s->preparation == p;
		}
		const bool success = live && outcome == Outcome::Committed && p->committed;
		if (p->covered && !success) ReleaseCover(p);
		if (!success && p->committed)
			StopGraph(p->cast, p->published);
		if (!live)
			return;
		{
			std::lock_guard l{ _lock };
			auto*           s = Resolve(p->context.scene);
			if (!s || s->preparation != p)
				return;
			s->preparation.reset();
			s->preparationResult = OutcomeName(outcome);
			s->preparationError = p->failureReason;
			if (success) {
				s->preparedProviders = std::move(p->providers);
				s->transitioning = p->covered;
				for (auto mechanism : { Mechanism::kEquipment, Mechanism::kEquipItem })
					s->AddLedger(mechanism);
			}
		}
		if (success) {
			if (p->covered) p->coverState.Committed();
			// Pose blending advances independently; hold automatic clip/stage progression until reveal completes.
			Animation::GraphManager::GetSingleton().HoldForPreparation(p->cast.front(), p->published, p->covered);
			if (p->context.kind == Kind::Start) {
				CompleteStart(p->context.scene, p->context.toNode, p->cast, p->playerInputLock, p->fade, p->overrides);
			} else if (p->context.kind == Kind::Stage || p->context.kind == Kind::Refresh) {
				// Internal segments and in-place refreshes keep the active node without emitting node lifecycle events.
				if (!p->covered) NotifySceneObserver();
			} else {
				if (p->context.kind == Kind::Transition) {
					EngageDefaultPlayerInputLock(p->context.scene, p->playerInputLock, p->cast);
					if (!p->old.cameraOverridden) {
						// The new node owns its camera policy. A caller's explicit camera remains session-owned.
						UndoMechanism(p->context.scene, Mechanism::kShipOrbitFallback);
						UndoMechanism(p->context.scene, Mechanism::kCameraState);
						UndoMechanism(p->context.scene, Mechanism::kCamera);
						EngageDefaultCamera(p->context.scene, p->playerInputLock, {}, p->cast);
					}
					EngageDefaultSceneControls(p->context.scene, p->context.toNode, p->overrides.sceneControls, p->playerInputLock, p->cast);
					Fire(p->context.scene, Event::kNodeTransition, p->context.toNode, "", p->old.node);
				}
				bool shouldFireEnter = false;
				{
					std::lock_guard l{ _lock };
					const Slot*     s = Resolve(p->context.scene);
					shouldFireEnter = LifecycleValidLocked(s, p->context.toNode, true) && s->playbackId == p->published;
				}
				if (shouldFireEnter)
					Fire(p->context.scene, Event::kNodeEnter, p->context.toNode, "enter");
			}
			if (!p->covered) FlushPendingStop(p->context.scene);
			return;
		}
		REX::WARN("[Scene] preparation {} for scene {:#010x} ended: {}", p->context.attempt, p->context.scene, OutcomeName(outcome));
		if (!p->failureReason.empty())
			REX::WARN("[Scene] preparation refusal: {}", p->failureReason);
		const bool resumed = MayResumePreparedSource(p->context.kind, p->automatic, p->cancelled,
			applied, p->exitFired) &&
			Animation::GraphManager::GetSingleton().HoldForPreparation(p->old.participants.front(), p->old.playbackId, false);
		// Preflight refusal preserves a still-valid old motion. Once application or exit effects
		// have begun, interrupt conservatively; arbitrary provider side effects cannot be proven restored.
		if (p->context.kind == Kind::Start) {
			{
				std::lock_guard l{ _lock };
				if (auto* s = Resolve(p->context.scene)) {
					s->ending = true;
					s->terminationCause = p->cancelCause.value_or(
						p->cancelled && !p->interrupted ? TerminationCause::kCancelled : TerminationCause::kInterrupted);
				}
			}
			// The caller already owns a reserved handle. Give it a terminal acknowledgement
			// even though no SCENE_BEGIN/NODE_ENTER was published.
			Fire(p->context.scene, Event::kSceneEnd, p->context.toNode, "");
			ReleaseSlot(p->context.scene);
		} else if (!resumed) {
			{
				std::lock_guard l{ _lock };
				if (auto* s = Resolve(p->context.scene)) {
					s->node = p->old.node;
					s->participants = p->old.participants;
					s->definition = p->old.definition;
					s->ending = true;
					s->terminationCause = p->cancelCause.value_or(
						p->cancelled && !p->interrupted ? TerminationCause::kCancelled : TerminationCause::kInterrupted);
				}
			}
			StopGraph(p->old.participants, p->old.playbackId);
			Fire(p->context.scene, Event::kSceneEnd, p->old.node, "");
			ReleaseSlot(p->context.scene);
		} else {
			EndTransition(p->context.scene);
			NotifySceneObserver();
		}
	}
	bool SceneRuntime::OnPlaybackStage(Animation::PlaybackId playback, std::int32_t stage, bool automatic)
	{
		auto p = std::make_shared<PreparedTransition>();
		bool singleStage = false;
		{
			std::lock_guard l{ _lock };
			auto*           s = FindSlotForPlayback(playback, &p->context.scene);
			if (!s || s->participants.empty())
				return false;
			if (s->transitioning) {
				// The active transition consumes this automatic request. If it refuses, the
				// completed source must terminate instead of waiting forever on stageQueued.
				if (automatic && s->preparation)
					s->preparation->automatic = true;
				return automatic;
			}
			p->old = { s->node, s->participants, s->playbackId, s->definition, s->cameraOverridden };
			p->cast = s->participants;
			p->target = s->definition;
			singleStage = s->singleStage;
		}
		const auto current = Animation::GraphManager::GetSingleton().GetScenePlayback(p->cast.front(), playback);
		if (!current || stage < 0 || stage >= current->stageCount)
			return false;
		if (singleStage && stage != current->stage) {
			{
				std::lock_guard l{ _lock };
				auto* s = Resolve(p->context.scene);
				if (!s || s->transitioning || s->playbackId != playback || s->node != p->old.node) return false;
				s->transitioning = true;
				s->ending = true;
				s->terminationCause = automatic ? TerminationCause::kCompleted : TerminationCause::kCancelled;
			}
			ApplyTransition(p->context.scene, p->old.node, {}, true,
				automatic ? Origin::PlaybackCompletion : Origin::Caller);
			return true;
		}
		p->context.kind = Kind::Stage;
		p->context.origin = automatic ? Origin::PlaybackCompletion : Origin::Caller;
		p->context.fromNode = p->context.toNode = p->old.node;
		p->context.fromStage = current->stage;
		p->context.toStage = stage;
		p->automatic = automatic;
		return QueuePreparation(p);
	}
	bool SceneRuntime::RefreshPreparation(std::int32_t a_scene, bool a_covered)
	{
		auto p = std::make_shared<PreparedTransition>();
		{
			std::lock_guard l{ _lock };
			auto*           s = Resolve(a_scene);
			if (!s || !s->playbackId || s->participants.empty() || s->transitioning || s->preparation || s->cover)
				return false;
			p->old = s->MakeView();
			p->cast = s->participants;
			p->target = s->definition;
			p->anchor = s->anchor;
			p->anchorBase = s->anchorBase;
			p->anchorRef = s->anchorRef;
			s->transitioning = true;
		}
		const auto current = Animation::GraphManager::GetSingleton().GetScenePlayback(p->old.participants.front(), p->old.playbackId);
		if (!current) {
			{
				std::lock_guard l{ _lock };
				if (auto* s = Resolve(a_scene); s && !s->preparation && !s->cover &&
					s->playbackId == p->old.playbackId && s->node == p->old.node)
					s->transitioning = false;
			}
			FlushPendingStop(a_scene);
			return false;
		}
		p->context.scene = a_scene;
		p->context.kind = Kind::Refresh;
		p->context.origin = Origin::Caller;
		p->context.fromNode = p->context.toNode = p->old.node;
		p->context.fromStage = p->context.toStage = current->stage;
		p->automatic = false;
		p->covered = a_covered;
		p->defaults = false;
		if (!QueuePreparation(p)) {
			{
				std::lock_guard l{ _lock };
				if (auto* s = Resolve(a_scene); s && !s->preparation && !s->cover &&
					s->playbackId == p->old.playbackId && s->node == p->old.node)
					s->transitioning = false;
			}
			FlushPendingStop(a_scene);
			return false;
		}
		return true;
	}
	void SceneRuntime::ResetPreparation()
	{
		std::vector<std::shared_ptr<PreparedTransition>> pending;
		{
			std::lock_guard l{ _lock };
			for (auto& s : _slots) {
				if (s.cover) {
					s.cover->reset = true;
					s.cover->ClearRefs();
				}
				if (s.preparation) {
					s.preparation->reset = true;
					s.preparation->ClearRefs();
					pending.push_back(s.preparation);
				}
			}
		}
		_preparationSaving = false;
		if (!pending.empty()) {
			// Holds no actor/ref NiPointers (pins/anchorRef/playback were cleared above); persistent so
			// DiscardWorldTasks() right after GraphManager::StopAll() still delivers Outcome::WorldReset.
			Util::NativeMainThreadQueue::PostPersistent([this, pending] {
				for (const auto& p : pending)
					if (p->context.attempt)
						_preparers.Cancel(p->context.attempt, Outcome::WorldReset);
			});
		}
	}
}
