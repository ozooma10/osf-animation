#pragma once

#include "ActorState/Service.h"
#include "Preparation/EquipmentPlan.h"
#include "Input/InputTypes.h"
#include "Matchmaking/Matchmaker.h"
#include "Preparation/Coordinator.h"
#include "Props/PropService.h"
#include "Registry/ContentRegistry.h"
#include "Scene/AlignmentState.h"
#include "Scene/PreparationPolicy.h"
#include "Scene/SceneFoundation.h"
#include "Scene/TransitionCover.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>

namespace OSF::Camera
{
	enum class CameraMode : std::uint8_t;
}

namespace OSF::Animation
{
	class PreparedPlayback;
}

namespace OSF::Scene
{
	class SceneRuntime
	{
	public:
		static SceneRuntime& GetSingleton();

		// When set, every node anchors here instead of at participant[0].
		using AnchorOverride = WorldAnchor;

		struct StartOverrides
		{
			std::int32_t legacyStripMode = -1;  // Only schema-1 registered starts consult this override.
			std::optional<bool> playerInputLock;
			std::optional<bool> fade;
			std::optional<bool> sceneControls;     // false revokes OSF scene commands
			std::optional<std::string> camera;  // "none" = vanilla camera; when set, node cameras are suppressed
			std::optional<Animation::WorldPlacementMode> worldPlacement;
			float               loopScale = 1.0f;  // multiplies loop-driven (loops>0) stages only, floored
			std::optional<float> speed;
			std::optional<float> blendIn;
			RE::TESObjectREFR* anchorRef = nullptr;  // borrowed until Start pins it
			WorldAnchor anchorBase;  // rendered ref transform before the definition offset
		};

		void               RegisterWithGraphManager();
		Preparation::Token RegisterPreparer(Preparation::Provider);
		bool               UnregisterPreparer(Preparation::Token);
		bool               PlanEquipment(Preparation::Token attempt, Preparation::Token provider, const API::ActorEquipmentRequest&);
		std::span<const API::PreparedEquipmentResult> EquipmentResults(Preparation::Token attempt, Preparation::Token provider);
		bool               PreparationFailure(Preparation::Token attempt, Preparation::Token provider, std::string_view reason);
		bool ReadPreparationState(std::int32_t scene, bool& pending, std::uint64_t& cover, std::string* reason);
		std::string        ReadPreparation(std::int32_t scene);
		bool               OnPlaybackStage(Animation::PlaybackId, std::int32_t stage, bool automatic);

		// Game thread. If no auto-edge matches, the scene completes. False if not a runtime scene.
		bool OnGraphAutoEnd(Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_participants,
			Animation::PlaybackEndReason a_reason);

		// Game thread. Same-tick lane order: action -> camera -> sound -> cue; a cue then takes the
		// first matching trigger:<id> edge.
		void OnTimedMarks(Animation::PlaybackId a_playbackId, const std::vector<RE::Actor*>& a_participants,
			const std::vector<Animation::FiredMark>& a_marks);

		// Distinct from PlaybackEndReason, which is the Layer-A condition behind an auto-end.
		enum class TerminationCause : std::uint8_t
		{
			kCompleted,
			kCancelled,
			kInterrupted
		};

		bool Stop(std::int32_t a_scene);
		bool StopWithCause(std::int32_t a_scene, TerminationCause a_cause);
		bool StopForActor(RE::Actor* a_actor);
		bool SetSpeed(std::int32_t a_scene, float a_speed);
		bool SetSpeedRamped(std::int32_t a_scene, float a_targetSpeed, float a_durationSec);
		float GetSpeed(std::int32_t a_scene);
		bool TogglePause(std::int32_t a_scene);
		// Game thread. Caller policy for every node; retained across transitions.
		bool SetAutoAdvance(std::int32_t a_scene, bool a_enabled);
		bool GetAutoAdvance(std::int32_t a_scene);
		bool SetControlCapabilities(std::int32_t a_scene, std::uint32_t a_capabilities, bool a_locked);
		bool SetAlignment(std::int32_t a_scene, std::string_view a_role, const Alignment::Delta& a_delta);
		std::optional<Alignment::Delta> GetAlignment(std::int32_t a_scene, std::string_view a_role);
		bool SaveAlignment(std::int32_t a_scene);
		void AlignmentInput(std::int32_t a_scene, Input::Verb a_verb);
		bool AcceptInput(const Input::Grant& a_grant, Input::Verb a_verb);

		struct ReplaceOptions
		{
			RE::TESObjectREFR* anchor = nullptr;
			std::optional<float> headingRad;
			std::int32_t stage = 0;
			bool covered = false;
			bool                 legacyPublication = false;  // translated 1.4 stage jumps retain their publication
			std::optional<float> blendIn;                    // overrides destination segment blend-in when set (>= 0)
			float                startTime = 0.0f;           // clip-local entry seconds (>= 0)
			std::optional<bool>  autoAdvance;                // updates session autoAdvance on commit when set
			bool                 globalLookup = false;       // bypass source publication pinning (dynamic caller follow-up)
		};
		bool Replace(std::int32_t a_scene, std::string_view a_id, const std::vector<std::string>& a_roles,
			const ReplaceOptions& a_options);
		// Game thread (safe while preparing/transitioning). Queues a one-shot follow-up destination
		// taken instead of ending the scene on the next terminal completion. Empty a_id clears it.
		bool SetFollowUp(std::int32_t a_scene, std::string_view a_id, const std::vector<std::string>& a_roles,
			const ReplaceOptions& a_options);
		// Verified frame. Re-runs preparation/equipment (optionally under fade cover) on the active node/stage
		// without restarting playback or emitting node lifecycle events.
		bool RefreshPreparation(std::int32_t a_scene, bool a_covered);
		// Matchmade handoff for the same cast. a_roles[i] constrains current participant i (GetParticipants order).
		// A non-null a_anchor replaces the retained anchor reference for both the match and the handoff.
		bool ReplaceByQuery(std::int32_t a_scene, const Matchmaking::TagQuery& a_query,
			const Matchmaking::RoleConstraints& a_roles = {}, RE::TESObjectREFR* a_anchor = nullptr,
			Matchmaking::AnchorMode a_mode = Matchmaking::AnchorMode::kAllow);

		// Starts a resolved node definition at a timeline stage. 0 = invalid node, cast, role binding, or stage.
		// Non-null a_roles reorders a_participants into role-declaration order via Matchmaking::BindSceneRoles.
		std::int32_t Start(const Registry::NodeRef& a_definition, std::int32_t a_startStage,
			const std::vector<RE::Actor*>& a_participants, const AnchorOverride& a_anchor = {},
			const StartOverrides& a_over = {}, const std::vector<std::string>* a_roles = nullptr);

		// a_plan must already be actor-aligned.
		std::int32_t StartFromPlan(const std::vector<RE::Actor*>& a_participants, Animation::PlaybackPlan a_plan,
			std::int32_t a_startStage, const AnchorOverride& a_anchor = {}, const StartOverrides& a_over = {});

		// Actual timeline segment in either a registered node or an ad-hoc plan.
		bool SetStage(std::int32_t a_scene, std::int32_t a_stage);

		// Published 1.4 nodes follow their default edge. Current nodes advance segments first.
		bool Advance(std::int32_t a_scene);
		// Whether a playback snapshot offers a next segment or an explicit edge in the Browser.
		bool CanAdvanceToNext(std::int32_t a_scene, Animation::PlaybackId a_playback,
			std::int32_t a_stage, std::int32_t a_stageCount);

		bool Navigate(std::int32_t a_scene, std::string_view a_edgeId);

		// Wheel emotes: any edge out of the current node ends the scene, so advance acts as cancel.
		void SetSingleStage(std::int32_t a_scene);
		bool IsSingleStage(std::int32_t a_scene);

		struct AdvanceEdgeInfo
		{
			std::string id;
			std::string label;  // labelKey if set, else the literal label
			std::string to;     // target node id, or "$end"
			bool isDefault = false;
		};
		// Named advance edges of the current node, read under one lock. Prefer this to iterating
		// EdgeCount/EdgeId/EdgeLabel, which re-read the slot per call and can straddle a transition.
		std::vector<AdvanceEdgeInfo> AdvanceEdges(std::int32_t a_scene);

		struct ControlStateSnapshot
		{
			std::string                  node;
			std::int32_t                 stage = -1;
			bool                         automatic = true;
			float                        speed = 1.0f;
			std::vector<AdvanceEdgeInfo> edges;
		};
		// Snapshot-consistent control state read under a single _lock acquisition.
		bool ReadControlState(std::int32_t a_scene, ControlStateSnapshot& a_out);

		struct PlaybackTimeSnapshot
		{
			std::int32_t stage = -1;
			float        time = 0.0f;
			float        duration = 0.0f;
			float        speed = 0.0f;
			std::int32_t loopIndex = 0;
		};
		bool ReadPlaybackTime(std::int32_t a_scene, PlaybackTimeSnapshot& a_out);

		// Advance edges of the current node. Sentinels: 0 / "" when invalid.
		std::int32_t EdgeCount(std::int32_t a_scene);
		std::string  EdgeId(std::int32_t a_scene, std::int32_t a_index);
		std::string  EdgeLabel(std::int32_t a_scene, std::int32_t a_index);

		// Sentinels: "" / -1 / 0 when invalid.
		bool         IsLive(std::int32_t a_scene);
		std::string  GetNode(std::int32_t a_scene);
		std::int32_t GetStage(std::int32_t a_scene);  // current timeline segment
		std::int32_t GetSceneForActor(RE::Actor* a_actor);

		// Role-declaration order. Recently ended scenes stay readable (bounded FIFO) for async callbacks.
		std::vector<RE::Actor*> GetParticipants(std::int32_t a_scene);

		struct ActiveScene
		{
			std::int32_t            handle = 0;
			std::string             node;
			std::vector<RE::Actor*> participants;
			Animation::PlaybackId   playbackId = 0;
		};

		// Live scenes only. Actor pointers are game-thread data.
		std::vector<ActiveScene> ListScenes();

		// Fires on node enter and scene end, on whichever thread drove it; the observer does its own thread hop.

		// Ledger-tracked, so every end path restores. a_slotMask = ARMO biped slot bits.
		bool HideEquipment(std::int32_t a_handle, RE::Actor* a_actor, std::uint32_t a_slotMask);
		bool RestoreHiddenEquipment(std::int32_t a_handle);

		// Verified frame. Ledger-tracked scene props; reattaching an existing prop id moves it.
		bool AttachSceneProp(std::int32_t a_handle, std::string_view a_prop, RE::Actor* a_actor,
			const Props::Source& a_source, const Props::Attachment& a_attachment,
			std::optional<Animation::SkeletonTarget> a_skeletonOverride = std::nullopt);
		// Verified frame. Empty a_prop destroys all props attached to the scene.
		bool DetachSceneProp(std::int32_t a_handle, std::string_view a_prop = {});

		// Game thread, SaveLoadEvent: serialize baseline equipment without consuming the scene ledger.
		void OnSaveBegin();
		void OnSaveEnd();

		// Frame drain only, once per frame: admits waiting transitions, advances the preparation
		// coordinator and drives transition covers.
		void TickPreparation();
		// Frame drain only, once per frame: advances active smooth speed ramps.
		void TickSpeedRamps();

		std::string LegacyEventNode(std::int32_t handle, std::string_view node);

		// Load teardown, via GraphManager::StopAll's clear handler.
		void Clear();

	private:
		// Undo ledger entries; replayed in reverse, once, on any termination.
		enum class Mechanism : std::uint8_t
		{
			kPlayerInputLock, // at most one scene holds the player
			kFade,
			kEquipment,
			kEquipItem,     // undo = unequip + remove-if-added
			kCamera,        // third-person camera lock
			kCameraState,   // free-fly / orbit state override
			kWeapon,
			kInputChannel,
			kProps
		};

		static constexpr std::string_view TerminationCauseName(TerminationCause a_cause) noexcept
		{
			switch (a_cause) {
			case TerminationCause::kCompleted: return "completed";
			case TerminationCause::kCancelled: return "cancelled";
			case TerminationCause::kInterrupted: return "interrupted";
			}
			return "interrupted";
		}

		struct ActiveProp
		{
			std::string     id;
			Props::Instance instance;
		};

		// Copy of slot fields for reads outside _lock.
		struct SlotView
		{
			std::string             node;
			std::vector<RE::Actor*> participants;
			Animation::PlaybackId   playbackId = 0;
			Registry::NodeRef      definition;
			bool                    cameraOverridden = false;
		};

		struct PreparedTransition;
		struct Slot
		{
			std::uint16_t           generation = 0;  // 0 = empty
			// Ended but not reclaimed: roster stays readable for the async SCENE_END dispatch while
			// actors count as free. FIFO-bounded.
			bool                    ended = false;
			// One transition at a time: ApplyTransition runs outside _lock, and overlapping triggers
			// (Papyrus advance vs auto-end) orphaned a graph and froze the player. Claimed under _lock.
			bool                    transitioning = false;
			bool                    ending = false;
			PendingStopLatch<TerminationCause> pendingStop{};
			struct FollowUpTarget
			{
				std::string                      nodeId;
				std::vector<std::string>         roles;
				ReplaceOptions                   options;
				RE::NiPointer<RE::TESObjectREFR> anchorPin;
			};
			PendingFollowUp<FollowUpTarget>    followUp{};
			ActorState::Handle                               equipmentScope{};
			std::shared_ptr<PreparedTransition>              preparation;
			std::shared_ptr<PreparedTransition>              cover;
			std::string                                      preparationResult, preparationError;
			std::vector<Preparation::Token> preparedProviders;
			TerminationCause        terminationCause = TerminationCause::kCompleted;
			std::string             node;
			std::vector<RE::Actor*> participants;
			// Keeps retained ended rosters from dangling if a ref unloads.
			std::vector<RE::NiPointer<RE::Actor>> retiredParticipantRefs;
			Animation::PlaybackId   playbackId = 0;
			Registry::NodeRef      definition;
			AnchorOverride          anchor;  // unset = anchor at participant[0]
			AnchorOverride          frozenAnchor;
			RE::NiPointer<RE::TESObjectREFR> anchorRef;
			WorldAnchor             anchorBase;
			ActorBaseline           baseline;
			Alignment::WorkingCopy  align;
			std::size_t             alignSelected = 0;
			bool                    alignFine = false;
			float                   loopScale = 1.0f;
			SceneSpeed              speed;
			SceneSpeedRamp          speedRamp;
			std::optional<Animation::WorldPlacementMode> worldPlacement;
			bool                    autoAdvance = true;
			bool                    singleStage = false;
			std::optional<bool>          playerInputLockOverride, sceneControlsOverride;
			std::optional<std::uint32_t> sceneControlCapabilitiesOverride;
			std::optional<bool>          sceneControlLockedOverride;
			bool                    cameraOverridden = false;  // authored node cameras stand down
			std::vector<Mechanism>  ledger;  // at most one entry per Mechanism
			std::vector<RE::Actor*> sheathedWeapon;
			// Destroyed before SCENE_END dispatch.
			std::vector<ActiveProp> props;
			Input::Grant            grant;
			std::uint64_t           grantRevision = 0;

			// Returns true if inserted (absent before). Caller holds _lock.
			bool AddLedger(Mechanism a_mech)
			{
				if (std::find(ledger.begin(), ledger.end(), a_mech) != ledger.end()) {
					return false;
				}
				ledger.push_back(a_mech);
				return true;
			}

			[[nodiscard]] SlotView MakeView() const
			{
				return { node, participants, playbackId, definition, cameraOverridden };
			}
		};

		bool AdmitTransition(std::int32_t, std::string_view, const std::vector<std::string>&,
			const ReplaceOptions&, TransitionOrigin, const SlotView* a_expected = nullptr);

		struct PreparedTransition
		{
			Preparation::Context                                           context;
			SlotView                                                       old;
			Registry::NodeRef                                             target;
			std::vector<RE::Actor*>                                        cast;
			std::vector<RE::NiPointer<RE::Actor>>                          pins;
			StartOverrides                                                 overrides;
			float                                                          startTime = 0.0f;
			std::optional<bool>                                            autoAdvanceOverride;
			WorldAnchor                                                    anchor, anchorBase;
			RE::NiPointer<RE::TESObjectREFR>                               anchorRef;
			std::optional<Animation::PlaybackPlan>                         plan;      // caller-supplied (ad hoc)
			std::optional<Animation::PlaybackPlan>                         nodePlan;  // built by clip warm-up for PreparePlayback
			std::shared_ptr<Animation::PreparedPlayback>                  playback;
			// Cold destination clips decoding on the clip worker; null once nothing is pending.
			std::shared_ptr<const std::atomic<bool>>                       clipsWarm;
			bool                                                           clipsRequested{};
			std::uint64_t                                                  clipsWarmUntil{};
			std::string                                                    failureReason;
			std::atomic<bool>                                              automatic{}, cancelled{}, reset{}, interrupted{}, timedOut{};
			std::optional<TerminationCause>                                cancelCause;
			bool                                                           defaults{}, exitFired{}, committed{}, sourceHeld{};
			bool                                                           playerInputLock{ true }, fade{};
			Animation::PlaybackId                                          published{};
			bool covered{}, coverReleased{};
			std::uint64_t coverToken{};
			TransitionCover coverState;
            std::map<std::uint32_t, ActorState::Revision> validatedRevisions;
			std::vector<ActorState::Store::Change>                         changes;
			std::map<Preparation::Token, Preparation::EquipmentPlan> equipment;
			std::vector<Preparation::Token> providers;
		};
		bool                                                              QueuePreparation(const std::shared_ptr<PreparedTransition>&);
		// True while the transition still waits (save window, cover closing, clips warming).
		bool                                                              StartPreparation(const std::shared_ptr<PreparedTransition>&);
		bool                                                              PreparationValid(const std::shared_ptr<PreparedTransition>&);
		bool                                                              BuildPreparationPlan(const std::shared_ptr<PreparedTransition>&);
		bool                                                              CommitPreparation(const std::shared_ptr<PreparedTransition>&);
		void                                                              FinishPreparation(const std::shared_ptr<PreparedTransition>&, Preparation::Outcome, bool applied);
		// True while the cover stays up.
		bool                                                              PollCover(const std::shared_ptr<PreparedTransition>&);
		void                                                              ReleaseCover(const std::shared_ptr<PreparedTransition>&);
		void                                                              ResetPreparation();
		static bool                                                       PreparedEquipmentAction(Registry::ActionKind);
		static bool                                                       HasPlayer(const std::vector<RE::Actor*>& a_participants);
		static std::optional<std::size_t>                                 FindRoleIndex(const Registry::NodeDef* a_def, std::string_view a_role) noexcept;
		static bool                                                       IsNamedAdvanceEdge(const Registry::SceneEdge& a_edge) noexcept;
		static std::string                                                EdgeDisplayLabel(const Registry::SceneEdge& a_edge);
		static const Registry::SceneEdge*                                 FindNamedAdvanceEdge(const Registry::NodeDef& a_node, std::int32_t a_index) noexcept;
		static std::int32_t                                               FindLegacyStageIndex(const Registry::NodeDef* a_def, std::string_view a_node) noexcept;
		static bool                                                       LifecycleValidLocked(const Slot* a_slot, std::string_view a_node, bool a_enter);
		bool                                                              LifecycleValid(std::int32_t a_handle, std::string_view a_node, bool a_enter);
		// Attempt and cover deadlines run on active frame time, which stands still for a save window.
		static std::uint64_t                                              PreparationNow() { return Util::FrameTime::Get().ActiveNow(); }
		Preparation::Coordinator                                          _preparers{ [] { return PreparationNow(); } };
		std::map<Preparation::Token, std::shared_ptr<PreparedTransition>> _preparations;
		// Frame drain only; TickPreparation visits both once per frame.
		std::vector<std::shared_ptr<PreparedTransition>>                  _starting, _covers;
		std::atomic<bool>                    _preparationSaving{};

		// token = (generation << 16) | slot; generation >= 1 keeps tokens nonzero.
		static std::int32_t MakeToken(std::uint16_t a_gen, std::uint16_t a_slot)
		{
			return (static_cast<std::int32_t>(a_gen) << 16) | a_slot;
		}

		// Caller holds _lock. Ended slots resolve only with a_includeEnded (roster reads).
		Slot* Resolve(std::int32_t a_handle, bool a_includeEnded = false);

		// Exclusivity-checked; doesn't play or fire. 0 = table full or an actor is busy.
		std::int32_t MintSlot(std::string_view a_node, const std::vector<RE::Actor*>& a_participants);

		// Marks the slot ended (no events), freeing its actors; also rollback for a failed start. Takes _lock.
		void ReleaseSlot(std::int32_t a_handle);

		// Caller holds _lock. Single source of the one-actor-one-scene invariant.
		Slot* FindSlotForActor(RE::Actor* a_actor, std::int32_t* a_token);
		// Caller holds _lock. Exact playback match, so a deferred callback can't bind to a replacement scene.
		Slot* FindSlotForPlayback(Animation::PlaybackId a_playbackId, std::int32_t* a_token);

		// Takes _lock. False if the handle is stale.
		bool SnapshotSlot(std::int32_t a_handle, SlotView& a_out);

		// Shared slot initialization + preparation enqueue for registered and ad-hoc starts.
		std::int32_t QueueStartSlot(std::string_view a_node, std::int32_t a_startStage,
			const std::vector<RE::Actor*>& a_participants, const Registry::NodeRef& a_definition,
			std::optional<Animation::PlaybackPlan> a_plan, const AnchorOverride& a_anchor,
			const StartOverrides& a_over, float a_defaultSpeed, bool a_playerInputLock, bool a_fade,
			std::optional<Animation::WorldPlacementMode> a_worldPlacement);

		// The functions below that dispatch or enter the VM must be called outside _lock.
		void Fire(std::int32_t a_handle, std::int32_t a_event, std::string_view a_node, std::string_view a_trackPosition,
			std::string_view a_edge = {});

		// A non-empty a_role sets the event's role and its bound actor.
		void DispatchCue(std::int32_t a_handle, std::string_view a_node, std::string_view a_cue,
			std::string_view a_role, std::string_view a_trackPosition, float a_time, std::uint64_t a_detectedNs = 0, bool a_nativeOnly = false);

		// Enter/exit tracks in lane order (action -> camera -> sound -> cue) from one snapshot.
		void DispatchLifecycleTracks(std::int32_t a_handle, std::string_view a_node, bool a_enter);

		// The role selects voice channel, gender substitution, subtitle speaker, and emitter.
		void PlaySound(std::int32_t a_handle, std::string_view a_spec, std::string_view a_role,
			Registry::SoundEmitter a_emitter);

		// a_distance (> 0) seeds the zoom pull-back for thirdperson_hold only.
		void RunCamera(std::int32_t a_handle, Registry::CameraState a_state, bool a_hasPlayer, float a_distance = 0.0f);

		// Built-in osf.* actions run directly; others emit EVENT_ACTION. May take _lock.
		void RunAction(std::int32_t a_handle, std::string_view a_node, const Registry::ActionEntry& a_action,
			std::string_view a_trackPosition, bool a_hasPlayer);

		void DispatchAction(std::int32_t a_handle, std::string_view a_node, std::string_view a_type,
			std::string_view a_role, std::string_view a_trackPosition);

		// All idempotent. ReplayLedger runs from the single SCENE_END point, covering every end path.
		void RecordMechanism(std::int32_t a_handle, Mechanism a_mech);
		void UndoMechanism(std::int32_t a_handle, Mechanism a_mech);
		void ReplayLedger(std::int32_t a_handle);
		void SetEquipmentSaveWindow(bool a_saving);

		void AttachSceneProp(
			std::int32_t a_handle, const Registry::ActionEntry& a_action);
		void DestroySceneProp(std::int32_t a_handle, std::string_view a_prop);

		// Empty role = first participant. nullptr if the handle is dead or the role is unknown.
		RE::Actor* ResolveRoleActor(std::int32_t a_handle, std::string_view a_role);

		ActorState::Handle EquipmentScope(std::int32_t a_handle);
		bool ApplyEquippedItem(std::int32_t a_handle, RE::Actor* actor, RE::TESBoundObject* object);
		std::size_t ApplyHiddenEquipment(std::int32_t a_handle, RE::Actor* actor, std::uint32_t slots,
			std::span<RE::TESBoundObject* const> keep = {});

		void RecordSheathedWeapon(std::int32_t a_handle, RE::Actor* a_actor);

		bool RecordCameraState(std::int32_t a_handle, Camera::CameraMode a_mode);

		void RecordInputChannel(std::int32_t a_handle, const Input::Grant& a_grant);

		// Build/load the pinned destination before exit effects or actor-state application.
		bool PreparePlayback(const std::shared_ptr<PreparedTransition>&);
		static void StopGraph(const std::vector<RE::Actor*>& a_participants,
			Animation::PlaybackId a_expectedPlayback);

		void EngageDefaultPlayerInputLock(std::int32_t a_handle, bool a_playerInputLock,
			const std::vector<RE::Actor*>& a_participants);

		// Player participates and the scene specifies no camera: scene orbit.
		void EngageDefaultCamera(std::int32_t a_handle, bool a_playerInputLock, std::string_view a_cameraOverride, const std::vector<RE::Actor*>& a_participants);

		void EngageDefaultSceneControls(std::int32_t a_handle, std::string_view a_defId, std::optional<bool> a_controlOverride, bool a_playerInputLock, const std::vector<RE::Actor*>& a_participants);

		// Self-releasing fade, not ledger-recorded. Async (UI queue), so it can't hide the frame-0 snap.
		void FadeSceneStart(std::int32_t a_handle, bool a_fade, const std::vector<RE::Actor*>& a_participants);

		// Post-play commit shared by registry and ad-hoc starts; playback and slot must already be live.
		void CompleteStart(std::int32_t a_handle, std::string_view a_node,
			const std::vector<RE::Actor*>& a_participants, bool a_playerInputLock, bool a_fade, const StartOverrides& a_over);

		// NODE_EXIT, then end or play a_newNode + NODE_ENTER. Call outside _lock with a snapshot.
		void ApplyTransition(std::int32_t a_handle, std::string_view a_oldNode, std::string_view a_newNode, bool a_end, TransitionOrigin a_origin, bool a_covered = false);

		// Releases Slot::transitioning after a non-terminal transition and flushes any latched stop.
		void EndTransition(std::int32_t a_handle);
		// Consumes a latched stop once transitioning/preparation/cover have cleared.
		bool FlushPendingStop(std::int32_t a_handle);

		bool TakeEdge(std::int32_t a_scene, const std::function<const Registry::SceneEdge*(const Registry::NodeDef&)>& a_selectEdge);

		// Invoked outside _lock; the observer may re-enter via ListScenes.
		void NotifySceneObserver();

		std::mutex        _lock;
		std::vector<Slot> _slots;
		std::deque<std::int32_t> _retiredHandles;
		std::uint16_t     _nextGen = 1;
		Animation::PlaybackSinkId _playbackSinkId = 0;
		std::atomic<bool> _hasActiveSpeedRamps{ false };
	};
}
