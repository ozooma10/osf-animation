#include "GraphManager.h"
#include "API/ComposeCallbacks.h"
#include "API/ContactLandmarkResolver.h"
#include "API/OSFPlaybackQuery.h"
#include "Animation/AnimationHooks.h"
#include "Animation/PlaybackAdmission.h"
#include "Animation/WornSurface.h"
#include "GraphManagerClipLoad.h"
#include "Profiling/Profile.h"
#include "Util/ClipPath.h"
#include "Util/Math.h"
#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/Actor3D.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <spdlog/spdlog.h>

namespace
{
	OSF::Compose::Callbacks g_compose;
	std::atomic<OSF::Compose::Driver> g_locomotion{};
	std::atomic<const RE::BGSModelNode*> g_playerModel{};

	// Reject foreign models without acquiring the player's loadedData lock on
	// every skeleton in the world. A cache hit is only a hint, verified below.
	const RE::BGSModelNode* PlayerModel(RE::PlayerCharacter* player)
	{
		auto root = OSF::Util::ResolveActor3D(player);
		auto* fade = OSF::Util::GetAsFadeNode(root.get());
		return fade ? fade->bgsModelNode.get() : nullptr;
	}
}

extern "C" __declspec(dllexport) bool __cdecl OSF_RegisterComposeV1(
	OSF::API::PreComposeCallbackV1 pre, OSF::API::PostComposeCallbackV1 post, void* userData) noexcept
{
	try {
		return OSF::Animation::Hooks::Installed() && g_compose.Register(pre, post, userData);
	} catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool __cdecl OSF_AttachLocomotionV1(OSF::Compose::Driver driver) noexcept
{
	try {
		if (!driver || !OSF::Animation::Hooks::Installed()) return false;
		OSF::Compose::Driver empty = nullptr;
		if (!g_locomotion.compare_exchange_strong(empty, driver)) return empty == driver;
	} catch (...) { return false; }
	try {
		REX::INFO("[Anim] Shared BGSModelNode::Update owner: Animation, Locomotion driver attached");
	} catch (...) { /* The driver is already published. */ }
	return true;
}

namespace OSF::Animation
{
	// Opaque to consumers: one preparation may publish once, in the world it loaded for.
	class PreparedPlayback
	{
	public:
		PreparedPlayback() = default;
	private:
		friend class GraphManager;
		PlaybackPlan plan;
		std::vector<RE::Actor*> actors;
		std::vector<RE::NiPointer<RE::Actor>> pins;
		std::shared_ptr<PlaybackSession> session;
		std::uint64_t worldEpoch{};
		PlaybackSinkId sink{};
		int32_t startSegment{};
		std::atomic<bool> consumed{};
	};
#ifdef OSF_ANIMATION_SMOKE
	std::optional<GraphManager::SmokePose> GraphManager::ObservePoseForSmoke(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& graph) -> std::optional<SmokePose> {
			const bool usingNodeBinding = graph.IsFirstPerson() && !graph.rig.nodeBinding.empty();
			SmokePose result{ usingNodeBinding ? graph.rig.nodeBinding.size() : graph.rig.binding.size(),
				graph.rig.stampProbeValid,
				graph.rig.stampProbeValid && std::ranges::all_of(graph.rig.stampProbe, [](float v) { return std::isfinite(v); }),
				graph.layer.poseMode, graph.layer.poseWeight, graph.layer.boneMask ? graph.layer.boneMask->id : "" };
			if (graph.layer.skeleton && graph.layer.skeleton->data) {
				const auto names = graph.layer.skeleton->data->joint_names();
				if (usingNodeBinding) {
					result.boneWeights.reserve(graph.rig.nodeBinding.size());
					for (const auto& bound : graph.rig.nodeBinding) {
						if (bound.jointIndex < names.size() && bound.node) {
							result.boneWeights.emplace_back(names[bound.jointIndex], bound.weight);
						}
					}
				} else {
					result.boneWeights.reserve(graph.rig.binding.size());
					for (const auto& bound : graph.rig.binding) {
						if (bound.jointIndex < names.size() && bound.rigIndex < graph.rig.cachedRigBoneCount) {
							result.boneWeights.emplace_back(names[bound.jointIndex], bound.weight);
						}
					}
				}
			}
			return result;
		});
	}
#endif
	namespace
	{
		// Publish the game-thread follow-ups collected while holding graph-manager locks.
		void FlushDeferredTasks(std::vector<std::function<void()>>& a_tasks)
		{
			Util::NativeMainThreadQueue::PostBatch(std::move(a_tasks));
		}

		void ApplyActorTransform(RE::Actor& a_actor, const RE::NiPoint3& a_pos, float a_heading)
		{
			a_actor.SetPosition(a_pos, true);
			if (auto* transforms = RE::TransformService::GetSingleton()) {
				transforms->SetHeadingZ(&a_actor, a_heading);
			}
		}

		bool ValidatePlaybackPlanArgs(const std::vector<RE::Actor*>& a_actors, const PlaybackPlan& a_plan, int32_t a_startSegment)
		{
			if (a_actors.empty()) {
				REX::ERROR("[Anim] synchronized playback: need >= 1 actor (got 0)");
				return false;
			}
			if (a_plan.stages.empty()) {
				REX::ERROR("[Anim] synchronized playback: plan has no segments");
				return false;
			}
			if (a_startSegment < 0 || static_cast<size_t>(a_startSegment) >= a_plan.stages.size()) {
				REX::ERROR("[Anim] synchronized playback: start segment {} out of range (plan has {} segments)", a_startSegment, a_plan.stages.size());
				return false;
			}
			if (a_plan.anchorResolved &&
				(!std::isfinite(a_plan.anchorPos.x) || !std::isfinite(a_plan.anchorPos.y) ||
					!std::isfinite(a_plan.anchorPos.z) || !std::isfinite(a_plan.anchorHeading))) {
				REX::ERROR("[Anim] synchronized playback: explicit anchor contains a non-finite value");
				return false;
			}
			if (!HasValidRolePolicyShape(a_plan, a_actors.size())) {
				REX::ERROR("[Anim] synchronized playback: role policies do not match {} actor(s) or contain an invalid pose weight/mask/skeleton "
					"({} preserve, {} modes, {} weights, {} masks, {} names, {} skeletons)",
					a_actors.size(), a_plan.preserveBones.size(), a_plan.poseModes.size(),
					a_plan.poseWeights.size(), a_plan.masks.size(), a_plan.roleNames.size(), a_plan.skeletonTargets.size());
				return false;
			}
			for (size_t s = 0; s < a_plan.stages.size(); s++) {
				const auto& stage = a_plan.stages[s];
				if (stage.files.size() != a_actors.size() ||
					(!stage.animIds.empty() && stage.animIds.size() != stage.files.size()) ||
					(!stage.placements.empty() && stage.placements.size() != a_actors.size()) ||
					(!stage.masks.empty() && stage.masks.size() != a_actors.size()) ||
					(!stage.preserveBones.empty() && stage.preserveBones.size() != a_actors.size()) ||
					(!stage.poseModes.empty() && stage.poseModes.size() != a_actors.size()) ||
					(!stage.poseWeights.empty() && stage.poseWeights.size() != a_actors.size())) {
					REX::ERROR("[Anim] synchronized playback: segment {} does not match the actor count ({} files, {} anim ids, {} placements, {} masks, {} preserve, {} modes, {} weights, {} actors)",
						s, stage.files.size(), stage.animIds.size(), stage.placements.size(), stage.masks.size(),
						stage.preserveBones.size(), stage.poseModes.size(), stage.poseWeights.size(), a_actors.size());
					return false;
				}
				if (!std::isfinite(stage.timer)) {
					REX::ERROR("[Anim] synchronized playback: segment {} timer is non-finite", s);
					return false;
				}
				for (const auto& placement : stage.placements) {
					if (!std::isfinite(placement.x) || !std::isfinite(placement.y) ||
						!std::isfinite(placement.z) || !std::isfinite(placement.heading)) {
						REX::ERROR("[Anim] synchronized playback: segment {} placement contains a non-finite value", s);
						return false;
					}
				}
			}
			auto* player = static_cast<RE::Actor*>(RE::PlayerCharacter::GetSingleton());
			for (size_t i = 0; i < a_actors.size(); i++) {
				if (!a_actors[i]) {
					REX::ERROR("[Anim] synchronized playback: null actor at index {}", i);
					return false;
				}
				const auto targetSkeleton = i < a_plan.skeletonTargets.size()
					? a_plan.skeletonTargets[i]
					: SkeletonTarget::kThirdPerson;
				if (!SkeletonTargetAcceptsActor(targetSkeleton, player && a_actors[i] == player)) {
					REX::ERROR("[Anim] synchronized playback: actor {:X} at index {} cannot use first-person skeleton (player only)",
						a_actors[i]->formID, i);
					return false;
				}
				if (targetSkeleton == SkeletonTarget::kFirstPerson &&
					(!Hooks::FadeHooksInstalled() || !Util::FirstPersonSceneGraphAvailable())) {
					REX::ERROR("[Anim] synchronized playback: first-person skeleton requested but first-person scene graph/hooks are unavailable");
					return false;
				}
			}
			return true;
		}

		ContactTracking::StageContacts ResolveStageLandmarks(PlaybackSession& session, std::uint32_t stage, const std::vector<RE::Actor*>& actors)
		{
			ContactTracking::StageContacts result;
			const auto& hands = session.stages[stage].handContacts;
			for (std::size_t i = 0; i < hands.size() && i < result.hands.size(); ++i) {
				const auto& hand = hands[i];
				if (hand.surfaceRole >= actors.size()) continue;
				auto& fit = result.hands[i].emplace(MeasureWornSurface(actors[hand.surfaceRole], hand));
				REX::DEBUG("[Anim] hand surface actor={:08X} bone={} model={} depth={:.4f}", actors[hand.surfaceRole]->GetFormID(), hand.surfaceBone, fit.source, fit.depth);
			}
			const auto& contact = session.stages[stage].contactAlignment;
			if (!contact || !contact->UsesClipTargets()) return result;
			const auto& ref = contact->reference;
			const auto& moving = contact->moving;
			auto& markers = result.markers;
			if (ref.role < actors.size() && moving.role < actors.size() && Util::NativeMainThreadQueue::IsDraining()) {
				// The callback may query engine and equipment APIs. No engine or session locks here.
				const auto fixed = API::ResolveContactLandmark(actors[ref.role], ref);
				const auto mobile = API::ResolveContactLandmark(actors[moving.role], moving);
				if (fixed && mobile) {
					const auto base = contact->movingAxisBase ?
						API::ResolveContactLandmark(actors[moving.role], *contact->movingAxisBase) : std::optional{ContactMarker{}};
					if (base) markers = {*fixed, *mobile, *base};
				}
			}
			if (markers) {
				REX::DEBUG("[Anim] contact trajectory node={} playback={} stage={} target=clips reference={} sourceBone={} liveBone={} moving={} sourceBone={} liveBone={}",
					session.animId, session.playbackId, stage, ref.landmark, ref.bone, (*markers)[0].bone,
					moving.landmark, moving.bone, (*markers)[1].bone);
			} else {
				REX::DEBUG("[Anim] contact trajectory node={} playback={} stage={} skipped=unresolved-live-landmarks reference={} moving={}",
					session.animId, session.playbackId, stage, ref.landmark, moving.landmark);
			}
			return result;
		}

		std::shared_ptr<PlaybackSession> BuildPlaybackFromPlan(const PlaybackPlan& a_plan, std::size_t a_actorCount,
			int32_t a_startSegment)
		{
			auto stages = PreparePlaybackStages(a_plan, a_actorCount, [](const AnimationClipSpec& spec)
				-> std::optional<PlaybackSession::ParticipantSlot> {
				const auto file = Util::ResolveClipSpec(std::filesystem::path{ spec.resourcePath });
				auto load = GraphManagerClipLoad::Load(file, spec.animationId, spec.skeleton);
				if (!load.ok) {
					REX::ERROR("[Anim] synchronized playback: failed to load '{}' ({}) — session not started",
						load.source.empty() ? file.display : load.source, load.detail);
					return std::nullopt;
				}
				return PlaybackSession::ParticipantSlot{ std::move(load.skeleton), std::move(load.anim), spec.resourcePath };
			});
			if (!stages) return {};
			auto scene = std::make_shared<PlaybackSession>();
			scene->stages = std::move(*stages);
			scene->animId = a_plan.animId;
			scene->anchored = a_plan.anchored;
			scene->restoreParticipantTransforms = a_plan.anchored && a_plan.restoreTransformsOnEnd;
			scene->loopWhole = a_plan.loopWhole;
			scene->SetAutoAdvance(a_plan.autoAdvance);
			scene->SetSegment(a_startSegment);
			return scene;
		}
	}

	GraphManager& GraphManager::GetSingleton()
	{
		// Process lifetime: retains engine NiPointers and must not run during DLL_PROCESS_DETACH.
		static auto* const singleton = new GraphManager();
		return *singleton;
	}

	PlaybackSinkId GraphManager::RegisterPlaybackSink(PlaybackSink a_sink)
	{
		PlaybackSinkId id = _nextPlaybackSinkId.fetch_add(1, std::memory_order_relaxed);
		if (id == 0) {
			id = _nextPlaybackSinkId.fetch_add(1, std::memory_order_relaxed);
		}
		std::unique_lock l{ _sinkLock };
		_playbackSinks.emplace(id, std::move(a_sink));
		return id;
	}

	std::optional<GraphManager::PlaybackSink> GraphManager::GetPlaybackSink(PlaybackSinkId a_id) const
	{
		if (a_id == 0) return std::nullopt;
		std::shared_lock l{ _sinkLock };
		const auto it = _playbackSinks.find(a_id);
		return it == _playbackSinks.end() ? std::nullopt : std::optional<PlaybackSink>{ it->second };
	}

	void GraphManager::InstallHooks()
	{
		Hooks::Install(&Hook_AnimGraphUpdate, &Hook_ModelNodeUpdate,
			Util::FirstPersonSceneGraphAvailable() ? &Hook_FadeNodeUpdate : nullptr);
	}

	void GraphManager::InstallUpdateHooks()
	{
		Hooks::InstallUpdateHooks();
		REX::INFO("[Feature] Main Animation Playback Hooks {}", Hooks::UpdateHooksInstalled() ? "INSTALLED" : "UNAVAILABLE");
	}

	void GraphManager::RefreshGraphCountsLocked()
	{
		size_t fpCount = 0;
		const RE::BSFadeNode* fpNode = nullptr;
		for (const auto& [refr, graph] : graphs) {
			if (graph && graph->IsFirstPerson()) {
				++fpCount;
				fpNode = graph->FadeStampTarget();
			}
		}
		activeFirstPersonFadeNode.store(fpNode, std::memory_order_relaxed);
		firstPersonGraphCount.store(fpCount, std::memory_order_relaxed);
		graphCount.store(graphs.size(), std::memory_order_relaxed);
	}

	bool GraphManager::HooksInstalled() const
	{
		return Hooks::Installed();
	}

	void GraphManager::RegisterConsolePauseSink()
	{
		Hooks::RegisterConsolePauseSink();
	}

	bool GraphManager::PlayAnimation(RE::Actor* a_actor, std::string_view a_file, std::string_view a_animId)
	{
		if (!a_actor) {
			return false;
		}

		if (!HooksInstalled()) {
			REX::ERROR("[Anim] Play refused: update hook is not installed");
			return false;
		}

		auto file = Util::ResolveClipSpec(std::filesystem::path{ a_file });

		auto loadResult = GraphManagerClipLoad::Load(file, a_animId);
		if (!loadResult.ok) {
			REX::ERROR("[Anim] Failed to load animation '{}' ({})", loadResult.source.empty() ? file.display : loadResult.source, loadResult.detail);
			return false;
		}

		const bool played = PlayDecodedAnimation(a_actor, std::move(loadResult.skeleton),
			std::move(loadResult.anim), std::string(a_file));
		if (played) {
			REX::DEBUG("[Anim] Playing '{}' on actor {:X}", loadResult.source.empty() ? file.display : loadResult.source, a_actor->formID);
		}
		return played;
	}

	bool GraphManager::PlayDecodedAnimation(RE::Actor* a_actor,
		std::shared_ptr<const OzzSkeleton> a_skeleton,
		std::shared_ptr<const OzzAnimation> a_anim,
		std::string a_source)
	{
		std::shared_ptr<Graph> g;
		{
			OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
			OSF_PROFILE_SCOPE("Anim.PlayDecoded.Hold");  // exclusive: every actor animation update waits on this
			auto& slot = graphs[a_actor];
			if (slot) {
				// Don't clobber a scene participant: its next segment tick would overwrite this clip anyway.
				std::scoped_lock gl{ slot->stateLock };
				if (slot->participant.playbackSession) {
					REX::WARN("[Anim] Play refused: actor {:X} is in a synchronized playback session — use StopScene first", a_actor->formID);
					return false;
				}
			} else {
				slot = std::make_shared<Graph>();
				slot->target.reset(a_actor);
			}
			g = slot;
			{
				std::unique_lock gl{ g->stateLock };
				static const std::vector<std::string> kNoPreservedBones;
				g->SetSkeletonTarget(SkeletonTarget::kThirdPerson);
				g->SetPosePolicy(PoseMode::kOverride, 1.0f);
				g->SetPreserveBones(kNoPreservedBones);
				g->SetBoneMask({});
				g->SetAnimation(std::move(a_skeleton), std::move(a_anim), std::move(a_source));
			}
			RefreshGraphCountsLocked();
		}
		return true;
	}

	bool GraphManager::StopAnimation(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [a_actor](Graph& g) {
			if (g.participant.playbackSession) {
				REX::WARN("[Anim] Stop: actor {:X} is in a synchronized playback session — use StopScene", a_actor->formID);
				return false;
			}
			g.BeginFadeOut();
			return true;
		});
	}

	void GraphManager::RemoveFadedGraph(RE::TESObjectREFR* a_refr)
	{
		OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
		OSF_PROFILE_SCOPE("Anim.RemoveFaded.Hold");  // exclusive: every actor animation update waits on this
		auto iter = graphs.find(a_refr);
		if (iter == graphs.end()) {
			return;
		}
		auto g = iter->second;  // keep alive past the erase
		bool faded = false;
		bool sceneSet = false;
		bool fadedOut = false;
		{
			std::scoped_lock gl{ g->stateLock };
			sceneSet = (g->participant.playbackSession != nullptr);
			const auto now = static_cast<std::int64_t>(Util::MonotonicMs());
			fadedOut = g->IsFadedOut() || g->IsStranded(now);  // stranded = Sample stopped, so the fade can never elapse
			faded = !sceneSet && fadedOut;  // replayed meanwhile? keep it
			if (!faded) {
				g->layer.removalQueued = false;
			}
		}
		if (faded) {
			graphs.erase(iter);
			RefreshGraphCountsLocked();
			REX::DEBUG("[Anim] fade-removal DONE — actor {:X} graph removed (graphs now {})",
				a_refr ? a_refr->formID : 0, graphs.size());
		} else {
			REX::DEBUG("[Anim] fade-removal KEPT — actor {:X} (session={} fadedOut={})",
				a_refr ? a_refr->formID : 0, sceneSet, fadedOut);
		}
	}

	bool GraphManager::PlaySynchronized(const std::vector<RE::Actor*>& a_actors, const PlaybackPlan& a_plan, int32_t a_startSegment,
		PlaybackId* a_outPlaybackId, PlaybackId a_expectedPlayback, PlaybackSinkId a_sinkId)
	{
		return PlayPrepared(PrepareSynchronized(a_actors, a_plan, a_startSegment, a_sinkId),
			a_plan.speed, a_outPlaybackId, a_expectedPlayback);
	}

	std::shared_ptr<PreparedPlayback> GraphManager::PrepareSynchronized(const std::vector<RE::Actor*>& a_actors,
		const PlaybackPlan& a_plan, int32_t a_startSegment, PlaybackSinkId a_sinkId)
	{
		if (!HooksInstalled()) {
			REX::ERROR("[Anim] synchronized playback refused: update hook is not installed");
			return {};
		}
		if (!ValidatePlaybackPlanArgs(a_actors, a_plan, a_startSegment)) {
			return {};
		}
		if (a_sinkId != 0 && !GetPlaybackSink(a_sinkId)) {
			REX::ERROR("[Anim] synchronized playback refused: playback sink {} is not registered", a_sinkId);
			return {};
		}
		auto prepared = std::make_shared<PreparedPlayback>();
		prepared->worldEpoch = _worldEpoch.load(std::memory_order_acquire);
		prepared->actors = a_actors;
		prepared->pins.reserve(a_actors.size());
		for (auto* actor : a_actors) prepared->pins.emplace_back(actor);
		prepared->plan = a_plan;
		prepared->startSegment = a_startSegment;
		prepared->sink = a_sinkId;
		prepared->session = BuildPlaybackFromPlan(a_plan, a_actors.size(), a_startSegment);
		if (!prepared->session || prepared->worldEpoch != _worldEpoch.load(std::memory_order_acquire)) return {};
		return prepared;
	}

	bool GraphManager::PlayPrepared(const std::shared_ptr<PreparedPlayback>& prepared, float a_speed,
		PlaybackId* a_outPlaybackId, PlaybackId a_expectedPlayback)
	{
		if (a_outPlaybackId) *a_outPlaybackId = 0;
		if (!prepared || prepared->consumed.exchange(true, std::memory_order_acq_rel) || !HooksInstalled() ||
			prepared->worldEpoch != _worldEpoch.load(std::memory_order_acquire)) return false;
		const auto& a_actors = prepared->actors;
		const auto& a_plan = prepared->plan;
		const auto a_startSegment = prepared->startSegment;
		const auto a_sinkId = prepared->sink;
		const auto sink = GetPlaybackSink(a_sinkId);
		if (a_sinkId && !sink) return false;
		auto scene = prepared->session;
		if (!scene) return false;
		const float speed = std::isfinite(a_speed) ? a_speed : 1.0f;
		scene->speed = std::clamp(speed, 0.0f, 100.0f);
		// Values that depend on the live actors are sampled at publication, after pending
		// readiness. Explicit anchors and caller-carried restore baselines stay pinned.
		if (a_plan.anchorResolved) {
			scene->anchorPos = a_plan.anchorPos;
			scene->anchorHeading = a_plan.anchorHeading;
		} else {
			scene->anchorPos = a_actors.front()->data.location;
			scene->anchorHeading = a_actors.front()->data.angle.z;
		}
		if (scene->restoreParticipantTransforms) {
			if (a_plan.baselineTransforms.size() == a_actors.size()) scene->originalTransforms = a_plan.baselineTransforms;
			else {
				scene->originalTransforms.reserve(a_actors.size());
				for (const auto* actor : a_actors)
					scene->originalTransforms.emplace_back(actor->data.location, actor->data.angle.z);
			}
		}
		scene->playbackId = _nextPlaybackId.fetch_add(1, std::memory_order_relaxed);
		if (scene->playbackId == 0) {
			scene->playbackId = _nextPlaybackId.fetch_add(1, std::memory_order_relaxed);
		}
		scene->worldEpoch = prepared->worldEpoch;
		scene->playbackSinkId = a_sinkId;
		if (sink) scene->prepareStages = static_cast<bool>(sink->prepareStage);

		const auto startSegment = static_cast<uint32_t>(a_startSegment);
		const auto initial = scene->GetPlaybackSnapshot();
		scene->PublishStageContacts(startSegment, initial.stageRevision, ResolveStageLandmarks(*scene, startSegment, a_actors));
		// A stop can detach a participant before its first animation update.
		const PlaybackSession::Tick initialTick{
			.time = initial.time, .stage = startSegment,
			.holding = scene->stages[startSegment].hold >= 0.0f, .stageRevision = initial.stageRevision
		};
		std::vector<std::function<void()>> deferred;
		{
			OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
			OSF_PROFILE_SCOPE("Anim.PlayPrepared.Hold");  // exclusive: every actor animation update waits on this
			if (prepared->worldEpoch != _worldEpoch.load(std::memory_order_acquire)) return false;

			// Admit the full cast before mutating any graph; an owner may replace only the playback it names.
			std::vector<PlaybackSession*> replacements;
			for (auto* actor : a_actors) {
				auto iter = graphs.find(actor);
				PlaybackClaim claim;
				PlaybackSession* currentScene = nullptr;
				if (iter != graphs.end()) {
					std::scoped_lock gl{ iter->second->stateLock };
					currentScene = iter->second->participant.playbackSession;
					if (currentScene) {
						claim = { PlaybackOccupant::kStaged, currentScene->playbackId, currentScene->playbackSinkId };
					} else {
						claim.occupant = iter->second->layer.blendPhase == BlendPhase::kOut ?
							PlaybackOccupant::kFadingOut : PlaybackOccupant::kStandalone;
					}
				}
				const auto admission = EvaluatePlaybackAdmission(claim, a_expectedPlayback, a_sinkId);
				if (!admission.accepted) {
					if (admission.reason == PlaybackAdmissionReason::kExpectedMissing) {
						REX::WARN("[Anim] synchronized playback refused: expected playback {} is not present on actor {:X}", a_expectedPlayback, actor->formID);
					} else if (admission.reason == PlaybackAdmissionReason::kStandaloneOccupied) {
						REX::WARN("[Anim] synchronized playback refused: actor {:X} has standalone playback", actor->formID);
					} else if (admission.reason == PlaybackAdmissionReason::kOwnerMismatch) {
						REX::WARN("[Anim] synchronized playback refused: playback {} belongs to sink {}, not requesting sink {}",
							claim.playbackId, claim.sinkId, a_sinkId);
					} else {
						REX::WARN("[Anim] synchronized playback refused: actor {:X} is owned by playback {} (expected {})",
							actor->formID, claim.playbackId, a_expectedPlayback);
					}
					return false;
				}
				if (admission.replace && currentScene &&
					std::find(replacements.begin(), replacements.end(), currentScene) == replacements.end()) {
					replacements.push_back(currentScene);
				}
			}
			// Replacement reuses these Graphs: capture the displayed pose before StopPlaybackLocked drops the binding.
			for (size_t i = 0; i < a_actors.size(); ++i) {
				auto iter = graphs.find(a_actors[i]);
				if (iter == graphs.end() || !iter->second) {
					continue;
				}
				const auto nextTarget = i < a_plan.skeletonTargets.size()
					? a_plan.skeletonTargets[i]
					: SkeletonTarget::kThirdPerson;
				std::scoped_lock gl{ iter->second->stateLock };
				if (iter->second->rig.targetSkeleton == nextTarget) {
					iter->second->PrepareBlendSource();
				} else {
					iter->second->layer.preparedBlendSource.Clear();
					iter->second->participant.hasPreparedBlendWorld = false;
				}
			}
			for (auto* replacement : replacements) {
				REX::DEBUG("[Anim] replacing expected playback {}", replacement->playbackId);
				StopPlaybackLocked(replacement, deferred, &a_actors);
			}

			for (size_t i = 0; i < a_actors.size(); i++) {
				const auto& startSlot = scene->stages[startSegment].participants[i];
				auto& slot = graphs[a_actors[i]];
				if (!slot) {
					slot = std::make_shared<Graph>();
					slot->target.reset(a_actors[i]);
				}
				{
					std::scoped_lock gl{ slot->stateLock };
					const std::string roleName = a_plan.roleNames.empty() ? std::string{} : a_plan.roleNames[i];
					const auto targetSkeleton = i < a_plan.skeletonTargets.size()
						? a_plan.skeletonTargets[i]
						: SkeletonTarget::kThirdPerson;
					slot->SetSkeletonTarget(targetSkeleton);
					slot->participant.playbackSession = scene.get();
					slot->participant.participantIndex = static_cast<int>(i);
					slot->participant.alignDelta = {};
					slot->participant.hasAnchor = false;
					slot->participant.anchorRevision++;
					slot->participant.syncGroup.reset();
					slot->ApplySegment(scene->stages[startSegment], startSegment, static_cast<int>(i), roleName);
					slot->layer.lastSessionTick = initialTick;
					slot->layer.localTime = initialTick.SampleTime(startSlot.anim->data->duration());
				}
				scene->participants.push_back(slot);
			}
			// Pending preparation time must not count against the published session's watchdog.
			scene->lastAdvanceMs.store(static_cast<std::int64_t>(Util::MonotonicMs()), std::memory_order_relaxed);
			playbackSessions.push_back(scene);
			RefreshGraphCountsLocked();
		}
		FlushDeferredTasks(deferred);

		// Game thread: teleports/AI-flag writes don't take from Papyrus. SetPosition(.., true) moves the havok
		// capsule (the cull input); NPCs get kAnimationDriven so AI won't walk them back.
		for (size_t i = 0; scene->anchored && i < scene->participants.size(); i++) {
			const auto targetSkeleton = i < a_plan.skeletonTargets.size()
				? a_plan.skeletonTargets[i]
				: SkeletonTarget::kThirdPerson;
			if (targetSkeleton == SkeletonTarget::kFirstPerson) {
				continue;
			}
			const auto& pl = scene->stages[startSegment].placements[i];
			auto* refr = scene->participants[i]->target.get();
			if (!refr) {
				continue;
			}
			const RE::NiPoint3 worldPos = PlacementToWorld(scene->anchorPos, scene->anchorHeading, pl);
			const float heading = scene->anchorHeading + pl.heading;
			// Never make the player animation-driven; it can get stuck.
			const bool isPlayer = refr == static_cast<RE::TESObjectREFR*>(RE::PlayerCharacter::GetSingleton());
			RE::NiPointer<RE::Actor> keepAlive{ static_cast<RE::Actor*>(refr) };
			const PlaybackId playbackId = scene->playbackId;
			const std::uint64_t worldEpoch = scene->worldEpoch;
			Util::NativeMainThreadQueue::Post([keepAlive, worldPos, heading, isPlayer, playbackId, worldEpoch]() {
				auto& gm = GetSingleton();
				if (gm._worldEpoch.load(std::memory_order_acquire) != worldEpoch) {
					return;
				}
				const bool stillOwned = gm.WithGraphLocked(keepAlive.get(), [playbackId](Graph& g) {
					return g.participant.playbackSession && g.participant.playbackSession->playbackId == playbackId;
				});
				if (!stillOwned) {
					return;
				}
				ApplyActorTransform(*keepAlive, worldPos, heading);
				// Keep the bit clear during a save window; the maintenance hold sets it afterwards.
				if (!isPlayer && !gm._saveWindow.load(std::memory_order_relaxed)) {
					keepAlive->boolFlags2.set(RE::Actor::BOOL_FLAGS2::kAnimationDriven);
				}
			});
			if (pl.x != 0.0f || pl.y != 0.0f || pl.z != 0.0f || pl.heading != 0.0f) {
				REX::TRACE("[Anim] placement[{}]: local ({:+.2f},{:+.2f},{:+.2f}) heading {:+.2f} -> world ({:.1f},{:.1f},{:.1f})",
					i, pl.x, pl.y, pl.z, pl.heading, worldPos.x, worldPos.y, worldPos.z);
			}
		}

		REX::DEBUG("[Anim] started synchronized playback session: {} actors, {} segment(s) starting at {} (duration {:.2f}s, timer {:.1f}s, loops {}), "
			"anchored at ({:.1f},{:.1f},{:.1f}) heading {:.2f}",
			a_actors.size(), scene->stages.size(), startSegment, scene->duration,
			scene->stages[startSegment].timer, scene->stages[startSegment].loops,
			scene->anchorPos.x, scene->anchorPos.y, scene->anchorPos.z, scene->anchorHeading);
		if (a_outPlaybackId) {
			*a_outPlaybackId = scene->playbackId;
		}
		return true;
	}

	bool GraphManager::SetSceneStage(RE::Actor* a_actor, int32_t a_stage, PlaybackId a_expectedPlayback)
	{
		if (!a_actor) {
			return false;
		}

		std::shared_lock l{ stateLock };
		auto iter = graphs.find(a_actor);
		if (iter == graphs.end()) {
			return false;
		}
		PlaybackSession* scene = nullptr;
		{
			std::scoped_lock gl{ iter->second->stateLock };
			scene = iter->second->participant.playbackSession;
		}
		if (!scene) {
			REX::WARN("[Anim] SetSceneStage: actor {:X} is not in a synchronized playback session", a_actor->formID);
			return false;
		}
		if ((a_expectedPlayback && scene->playbackId != a_expectedPlayback) ||
			(!a_expectedPlayback && scene->playbackSinkId != 0)) {
			REX::WARN("[Anim] SetSceneStage refused: playback ownership does not match");
			return false;
		}
		if (scene->prepareStages) {
            const auto id = scene->playbackId;
            const auto sink = GetPlaybackSink(scene->playbackSinkId);
            l.unlock();
            return sink && sink->prepareStage && sink->prepareStage(id, a_stage, false);
        }
		const auto revision = scene->SetSegment(a_stage);
		if (!revision) {
			REX::WARN("[Anim] SetSceneStage: segment {} out of range ({} segments)", a_stage, scene->stages.size());
			return false;
		}
		const auto targetStage = static_cast<std::uint32_t>(a_stage);
		const auto& stageData = scene->stages[targetStage];
		if (!stageData.handContacts.empty() || (stageData.contactAlignment && stageData.contactAlignment->UsesClipTargets())) {
			std::shared_ptr<PlaybackSession> sessionRef;
			for (const auto& s : playbackSessions) {
				if (s.get() == scene) {
					sessionRef = s;
					break;
				}
			}
			if (sessionRef) {
				std::vector<RE::NiPointer<RE::Actor>> pins;
				pins.reserve(sessionRef->participants.size());
				for (const auto& p : sessionRef->participants) {
					if (p && p->target) {
						pins.emplace_back(static_cast<RE::Actor*>(p->target.get()));
					}
				}
				const std::uint64_t epoch = sessionRef->worldEpoch;
				l.unlock();
				Util::NativeMainThreadQueue::Post([sessionRef, pins, targetStage, epoch, revision]() {
					if (GetSingleton()._worldEpoch.load(std::memory_order_acquire) != epoch ||
						sessionRef->GetPlaybackSnapshot().stageRevision != revision ||
						pins.empty() || !GetSingleton().WithGraphLocked(pins.front().get(), [&](Graph& g) {
							return g.participant.playbackSession == sessionRef.get();
						})) {
						return;
					}
					std::vector<RE::Actor*> actors;
					actors.reserve(pins.size());
					for (const auto& a : pins) actors.push_back(a.get());
					sessionRef->PublishStageContacts(targetStage, revision, ResolveStageLandmarks(*sessionRef, targetStage, actors));
				});
			}
		}
		REX::DEBUG("[Anim] playback session jumped to segment {}", a_stage);
		return true;
	}

	bool GraphManager::CommitSceneStage(const std::vector<RE::Actor*>& actors, int32_t stage, PlaybackId expected)
	{
		if (actors.empty() || !actors.front() || !expected || stage < 0) return false;
		std::shared_ptr<PlaybackSession> session;
		{
			std::shared_lock l{stateLock};
			const auto found = std::ranges::find(playbackSessions, expected, &PlaybackSession::playbackId);
			if (found == playbackSessions.end() || static_cast<std::size_t>(stage) >= (*found)->stages.size()) return false;
			session = *found;
		}
		auto contacts = ResolveStageLandmarks(*session, static_cast<std::uint32_t>(stage), actors);
		return WithGraphLocked(actors.front(), [&](Graph& g) {
			return g.participant.playbackSession == session.get() && session->SetSegment(stage, true, std::move(contacts));
		});
	}

	bool GraphManager::HoldForPreparation(RE::Actor* actor, PlaybackId expected, bool hold)
	{
		if (!expected) return false;
		return WithGraphLocked(actor, [expected, hold](Graph& g) {
			auto* session = g.participant.playbackSession;
			return session && session->playbackId == expected && session->HoldForPreparation(hold);
		});
	}

	bool GraphManager::SetSceneAutoAdvance(RE::Actor* a_actor, bool a_enabled, PlaybackId a_expectedPlayback)
	{
		if (!a_expectedPlayback) return false;
		return WithGraphLocked(a_actor, [a_enabled, a_expectedPlayback](Graph& g) {
			auto* session = g.participant.playbackSession;
			return session && session->playbackId == a_expectedPlayback && session->SetAutoAdvance(a_enabled);
		});
	}

	std::optional<GraphManager::SynchronizedPlaybackState> GraphManager::GetScenePlayback(
		RE::Actor* a_actor, PlaybackId a_expectedPlayback)
	{
		return WithGraphLocked(a_actor, [a_expectedPlayback](Graph& g) -> std::optional<SynchronizedPlaybackState> {
			auto* scene = g.participant.playbackSession;
			if (!scene || (a_expectedPlayback && scene->playbackId != a_expectedPlayback)) {
				return std::nullopt;
			}
			const auto snapshot = scene->GetPlaybackSnapshot();
			return SynchronizedPlaybackState{
				snapshot.time, snapshot.duration, snapshot.speed, static_cast<int32_t>(snapshot.stage),
				scene->playbackId, scene->anchorPos, scene->anchorHeading, static_cast<int32_t>(scene->stages.size()),
				snapshot.loopIndex
			};
		});
	}

	bool GraphManager::SceneBlendComplete(const std::vector<RE::Actor*>& actors, PlaybackId playback)
	{
		if (actors.empty() || !playback) return false;
		std::shared_lock lock{stateLock};
		for (auto* actor : actors) {
			const auto it = graphs.find(actor);
			if (it == graphs.end()) return false;
			std::scoped_lock graphLock{it->second->stateLock};
			const auto& graph = *it->second;
			// kIn becomes kNone only after the full target pose has actually been stamped.
			if (!graph.participant.playbackSession || graph.participant.playbackSession->playbackId != playback ||
				graph.layer.blendPhase != BlendPhase::kNone) return false;
		}
		return true;
	}
	bool GraphManager::StopScene(RE::Actor* a_actor, PlaybackId a_expectedPlayback)
	{
		if (!a_actor) {
			return false;
		}

		std::vector<std::function<void()>> deferred;
		{
			OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
			OSF_PROFILE_SCOPE("Anim.StopScene.Hold");  // exclusive: every actor animation update waits on this
			auto iter = graphs.find(a_actor);
			if (iter == graphs.end() || !iter->second->participant.playbackSession ||
				(a_expectedPlayback && iter->second->participant.playbackSession->playbackId != a_expectedPlayback) ||
				(!a_expectedPlayback && iter->second->participant.playbackSession->playbackSinkId != 0)) {
				return false;
			}
			StopPlaybackLocked(iter->second->participant.playbackSession, deferred);
		}
		FlushDeferredTasks(deferred);
		return true;
	}

	void GraphManager::StopPlaybackByPtr(PlaybackSession* a_session)
	{
		std::vector<std::function<void()>> deferred;
		{
			OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
			OSF_PROFILE_SCOPE("Anim.StopByPtr.Hold");  // exclusive: every actor animation update waits on this
			StopPlaybackLocked(a_session, deferred);
		}
		FlushDeferredTasks(deferred);
	}

	void GraphManager::BeginWorldReset()
	{
		// Bump the epoch first so already-queued tasks from the discarded world no-op.
		_worldEpoch.fetch_add(1, std::memory_order_acq_rel);
		// A load can begin mid-save-op; don't let the save window outlive its world.
		_saveWindow.store(false, std::memory_order_relaxed);
	}

	void GraphManager::StopAll(const char* a_reason)
	{
		g_playerModel.store(nullptr, std::memory_order_release);
		// Copy first so a clear callback may unregister itself without re-entering _sinkLock.
		std::vector<PlaybackClearHandler> clearHandlers;
		{
			std::shared_lock sinks{ _sinkLock };
			for (const auto& [id, sink] : _playbackSinks) {
				(void)id;
				if (sink.clear) clearHandlers.push_back(sink.clear);
			}
		}
		for (auto& clear : clearHandlers) {
			clear();
		}

		OSF_PROFILE_LOCK(std::unique_lock, l, "Lock.GM.state.unique", stateLock);
		OSF_PROFILE_SCOPE("Anim.StopAll.Hold");  // exclusive: every actor animation update waits on this
		if (playbackSessions.empty() && graphs.empty()) {
			return;
		}
		REX::INFO("[Anim] StopAll ({}): dropping {} playback session(s) + {} graph(s)",
			a_reason ? a_reason : "?", playbackSessions.size(), graphs.size());

		// No fade/revert: the loaded save already reset every actor, and our graphs belong to the discarded world.
		playbackSessions.clear();
		graphs.clear();
		activeFirstPersonFadeNode.store(nullptr, std::memory_order_relaxed);
		graphCount.store(0, std::memory_order_relaxed);
		firstPersonGraphCount.store(0, std::memory_order_relaxed);
	}

	std::size_t GraphManager::SetAnchoredNpcAnimationDriven(bool a_enabled)
	{
		std::size_t count = 0;
		const auto* player = RE::PlayerCharacter::GetSingleton();
		std::shared_lock l{ stateLock };
		for (const auto& session : playbackSessions) {
			if (!session->anchored) continue;
			for (const auto& participant : session->participants) {
				if (!participant || !participant->target || participant->target.get() == player) continue;
				auto* actor = static_cast<RE::Actor*>(participant->target.get());
				if (a_enabled) actor->boolFlags2.set(RE::Actor::BOOL_FLAGS2::kAnimationDriven);
				else actor->boolFlags2.reset(RE::Actor::BOOL_FLAGS2::kAnimationDriven);
				++count;
			}
		}
		return count;
	}

	void GraphManager::OnSaveBegin()
	{
		// Game thread (SaveLoadEvent kBegin), so these writes are ordered with the queued boolFlags2 writes.
		if (_saveWindow.exchange(true, std::memory_order_relaxed)) {
			return;  // overlapping save ops; the first opener stripped
		}
		const auto count = SetAnchoredNpcAnimationDriven(false);
		if (count != 0) {
			REX::DEBUG("[Anim] save begin — animation-driven bit stripped from {} anchored participant(s) so the save can't bake it in",
				count);
		}
	}

	void GraphManager::OnSaveEnd()
	{
		if (!_saveWindow.exchange(false, std::memory_order_relaxed)) {
			return;  // no window open (plain load events land here too)
		}
		const auto count = SetAnchoredNpcAnimationDriven(true);
		if (count != 0) {
			REX::DEBUG("[Anim] save end — animation-driven bit re-asserted on {} anchored participant(s)", count);
		}
	}

	int32_t GraphManager::GetSceneStage(RE::Actor* a_actor)
	{
		return WithGraphLockedOr(a_actor, int32_t{ -1 }, [](Graph& g) -> int32_t {
			auto* scene = g.participant.playbackSession;
			// Session's authoritative segment, not the lagging appliedStage; shared stateLock keeps it alive.
			return scene ? static_cast<int32_t>(scene->CurrentSegment()) : -1;
		});
	}

	bool GraphManager::IsPlaying(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& g) { return !g.IsFadedOut(); });
	}

	std::uint32_t GraphManager::GetActorPlaybackFlags(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& g) -> std::uint32_t {
			if (g.IsFadedOut()) {
				return API::ActorPlaybackFlags::kNone;
			}
			const bool anchored =
				(g.participant.playbackSession && g.participant.playbackSession->anchored) ||
				(!g.participant.playbackSession && g.participant.hasAnchor && g.participant.rootMode != RootMode::kFollow);
			const bool retiringLowerBody =
				g.layer.blendPhase == BlendPhase::kIn &&
				g.layer.poseMode == PoseMode::kOverride &&
				g.layer.blendFromValid &&
				g.layer.blendFromDrivesLowerBody;
			const bool drivesLowerBody = (g.layer.poseWeight > 0.0f && BoneMask::DrivesLowerBody(g.layer.boneMask)) ||
				retiringLowerBody;
			return API::detail::GraphPlaybackFlags(g.IsFirstPerson(), anchored, drivesLowerBody);
		});
	}

	std::string GraphManager::GetCurrentAnimation(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& g) -> std::string {
			return g.IsFadedOut() ? std::string{} : g.layer.currentFile;
		});
	}

#ifdef OSF_ANIMATION_SMOKE
	std::optional<GraphManager::AnimationPlayback> GraphManager::GetAnimationPlayback(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& graph) -> std::optional<AnimationPlayback> {
			if (graph.participant.playbackSession || !graph.participant.syncGroup ||
				!graph.layer.anim || !graph.layer.anim->data || graph.IsFadedOut()) {
				return std::nullopt;
			}
			return AnimationPlayback{
				.time = graph.layer.localTime,
				.duration = graph.layer.anim->data->duration(),
				.speed = graph.participant.syncGroup->speed.load(std::memory_order_relaxed)
			};
		});
	}

#endif

	bool GraphManager::SetSpeed(RE::Actor* a_actor, float a_speed)
	{
		if (!a_actor) {
			return false;
		}
		if (!std::isfinite(a_speed)) {
			REX::WARN("[Anim] SetSpeed: rejected non-finite speed for actor {:X}", a_actor->formID);
			return false;
		}
		const float speed = std::clamp(a_speed, 0.0f, 100.0f);
		PlaybackId playbackId = 0;
		PlaybackSinkId sinkId = 0;
		const bool handledSolo = WithGraphLocked(a_actor, [speed, &playbackId, &sinkId](Graph& g) {
			const auto* session = g.participant.playbackSession;
			if (!session) {
				if (g.participant.syncGroup) g.participant.syncGroup->speed.store(speed, std::memory_order_relaxed);
				return true;
			}
			playbackId = session->playbackId;
			sinkId = session->playbackSinkId;
			return false;
		});
		if (handledSolo) return true;
		if (!playbackId) return false;
		// Never call a sink while holding manager/graph locks; it owns persistent scene state.
		if (const auto sink = GetPlaybackSink(sinkId); sink && sink->setSpeed)
			return sink->setSpeed(playbackId, speed);
		return SetPlaybackSpeed(a_actor, playbackId, speed);
	}

	bool GraphManager::SetPlaybackSpeed(RE::Actor* a_actor, PlaybackId a_playbackId, float a_speed)
	{
		if (!a_playbackId || !std::isfinite(a_speed)) return false;
		return WithGraphLocked(a_actor, [a_playbackId, a_speed](Graph& g) {
			auto* session = g.participant.playbackSession;
			if (!session || session->playbackId != a_playbackId) return false;
			session->speed = std::clamp(a_speed, 0.0f, 100.0f);
			return true;
		});
	}

	bool GraphManager::SetAlignmentDelta(RE::Actor* a_actor, const ParticipantPlacement& a_delta, PlaybackId a_expectedPlayback)
	{
		if (!std::isfinite(a_delta.x) || !std::isfinite(a_delta.y) || !std::isfinite(a_delta.z) || !std::isfinite(a_delta.heading)) return false;
		return WithGraphLocked(a_actor, [&a_delta, a_expectedPlayback](Graph& g) {
			const auto* session = g.participant.playbackSession;
			if (!session || session->playbackId != a_expectedPlayback || !session->anchored || g.participant.participantIndex < 0) return false;
			g.participant.alignDelta = a_delta;
			g.participant.scenePlacement = AddPlacement(
				session->stages[g.participant.appliedStage].placements[g.participant.participantIndex], a_delta);
			return true;
		});
	}

	float GraphManager::GetSpeed(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& g) {
			if (g.participant.playbackSession) {
				return g.participant.playbackSession->speed.load(std::memory_order_relaxed);
			}
			if (g.participant.syncGroup) {
				return g.participant.syncGroup->speed.load(std::memory_order_relaxed);
			}
			return 1.0f;  // pre-SetAnimation: authored speed
		});
	}

	bool GraphManager::SetAnchor(RE::Actor* a_actor, float a_x, float a_y, float a_z, float a_headingDeg, int32_t a_rootMode)
	{
		if (!a_actor) {
			return false;
		}
		if (!std::isfinite(a_x) || !std::isfinite(a_y) || !std::isfinite(a_z) || !std::isfinite(a_headingDeg)) {
			REX::WARN("[Anim] SetAnchor: rejected non-finite transform for actor {:X}", a_actor->formID);
			return false;
		}
		const float heading = a_headingDeg * Util::kDegToRadF;
		RootMode mode = RootMode::kPin;
		switch (a_rootMode) {
		case 0:
			break;
		case 1:
			mode = RootMode::kFollow;
			break;
		case 2:
			// Pre-1.1 callers used 2=follow; kept through the 1.x ABI.
			mode = RootMode::kFollow;
			REX::WARN("[Anim] SetAnchor: rootMode 2 is deprecated; use 1 for follow");
			break;
		default:
			REX::WARN("[Anim] SetAnchor: rejected unknown rootMode {}", a_rootMode);
			return false;
		}
		std::shared_ptr<Graph> anchoredGraph;
		std::uint64_t anchorRevision = 0;
		{
			std::shared_lock l{ stateLock };
			auto iter = graphs.find(a_actor);
			if (iter == graphs.end()) {
				REX::WARN("[Anim] SetAnchor: actor {:X} has no live graph", a_actor->formID);
				return false;
			}
			std::scoped_lock gl{ iter->second->stateLock };
			if (iter->second->participant.playbackSession) {
				REX::WARN("[Anim] SetAnchor: actor {:X} is a synchronized-playback participant — anchoring is session-driven (use the session's placement offsets)",
					a_actor->formID);
				return false;
			}
			iter->second->participant.anchorPos = { a_x, a_y, a_z };
			iter->second->participant.rootMode = mode;
			iter->second->participant.hasAnchor = true;
			anchorRevision = ++iter->second->participant.anchorRevision;
			anchoredGraph = iter->second;
		}
		// Move the capsule too.
		{
			RE::NiPointer<RE::Actor> keepAlive{ a_actor };
			const RE::NiPoint3 anchor{ a_x, a_y, a_z };
			const auto worldEpoch = _worldEpoch.load(std::memory_order_acquire);
			Util::NativeMainThreadQueue::Post([keepAlive, anchoredGraph, anchor, heading, anchorRevision, worldEpoch]() {
				auto& gm = GetSingleton();
				if (gm._worldEpoch.load(std::memory_order_acquire) != worldEpoch) {
					return;
				}
				const bool stillValid = gm.WithGraphLocked(keepAlive.get(), [&anchoredGraph, anchorRevision](Graph& g) {
					return &g == anchoredGraph.get() && !g.participant.playbackSession &&
					       g.participant.hasAnchor && g.participant.anchorRevision == anchorRevision;
				});
				if (!stillValid) {
					return;
				}
				ApplyActorTransform(*keepAlive, anchor, heading);
			});
		}
		REX::TRACE("[Anim] SetAnchor: actor {:X} -> ({:.1f},{:.1f},{:.1f}) heading {:.2f} rootMode {}",
			a_actor->formID, a_x, a_y, a_z, heading, a_rootMode);
		return true;
	}

	bool GraphManager::ClearAnchor(RE::Actor* a_actor)
	{
		return WithGraphLocked(a_actor, [](Graph& g) {
			g.participant.hasAnchor = false;
			g.participant.anchorRevision++;
			return true;
		});
	}

	bool GraphManager::Sync(const std::vector<RE::Actor*>& a_actors, bool a_anchor)
	{
		if (a_actors.size() < 2) {
			REX::WARN("[Anim] Sync: need >= 2 actors (got {})", a_actors.size());
			return false;
		}

		// Auto-anchor: one anchored session at actor[0] with empty placements, so the clips' baked root
		// offsets arrange the actors about one origin (otherwise they animate far apart).
		if (a_anchor) {
			std::vector<RE::Actor*> sceneActors;
			std::vector<std::string> sceneFiles;
			float groupSpeed = 1.0f;
			bool gotSpeed = false;
			{
				// Collect without mutating, then drop stateLock before PlaySynchronized (takes it unique).
				std::shared_lock l{ stateLock };
				for (auto* actor : a_actors) {
					if (!actor) {
						continue;
					}
					auto iter = graphs.find(actor);
					if (iter == graphs.end()) {
						REX::DEBUG("[Anim] Sync: actor {:X} has no live graph — skipping", actor->formID);
						continue;
					}
					std::scoped_lock gl{ iter->second->stateLock };
					if (iter->second->participant.playbackSession) {
						REX::DEBUG("[Anim] Sync: actor {:X} is already a synchronized-playback participant — skipping", actor->formID);
						continue;
					}
					if (iter->second->layer.currentFile.empty()) {
						REX::DEBUG("[Anim] Sync: actor {:X} has no clip to anchor — skipping", actor->formID);
						continue;
					}
					if (!gotSpeed && iter->second->participant.syncGroup) {  // carry a pre-Sync SetSpeed over
						groupSpeed = iter->second->participant.syncGroup->speed;
						gotSpeed = true;
					}
					sceneActors.push_back(actor);
					sceneFiles.push_back(iter->second->layer.currentFile);
				}
			}
			if (sceneActors.size() < 2) {
				REX::WARN("[Anim] Sync: fewer than 2 anchorable solo graphs ({}) — nothing synced "
						  "(pass abAnchor=false for in-place clock sync)", sceneActors.size());
				return false;
			}
			PlaybackPlan plan;
			plan.SetWorldPlacementMode(WorldPlacementMode::kAnchorAndPin);
			plan.speed = groupSpeed;
			PlaybackPlan::Segment stage;
			stage.files = std::move(sceneFiles);
			plan.stages.push_back(std::move(stage));
			if (!PlaySynchronized(sceneActors, plan, 0)) {
				REX::WARN("[Anim] Sync: anchored promotion failed; actors left unsynced");
				return false;
			}
			REX::DEBUG("[Anim] Sync: {} graphs promoted to one anchored playback session (same-spot overlap at actor {:X})",
				sceneActors.size(), sceneActors.front()->formID);
			return true;
		}

		// abAnchor=false: clock-merge only; each actor stays at its own world position.
		std::shared_lock l{ stateLock };

		// Collect first so a group short of 2 isn't half-synced. Shared stateLock across both passes blocks
		// session (un)assignment, keeping the pass-1 session check valid.
		std::vector<std::shared_ptr<Graph>> targets;
		for (auto* actor : a_actors) {
			if (!actor) {
				continue;
			}
			auto iter = graphs.find(actor);
			if (iter == graphs.end()) {
				REX::DEBUG("[Anim] Sync: actor {:X} has no live graph — skipping", actor->formID);
				continue;
			}
			std::scoped_lock gl{ iter->second->stateLock };
			if (iter->second->participant.playbackSession) {
				REX::DEBUG("[Anim] Sync: actor {:X} is a synchronized-playback participant (already clock-synced) — skipping", actor->formID);
				continue;
			}
			targets.push_back(iter->second);
		}
		if (targets.size() < 2) {
			REX::WARN("[Anim] Sync: fewer than 2 playable solo graphs to sync ({})", targets.size());
			return false;
		}
		// The group lock is a leaf. Graphs jump to t=0 on their next sample; speed seeds from the first member.
		auto group = std::make_shared<SyncGroup>();
		{
			std::scoped_lock gl{ targets.front()->stateLock };
			if (const auto& sg = targets.front()->participant.syncGroup) {
				group->speed.store(sg->speed.load(std::memory_order_relaxed), std::memory_order_relaxed);
			}
		}
		for (auto& g : targets) {
			std::scoped_lock gl{ g->stateLock };
			g->participant.syncGroup = group;
		}
		REX::TRACE("[Anim] Sync: {} graphs frame-locked on one shared clock", targets.size());
		return true;
	}

	bool GraphManager::PlaySequence(RE::Actor* a_actor, const std::vector<std::string>& a_files, const std::vector<std::string>& a_animIds, const std::vector<int32_t>& a_loops, const std::vector<float>& a_blends, bool a_loopWhole)
	{
		if (!a_actor) {
			return false;
		}
		if (a_files.empty() || a_files.size() != a_animIds.size() || a_files.size() != a_loops.size() || a_files.size() != a_blends.size()) {
			REX::WARN("[Anim] PlaySequence: files/animIds/loops/blends must be non-empty and equal length ({}/{}/{}/{})",
				a_files.size(), a_animIds.size(), a_loops.size(), a_blends.size());
			return false;
		}
		PlaybackPlan plan;
		plan.loopWhole = a_loopWhole;
		plan.SetWorldPlacementMode(WorldPlacementMode::kFollowActor);
		for (size_t i = 0; i < a_files.size(); i++) {
			PlaybackPlan::Segment stage;
			stage.files = { a_files[i] };
			stage.animIds = { a_animIds[i] };
			stage.loops = a_loops[i];
			stage.timer = 0.0f;
			stage.blendIn = a_blends[i];
			plan.stages.push_back(std::move(stage));
		}
		const std::vector<RE::Actor*> actors{ a_actor };
		return PlaySynchronized(actors, plan, 0);
	}

	void GraphManager::StopPlaybackLocked(PlaybackSession* a_session, std::vector<std::function<void()>>& a_deferred,
		const std::vector<RE::Actor*>* a_incomingCast)
	{
		auto sceneIter = std::find_if(playbackSessions.begin(), playbackSessions.end(),
			[&](const std::shared_ptr<PlaybackSession>& s) { return s.get() == a_session; });
		if (sceneIter == playbackSessions.end()) {
			return;
		}

		const bool anchored = (*sceneIter)->anchored;
		const bool restoreTransforms = (*sceneIter)->restoreParticipantTransforms;
		const auto originalTransforms = (*sceneIter)->originalTransforms;

		auto& participants = (*sceneIter)->participants;
		for (std::size_t participantIndex = 0; participantIndex < participants.size(); participantIndex++) {
			auto& p = participants[participantIndex];
			std::uint64_t stoppedRevision = 0;
			float blendDuration = 0.0f;
			{
				// Graph stays mapped and fades; the update hook queues removal once the ramp elapses.
				std::scoped_lock gl{ p->stateLock };
				p->DetachAndFadeOut();
				stoppedRevision = p->layer.playbackRevision;
				blendDuration = p->layer.blendDuration;
			}
			REX::DEBUG("[Anim] session-end detach: actor {:X} — playback session cleared, fade-out begun (blendDur {:.2f}s)",
				p->target ? p->target->formID : 0, blendDuration);
			// Skip guaranteed-no-op teardown tasks for participants immediately claimed by a replacement session.
			const bool replacedNow = a_incomingCast && p->target &&
				std::ranges::find(*a_incomingCast, static_cast<RE::Actor*>(p->target.get())) != a_incomingCast->end();
			// Revert kAnimationDriven via the direct bit reset (game thread). MovementControllerNPC::SetMotionDriven
			// (REL 135315) is mis-bound on this build; don't call it.
			if (anchored && p->target && !p->IsFirstPerson() && !replacedNow) {
				RE::NiPointer<RE::Actor> keepAlive{ static_cast<RE::Actor*>(p->target.get()) };
				const auto stoppedGraph = p;
				const PlaybackId stoppedPlayback = (*sceneIter)->playbackId;
				const std::uint64_t worldEpoch = (*sceneIter)->worldEpoch;
				const bool restoreTransform = restoreTransforms && participantIndex < originalTransforms.size();
				const auto originalTransform = restoreTransform ?
				                                   originalTransforms[participantIndex] :
				                                   std::pair<RE::NiPoint3, float>{};
				a_deferred.emplace_back([keepAlive, stoppedGraph, stoppedPlayback, stoppedRevision, worldEpoch, restoreTransform, originalTransform]() {
					auto& gm = GetSingleton();
					if (gm._worldEpoch.load(std::memory_order_acquire) != worldEpoch) {
						return;
					}
					bool applyTransformRestore = restoreTransform;
					{
						std::shared_lock l{ gm.stateLock };
						if (const auto it = gm.graphs.find(keepAlive.get()); it != gm.graphs.end()) {
							std::scoped_lock gl{ it->second->stateLock };
							if (it->second->participant.playbackSession &&
								it->second->participant.playbackSession->playbackId != stoppedPlayback) {
								return;  // a replacement session owns the movement mode
							}
							if (applyTransformRestore &&
								(it->second != stoppedGraph || it->second->layer.playbackRevision != stoppedRevision)) {
								// A replacement solo playback owns the actor: clear the flag but skip the stale teleport.
								applyTransformRestore = false;
							}
						}
					}
					keepAlive->boolFlags2.reset(RE::Actor::BOOL_FLAGS2::kAnimationDriven);
					if (applyTransformRestore) {
						ApplyActorTransform(*keepAlive, originalTransform.first, originalTransform.second);
						REX::TRACE("[Anim] session-end restore: actor {:X} -> ({:.1f},{:.1f},{:.1f}) heading {:.2f}",
							keepAlive->formID, originalTransform.first.x, originalTransform.first.y,
							originalTransform.first.z, originalTransform.second);
					}
				});
			}
		}
		playbackSessions.erase(sceneIter);

		REX::DEBUG("[Anim] stopped synchronized playback session");
	}

	void GraphManager::HandlePlaybackEndOnGameThread(std::shared_ptr<PlaybackSession> a_session)
	{
		if (!a_session) {
			return;
		}
		// A SetSegment since the claim revived the session; don't kill it with this stale completion.
		if (!a_session->ended.load(std::memory_order_relaxed)) {
			REX::DEBUG("[Anim] playback-session end: session was revived meanwhile — not stopping");
			return;
		}
		if (_worldEpoch.load(std::memory_order_acquire) != a_session->worldEpoch) {
			return;
		}

		// The sink gets first refusal; no manager lock is held, so it may call PlaySynchronized/StopScene.
		bool handled = false;
		if (const auto sink = GetPlaybackSink(a_session->playbackSinkId); sink && sink->autoEnd) {
			std::vector<RE::Actor*> actors;
			for (const auto& p : a_session->participants) {
				if (p && p->target) {
					actors.push_back(static_cast<RE::Actor*>(p->target.get()));
				}
			}
			handled = sink->autoEnd(a_session->playbackId, actors,
				a_session->endReason.load(std::memory_order_relaxed));
		}
		if (!handled) {
			StopPlaybackByPtr(a_session.get());
		}
	}

	void GraphManager::MaintenanceTick()
	{
		if (g_compose.Listening()) {
			g_playerModel.store(PlayerModel(RE::PlayerCharacter::GetSingleton()), std::memory_order_release);
		}
		const auto activeActors = graphCount.load(std::memory_order_relaxed);
		OSF_PROFILE_GAUGE("Anim.Maint.ActiveActors", activeActors);
		if (activeActors == 0) {
			return;
		}
		// Menus/console freeze animation reports but not this beat; don't read that as a stall.
		if (Hooks::IsPlaybackPaused()) {
			_stallWatchdog.Pause();
			return;
		}

		// Re-assert kAnimationDriven after AI updates; save begin/end release it around serialization.
		if (!_saveWindow.load(std::memory_order_relaxed)) {
			OSF_PROFILE_SCOPE("Anim.Maint.AnimDrivenFlags");
			SetAnchoredNpcAnimationDriven(true);
		}

		constexpr std::int64_t kSceneStallMs = 1500;  // unticked this long while running = interrupted; well above any hitch

		const auto now = static_cast<std::int64_t>(Util::MonotonicMs());

		// Focus loss/loading can stop this beat too; the schedule re-arms a grace window after a gap.
		if (!_stallWatchdog.ShouldScan(now)) {
			return;
		}

		std::vector<std::shared_ptr<PlaybackSession>> stalled;
		{
			OSF_PROFILE_SCOPE("Anim.Maint.StallScan");
			OSF_PROFILE_LOCK(std::shared_lock, l, "Lock.GM.state.shared", stateLock);
			for (const auto& s : playbackSessions) {
				if (!s || s->ended.load(std::memory_order_relaxed) || s->endQueued.load(std::memory_order_relaxed)) {
					continue;
				}
				if (spdlog::should_log(spdlog::level::trace) && now - s->lastDiagnosticMs >= 1000) {
					s->lastDiagnosticMs = now;
					const auto diag = s->GetDiagnosticSnapshot(now);
					const std::int64_t stampMs = s->lastStampMs.load(std::memory_order_relaxed);
					const std::int64_t sampleAge = now - s->lastAdvanceMs.load(std::memory_order_relaxed);
					const std::int64_t stampAge = stampMs > 0 ? now - stampMs : -1;
					REX::TRACE("[Anim] playback-session heartbeat playback={} id='{}' segment={} time={:.3f} speed={:.2f} sampleAge={}ms stampAge={}ms owner={:X} ownerAge={}ms cast={}",
						s->playbackId, s->animId, diag.stage, diag.time, s->speed.load(std::memory_order_relaxed),
						sampleAge, stampAge, reinterpret_cast<std::uintptr_t>(diag.owner), diag.ownerAgeMs, s->participants.size());
				}
				const std::int64_t lastAdv = s->lastAdvanceMs.load(std::memory_order_relaxed);
				if (lastAdv != 0 && now - lastAdv > kSceneStallMs) {
					stalled.push_back(s);
				}
			}
		}
		for (auto& s : stalled) {
			// A participant may have resumed or finished since the scan. Publish any last marks
			// before the interruption through the same ordered queue as a normal completion.
			if (s->InterruptIfStalled(now, kSceneStallMs)) {
				REX::WARN("[Anim] playback session stalled {}ms (engine stopped ticking it — actor unloaded / AI-disabled / interrupted) — ending it as interrupted",
					now - s->lastAdvanceMs.load(std::memory_order_relaxed));
				QueuePlaybackEvents(*s);
			}
		}

		// Stranded-graph sweep: a detached graph whose actor stopped updating never finishes its fade, so it
		// pins the REFR and keeps graphCount > 0. Collect under the shared lock, remove outside it.
		std::vector<RE::NiPointer<RE::TESObjectREFR>> strandedGraphs;
		{
			OSF_PROFILE_SCOPE("Anim.Maint.StrandedSweep");
			OSF_PROFILE_LOCK(std::shared_lock, l, "Lock.GM.state.shared", stateLock);
			for (auto& [refr, g] : graphs) {
				std::scoped_lock gl{ g->stateLock };
				if (g->participant.playbackSession || g->layer.removalQueued) {
					continue;  // session graphs belong to the stall watchdog; queued ones are already leaving
				}
				if (g->IsStranded(now)) {
					g->layer.removalQueued = true;
					strandedGraphs.emplace_back(g->target);
				}
			}
		}
		for (auto& refr : strandedGraphs) {
			REX::DEBUG("[Anim] stranded-graph sweep: actor {:X} stopped updating — removing",
				refr ? refr->formID : 0);
			RemoveFadedGraph(refr.get());
		}
	}

	void GraphManager::QueuePlaybackEvents(PlaybackSession& a_session)
	{
		a_session.PublishFrameEvents([&](PlaybackSession::FrameEvents events) {
			if (!events.end && events.nextStage < 0 && !a_session.playbackSinkId) return;
			auto session = a_session.shared_from_this();
			std::vector<std::function<void()>> tasks;
			if (!events.marks.empty() && session->playbackSinkId) {
				tasks.emplace_back([session, marks = std::move(events.marks)] {
					auto& gm = GetSingleton();
					if (gm._worldEpoch.load(std::memory_order_acquire) != session->worldEpoch) return;
					const auto sink = gm.GetPlaybackSink(session->playbackSinkId);
					if (!sink || !sink->timedMarks) return;
					// The published session owns its participant graphs and their immutable actor pins.
					std::vector<RE::Actor*> actors;
					actors.reserve(session->participants.size());
					for (const auto& graph : session->participants) {
						if (graph && graph->target) actors.push_back(static_cast<RE::Actor*>(graph->target.get()));
					}
					sink->timedMarks(session->playbackId, actors, marks);
				});
			}
			if (events.nextStage >= 0 || events.end) {
				tasks.emplace_back([session, stage = events.nextStage, end = events.end, revision = events.stageRevision] {
					auto& gm = GetSingleton();
					if (gm._worldEpoch.load(std::memory_order_acquire) != session->worldEpoch ||
						session->GetPlaybackSnapshot().stageRevision != revision) return;
					if (end) {
						gm.HandlePlaybackEndOnGameThread(session);
					} else if (session->pendingSegment.load(std::memory_order_relaxed) == stage) {
						const auto sink = gm.GetPlaybackSink(session->playbackSinkId);
						if (!sink || !sink->prepareStage || !sink->prepareStage(session->playbackId, stage, true))
							gm.StopPlaybackByPtr(session.get());
					}
				});
			}
			Util::NativeMainThreadQueue::PostBatch(std::move(tasks));
		});
	}

	void GraphManager::QueueFadeRemovalIfDone(Graph& a_graph)
	{
		// Hook holds shared stateLock + graph stateLock; RemoveFadedGraph re-checks in case of a replay.
		if (a_graph.participant.playbackSession || !a_graph.IsFadedOut() || a_graph.layer.removalQueued) {
			return;
		}
		a_graph.layer.removalQueued = true;
		REX::DEBUG("[Anim] fade-removal QUEUED for actor {:X}", a_graph.target ? a_graph.target->formID : 0);
		RE::NiPointer<RE::TESObjectREFR> keepAlive{ a_graph.target };
		const auto                       worldEpoch = _worldEpoch.load(std::memory_order_acquire);
		Util::NativeMainThreadQueue::Post([keepAlive, worldEpoch]() {
			auto& gm = GetSingleton();
			if (gm._worldEpoch.load(std::memory_order_acquire) != worldEpoch) {
				return;
			}
			gm.RemoveFadedGraph(keepAlive.get());
		});
	}

	void GraphManager::Hook_AnimGraphUpdate(void* a_this, RE::BSAnimationUpdateData* a_updateData)
	{
		// Run the engine graph first; our sampling follows its evaluation.
		Hooks::CallOriginalAnimUpdate(a_this, a_updateData);

		if (!a_updateData) {
			return;
		}
		auto& gm = GetSingleton();
		const auto activeGraphCount = gm.graphCount.load(std::memory_order_relaxed);

		if (activeGraphCount == 0) {
			return;
		}

		auto* animMgr = static_cast<RE::AnimationManager*>(a_this);
		RE::TESObjectREFR* refr = animMgr ? animMgr->GetTargetReference() : nullptr;
		if (!refr) {
			return;
		}

		// Every animated actor's update lands here (about 7 per frame each) while any graph exists.
		OSF_PROFILE_SCOPE("Anim.GraphUpdate");
		OSF_PROFILE_LOCK(std::shared_lock, l, "Lock.GM.state.shared", gm.stateLock);
		auto iter = gm.graphs.find(refr);
		if (iter == gm.graphs.end()) {
			OSF_PROFILE_COUNTER("Anim.GraphUpdate.Miss", 1);
			return;
		}
		OSF_PROFILE_COUNTER("Anim.GraphUpdate.Hit", 1);
		// Shared stateLock pins the map entry; bind by reference to skip a refcount RMW on this hot path.
		auto& g = iter->second;

		OSF_PROFILE_LOCK(std::unique_lock, gl, "Lock.Graph.state", g->stateLock);
		if (refr == static_cast<RE::TESObjectREFR*>(RE::PlayerCharacter::GetSingleton())) {
			const auto targetSkeleton = g->rig.targetSkeleton.load(std::memory_order_relaxed);
			const auto expectedRoot = Util::ResolveActor3D(refr, targetSkeleton);
			const auto* updateRoot = static_cast<const RE::NiAVObject*>(animMgr->rootNode);
			if (targetSkeleton == SkeletonTarget::kFirstPerson) {
				if (!expectedRoot || updateRoot != expectedRoot.get()) {
					OSF_PROFILE_COUNTER("Anim.FirstPersonUpdate.MissingViewmodel", !expectedRoot);
					OSF_PROFILE_COUNTER("Anim.FirstPersonUpdate.MissingManagerRoot", !updateRoot);
					OSF_PROFILE_COUNTER("Anim.FirstPersonUpdate.BodyManager",
						updateRoot && updateRoot == Util::ResolveActor3D(refr, SkeletonTarget::kThirdPerson).get());
					return;
				}
			} else if (expectedRoot && updateRoot && updateRoot != expectedRoot.get()) {
				return;
			}
		}
		{
			OSF_PROFILE_SCOPE("Anim.GraphUpdate.Sample");
			g->Sample(Hooks::PlaybackDelta(*a_updateData), a_this);
			if (g->IsFirstPerson()) {
				gm.activeFirstPersonFadeNode.store(g->FadeStampTarget(), std::memory_order_relaxed);
			}
		}

		// Publish earned marks and their scene boundary in clock order across participant jobs.
		{
			OSF_PROFILE_SCOPE("Anim.GraphUpdate.Queue");
			if (auto* session = g->participant.playbackSession) gm.QueuePlaybackEvents(*session);
			gm.QueueFadeRemovalIfDone(*g);
		}
	}

	uint64_t GraphManager::Hook_ModelNodeUpdate(
		RE::BGSModelNode* a_this, void* a_parentTransform, void* a_updateData, void* a_outputTransform)
	{
		if (auto drive = g_locomotion.load(std::memory_order_acquire)) {
			return drive(a_this, a_parentTransform, a_updateData, a_outputTransform, &ComposeModel);
		}
		return ComposeModel(a_this, a_parentTransform, a_updateData, a_outputTransform, nullptr);
	}

	uint64_t GraphManager::ComposeModel(
		RE::BGSModelNode* a_this, void* a_parentTransform, void* a_updateData, void* a_outputTransform,
		const Compose::FinalLayer* a_finalLayer)
	{
		std::shared_ptr<Graph> contactGraph;
		RE::TESObjectREFR* contactOwner = nullptr;
		Graph::ComposeContactState contactState;
		{
			// Stamp right before the engine's compose+commit; managed graph counts are small, so scan linearly.
			auto& gm = GetSingleton();
			if (Hooks::NeedsModelNodeCompose(gm.graphCount.load(std::memory_order_relaxed),
					gm.activeFirstPersonFadeNode.load(std::memory_order_relaxed) != nullptr)) {
				// Every skeleton composed in the loaded area pays this while any graph exists.
				OSF_PROFILE_SCOPE("Anim.Compose");
				OSF_PROFILE_LOCK(std::shared_lock, l, "Lock.GM.state.shared", gm.stateLock);
				if (!gm.graphs.empty()) {
					for (auto& [refr, g] : gm.graphs) {
						if (g->FadeStampTarget() != nullptr) {
							continue;  // 1P NiNode skeletons are stamped by Hook_FadeNodeUpdate
						}
						// Atomic compare, then verify under the graph lock. With no published target, ResolveAndBind accepts
						// only this graph's current node, so the first compose after a 3D rebuild stamps immediately.
						const auto* publishedTarget = g->StampTarget();
						if (publishedTarget == a_this || publishedTarget == nullptr) {
							OSF_PROFILE_LOCK(std::unique_lock, gl, "Lock.Graph.state", g->stateLock);
							bool recovered = false;
							if (g->StampTarget() != a_this) {
								// An unbound graph tries every skeleton composed in the world until it rebinds.
								if (!OSF_PROFILE_CALL("Anim.Compose.RecoveryBind", g->ResolveAndBind(a_this))) {
									continue;
								}
								recovered = true;
							}
							if (recovered) {
								REX::TRACE("[Anim] compose recovered rig binding — actor {:08X}, modelNode {}",
									refr ? refr->formID : 0, static_cast<const void*>(a_this));
							}
							bool stamped = false;
							{
								OSF_PROFILE_SCOPE("Anim.Compose.StampPose");
								if (g->IsFirstPerson()) {
									OSF_PROFILE_SCOPE("Anim.Stamp.FirstPerson");
									stamped = g->StampPose(a_this);
									OSF_PROFILE_COUNTER("Anim.FirstPersonPoseApplied", stamped ? 1 : 0);
								} else {
									stamped = g->StampPose(a_this);
								}
							}
							if (g->participant.playbackSession && spdlog::should_log(spdlog::level::trace)) {
								g->participant.playbackSession->lastStampMs.store(
									static_cast<std::int64_t>(Util::MonotonicMs()), std::memory_order_relaxed);
							}
							// Pin the compose root (a_parentTransform = &fadeNode->local, NiTransform). Overriding the compose
							// input pins the rendered skeleton without fighting physics (capsules sit ~0.3 m off).
							// First-person viewmodels stay camera-attached and never pin to a world anchor.
							if (!g->IsFirstPerson()) {
								RE::NiPoint3 pinWorld{}, logicalWorld{};
								bool doPin = false;
								// Radians; only known for session participants (solo anchors keep no heading).
								float pinHeading = 0.0f;
								bool hasPinHeading = false;
								if (auto* session = g->participant.playbackSession;
									session && session->anchored && g->participant.participantIndex >= 0) {
									const auto basePlacement = g->EffectiveScenePlacement();
									logicalWorld = PlacementToWorld(session->anchorPos, session->anchorHeading, basePlacement);
									auto placement = basePlacement;
									g->PrepareComposeContact(*a_this, stamped, a_parentTransform != nullptr, placement, contactState);
									if (contactState.active) {
										contactGraph = g;
										contactOwner = refr;
									}
									pinWorld = PlacementToWorld(session->anchorPos, session->anchorHeading, placement);
									pinHeading = session->anchorHeading + basePlacement.heading;
									hasPinHeading = true;
									doPin = true;
								} else if (!g->participant.playbackSession && g->participant.hasAnchor &&
									g->participant.rootMode != RootMode::kFollow) {
									pinWorld = logicalWorld = g->participant.anchorPos;
									doPin = true;
								}
								if (doPin && a_parentTransform) {
									OSF_PROFILE_SCOPE("Anim.Compose.RootPin");
									Hooks::ApplyComposeRootPin(a_parentTransform, *refr, pinWorld, logicalWorld, hasPinHeading, pinHeading);
									if (hasPinHeading) {
										g->ApplyComposeContact(*a_this, *static_cast<const RE::NiTransform*>(a_parentTransform),
											logicalWorld, stamped, contactState);
										if (contactState.active && !contactGraph) {
											contactGraph = g;
											contactOwner = refr;
										}
									}
								}
							}
							break;
						}
					}
				}
			}
		}

		// This is deliberately outside the graph-count gate and both locks.
		// Locomotion already verified its player's live root. Standalone Animation
		// also needs to drive subscribers when there is no clip or graph at all.
		RE::PlayerCharacter* player = nullptr;
		if (!a_finalLayer && g_compose.Listening() && a_this &&
			a_this == g_playerModel.load(std::memory_order_acquire)) {
			auto* candidate = RE::PlayerCharacter::GetSingleton();
			if (PlayerModel(candidate) == a_this) player = candidate;
		}
		const auto result = g_compose.Compose(a_this, player, a_parentTransform, a_finalLayer, [&] {
			return Hooks::CallOriginalModelNodeUpdate(a_this, a_parentTransform, a_updateData, a_outputTransform);
		});
		if (contactGraph) {
			auto& gm = GetSingleton();
			std::shared_lock mapLock(gm.stateLock);
			// The composed world buffer retains the displayed pivot. Restore only our exact input
			// write, including after an intervening stop/rebind, so an unanimated joint cannot drift.
			std::scoped_lock graphLock(contactGraph->stateLock);
			const auto found = gm.graphs.find(contactOwner);
			const bool stillOwned = found != gm.graphs.end() && found->second == contactGraph;
			contactGraph->FinishComposeContact(*a_this, stillOwned, contactState);
		}
		return result;
	}

	void* GraphManager::Hook_FadeNodeUpdate(RE::BSFadeNode* a_this, RE::NiUpdateData* a_updateData, bool a_selected)
	{
		auto& gm = GetSingleton();
		if (gm.firstPersonGraphCount.load(std::memory_order_relaxed) > 0 && a_this && !a_this->bgsModelNode) {
			// Fast reject foreign world/prop BSFadeNodes in one pointer compare before calling Get3D(true).
			const auto* published = gm.activeFirstPersonFadeNode.load(std::memory_order_relaxed);
			if (published == a_this || published == nullptr) {
				auto* player = RE::PlayerCharacter::GetSingleton();
				const auto fpRoot = player
					? Util::ResolveActor3D(player, SkeletonTarget::kFirstPerson)
					: RE::NiPointer<RE::NiAVObject>{};
				if (fpRoot.get() == static_cast<const RE::NiAVObject*>(a_this)) {
					OSF_PROFILE_SCOPE("Anim.Compose1P");
					OSF_PROFILE_LOCK(std::shared_lock, l, "Lock.GM.state.shared", gm.stateLock);
					if (auto iter = gm.graphs.find(static_cast<RE::TESObjectREFR*>(player));
						iter != gm.graphs.end() && iter->second && iter->second->IsFirstPerson()) {
						auto& g = iter->second;
						OSF_PROFILE_LOCK(std::unique_lock, gl, "Lock.Graph.state", g->stateLock);
						if (g->FadeStampTarget() == a_this || g->BindFadeNode(a_this)) {
							gm.activeFirstPersonFadeNode.store(a_this, std::memory_order_relaxed);
							if (g->StampNodePose(a_this, /*a_rootVerified*/ true) &&
								g->participant.playbackSession && spdlog::should_log(spdlog::level::trace)) {
								g->participant.playbackSession->lastStampMs.store(
									static_cast<std::int64_t>(Util::MonotonicMs()), std::memory_order_relaxed);
							}
						}
					}
				}
			}
		}
		return Hooks::CallOriginalFadeNodeUpdate(a_this, a_updateData, a_selected);
	}
}
