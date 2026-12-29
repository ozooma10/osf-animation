#pragma once

// Samples the active ozz clip into OSF-owned pose buffers and flushes driven joints to the engine rig.
// - The ozz plumbing is adapted from NativeAnimationFrameworkSF (GPL-3.0, Copyright (C) Deweh).

#include "Animation/BoneMask.h"
#include "Animation/ClipPoseFilter.h"
#include "Animation/BlendSource.h"
#include "Animation/FrameClock.h"
#include "Animation/LiveBasePose.h"
#include "Animation/OzzTypes.h"
#include "Animation/PoseMath.h"
#include "Animation/Scene.h"
#include "Animation/SegmentAim.h"

#include <array>

#include "ozz/animation/runtime/sampling_job.h"

namespace OSF::Animation
{
	enum class BlendPhase : std::uint8_t
	{
		kNone,
		kIn,
		kOut
	};

	enum class RootMode : std::uint8_t
	{
		kPin = 0,       // lock the rendered root at the anchor (root translation ignored)
		kFollow = 1
	};

	class Graph
	{
		friend class GraphManager;

	private:
		struct BoundBone
		{
			uint16_t          rigIndex;
			uint16_t          jointIndex;
			float             weight;
			std::uint32_t     nodeIndex;
			RE::BSFixedString name;
		};

		struct BoundNode
		{
			RE::NiPointer<RE::NiAVObject> node;
			uint16_t                      jointIndex;
			float                         weight;
		};

		struct LegBinding
		{
			std::array<std::uint16_t, 3> rig{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
			std::array<std::uint16_t, 3> joints{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
		};

		struct HandBinding
		{
			std::uint64_t                                    stageRevision{};
			std::uint64_t                                    revision{};
			std::uint32_t                                    stage = UINT32_MAX;
			PlaybackId                                       playback{};
			std::array<std::uint16_t, 3>                     bones{};
			std::array<std::uint16_t, 3>                     joints{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
			std::vector<std::uint16_t>                       skinBones;
			std::vector<std::optional<FootPlant::Transform>> skinPose;
			std::vector<FootPlant::Transform>                worldCache;
			std::vector<std::uint32_t>                       worldCacheStamp;
			std::uint32_t                                    worldStampSeq{ 0 };
			std::array<std::shared_ptr<PosedSurface>, 3>     posedPool;
			std::uint64_t                                    patchRevision{};
			int                                              logBin{ -1 };
			struct Digit
			{
				std::array<std::uint16_t, 3> bones{};
				std::array<std::uint16_t, 3> joints{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
				float                        closure{};
			};
			std::array<Digit, kMaxHandDigits>                digits{};
			std::uint8_t                                     digitCount{};
		};

		// The arm chain, then three joints for each declared digit.
		using HandEdits = std::array<SegmentRotationEdit, 3 + 3 * kMaxHandDigits>;

		struct ContactFrame
		{
			PlaybackId                  playback{};
			std::uint32_t               stage{};
			std::uint64_t               binding{};
			std::uint32_t               beforeCompose{};
			float                       phase{};
			RE::NiPoint3                applied{};
			struct FootTarget { std::uint16_t rig = UINT16_MAX; RE::NiPoint3 world{}; };
			std::array<FootTarget, 2>   feet{};
			RE::NiPoint3                authored{}, liveOffset{}, authoredBase{}, baseOffset{};
			std::uint64_t               landmarkRevision{};
			std::optional<RE::NiPoint3> aimAt;
			RE::NiPoint3                referenceSource{}, unaidedTip{};
			bool                        measuredSegment{};
			float                       aimWeight{}, aimDegrees{}, reachableDepth{};
			const char*                 aimStatus = "missing-pair";
			std::array<FootTarget, 8>   supports{};
			SegmentRotationEdit         pivotEdit;
		};

		struct ComposeContactState
		{
			ContactFrame frame;
			std::array<HandEdits, kMaxHandContacts> handEdits{};
			bool         active{ false };
		};

		// Engine rig cache & live-base tracking (L0 boundary to BGSModelNode::Rig or 1P NiNode tree).
		struct RigBinding
		{
			std::atomic<SkeletonTarget>          targetSkeleton{ SkeletonTarget::kThirdPerson };
			std::atomic<const RE::BGSModelNode*> cachedModelNode{ nullptr };
			std::atomic<const RE::BSFadeNode*>   cachedFadeNode{ nullptr };
			const RE::BGSModelNode::Rig*         cachedRig{ nullptr };
			uint32_t                             cachedBoneCount{ 0 };
			const void*                          cachedLocalData{ nullptr };  // rig->local->data at bind time
			uint16_t                             cachedRigBoneCount{ 0 };     // modelNode->rigBoneCount at bind time
			std::vector<BoundBone>               binding;
			std::vector<BoundNode>               nodeBinding;
			std::string                          lowerNameScratch;  // reused across nodes and rebinds under stateLock
			std::vector<std::uint16_t>           rigIndexByJoint;
			// Sized at clip setup and rig bind. Ordinary captures and stamps never allocate.
			LiveBasePose::Cache                  liveBaseCache;
			std::uint64_t                        enginePoseRevision{ 1 };
			std::uint64_t                        basePoseRevision{ 0 };
			std::uint64_t                        bindingRevision{ 0 };
			LiveBasePose::Evaluation             evaluatedBinding;
#ifdef OSF_ANIMATION_SMOKE
			// The private smoke harness observes an actual sample of the last write to this binding.
			std::array<float, 16>                stampProbe{};
			bool                                 stampProbeValid{ false };
#endif
			std::uint32_t                        rebindBaseCarryCount{ 0 };
			std::uint32_t                        staleStampRebindCount{ 0 };
			std::uint32_t                        composeResolveFailCount{ 0 };
			bool                                 loggedBind{ false };
			bool                                 loggedFirstApply{ false };
			bool                                 loggedSampleFail{ false };
			bool                                 loggedAdditivePlayback{ false };
			bool                                 loggedMaskBind{ false };

			[[nodiscard]] bool Matches(const RE::BGSModelNode& a_model, bool a_requireParents = false) const noexcept
			{
				const auto* liveRig = a_model.rig;
				return liveRig && liveRig == cachedRig && liveRig->local && liveRig->local->data == cachedLocalData &&
				       a_model.rigBoneCount == cachedRigBoneCount &&
				       (!a_requireParents || liveRig->parents != nullptr);
			}

			[[nodiscard]] bool IsStale(const RE::BGSModelNode& a_model) const noexcept
			{
				return !Matches(a_model) || a_model.nodes.size() != cachedBoneCount;
			}
		};

		// Session / solo-anchor ownership & contact tracking for this actor.
		struct ParticipantState
		{
			// Solo-graph anchor (OSF.SetAnchor); scene participants are pinned by their scene.
			bool                         hasAnchor{ false };
			RE::NiPoint3                 anchorPos{};
			RootMode                     rootMode{ RootMode::kPin };
			std::uint64_t                anchorRevision{ 0 };  // invalidates deferred SetAnchor teleports

			// Non-null for all non-scene graphs; the (possibly shared) group owns the clock.
			std::shared_ptr<SyncGroup>   syncGroup;

			// Non-null while a scene participant; the scene owns the clock.
			PlaybackSession*             playbackSession{ nullptr };
			int                          participantIndex{ -1 };
			uint32_t                     appliedStage{ 0 };
			// Stage placement copied under stateLock so the compose hook never reads the scene's (data race).
			ParticipantPlacement         scenePlacement{};
			ParticipantPlacement         blendFromPlacement{};
			bool                         hasLiveScenePlacement{ false };
			bool                         hasBlendFromPlacement{ false };
			RE::NiPoint3                 preparedBlendWorld{};
			float                        preparedBlendHeading{ 0.0f };
			bool                         hasPreparedBlendWorld{ false };
			ParticipantPlacement         alignDelta{};
			ContactBones                 contactBones;
			std::array<LegBinding, 2>    contactLegs;
			std::array<HandBinding, kMaxHandContacts> handBindings{};
		};

		// Single-layer clip sampling, pose policy, blend state, and OSF-owned pose buffers (L0).
		struct LayerState
		{
			std::shared_ptr<const OzzSkeleton>          skeleton;
			std::shared_ptr<const OzzAnimation>         anim;
			std::string                                 currentFile;
			float                                       localTime{ 0.0f };
			// Retains the authored sample position and wrap/clamp policy through the exit blend.
			PlaybackSession::Tick                       lastSessionTick{};

			// Blend-out keeps sampling while weight ramps to 0 (lands on the live pose), then queues RemoveFadedGraph.
			BlendPhase                                  blendPhase{ BlendPhase::kNone };
			float                                       blendDuration{ 0.4f };
			FrameClock                                  blendClock;  // owner-token gated
			bool                                        removalQueued{ false };
			std::int64_t                                fadeOutBeganMs{ 0 };
			std::uint64_t                               playbackRevision{ 0 };  // invalidates deferred cleanup from an older clip

			ozz::animation::SamplingJob::Context        samplingContext;
			std::vector<ozz::math::SoaTransform>        localPose;
			std::vector<ozz::math::Float4x4>            outputPose;
			// Actual composed transforms in OSF memory (L0), flushed to rig->local->data in one pass.
			std::vector<ozz::math::Float4x4>            displayedPose;
			std::vector<std::uint8_t>                   displayedDriven;
			std::vector<std::uint8_t>                   stagedWrite;
			// Per skeleton joint, surviving rig-slot rebinds; reset at each clip replacement.
			std::vector<PoseMath::OverrideBlendState>   overrideBlendStates;
			ClipPoseFilter                              clipPoseFilter;
			std::vector<std::string>                    preserveBones;  // sorted, unique lowercase rig names
			const BoneMask::Mask*                       boneMask{ nullptr };  // static storage; null = every body bone binds
			PoseMode                                    poseMode{ PoseMode::kOverride };
			float                                       poseWeight{ 1.0f };
			std::string                                 roleName;
			bool                                        hasPose{ false };  // at least one displayed joint is available for handoff

			std::vector<ozz::math::Float4x4>            blendFromPose;
			std::vector<std::uint8_t>                   blendFromDriven;
			std::vector<PoseMath::PoseVelocity>         blendFromVelocity;
			std::vector<ozz::math::Float4x4>            prevDisplayedPose;
			std::vector<std::uint8_t>                   prevDisplayedDriven;
			std::uint64_t                               displayedPoseRevision{ 0 };
			std::int64_t                                displayedPoseMs{ 0 };
			std::int64_t                                prevDisplayedPoseMs{ 0 };
			bool                                        hasPrevDisplayed{ false };
			BlendSource::Prepared<ozz::math::Float4x4>  preparedBlendSource;
			bool                                        blendFromValid{ false };
			bool                                        blendFromDrivesLowerBody{ false };
		};

		std::mutex                        stateLock;
		RE::NiPointer<RE::TESObjectREFR>  target;
		// Wall-clock stamp for the stranded-graph sweep: blendClock stalls when the engine stops updating the actor.
		std::atomic<std::int64_t>         lastSampleMs{ 0 };
		RigBinding                        rig;
		ParticipantState                  participant;
		LayerState                        layer;

		// Call before replacement teardown clears the binding.
		void PrepareBlendSource();
		// Captures per-joint local velocity from the previous composed frame for dead-blending.
		void CaptureDisplayedVelocities(std::vector<PoseMath::PoseVelocity>& a_out) const;
		// Blends scenePlacement across BlendPhase::kIn so offset-changing transitions never snap.
		[[nodiscard]] ParticipantPlacement EffectiveScenePlacement() const;
		// a_file is the clip spec: diagnostics, and the key a registered clip pose callback binds by.
		void SetAnimation(std::shared_ptr<const OzzSkeleton> a_skeleton, std::shared_ptr<const OzzAnimation> a_anim, std::string a_file = "");
		void SetPosePolicy(PoseMode a_mode, float a_weight, std::string a_roleName = "");
		// Case-insensitive rig bone names left engine-driven; replaced at every solo/scene start.
		void SetPreserveBones(const std::vector<std::string>& a_bones);
		// "" = none. With a mask only its bones are stamped (per-bone weighted); a change forces a rebind.
		void SetBoneMask(const std::string& a_maskName);
		// Switches between 3P and 1P skeletons; resets binding and cross-skeleton blend state when changed.
		void SetSkeletonTarget(SkeletonTarget a_target);

		// Shared stage setup for initial synchronized start and runtime segment switches.
		void ApplySegment(
			const PlaybackSession::SegmentData& a_stage,
			uint32_t                            a_stageIndex,
			int                                 a_participantIndex,
			const std::string&                  a_roleName);

		void BeginFadeOut();
		[[nodiscard]] bool IsFadedOut() const;

		// Engine stopped updating the actor (judged on wall clock, generous slack). Caller holds stateLock.
		[[nodiscard]] bool IsStranded(std::int64_t a_nowMs) const;

		void DetachAndFadeOut();

		// Atomic: the compose hooks use these as lock-free gates, then recheck under stateLock.
		[[nodiscard]] bool IsFirstPerson() const
		{
			return rig.targetSkeleton.load(std::memory_order_relaxed) == SkeletonTarget::kFirstPerson;
		}
		[[nodiscard]] const RE::BGSModelNode* StampTarget() const
		{
			return rig.cachedModelNode.load(std::memory_order_relaxed);
		}
		[[nodiscard]] const RE::BSFadeNode* FadeStampTarget() const
		{
			return rig.cachedFadeNode.load(std::memory_order_relaxed);
		}

		// AnimationManager::Update hook (job threads, ~7x/frame, subdivided dt): resolves the binding only;
		// a pose write here would be clobbered by the engine's snapshot applier.
		void Sample(float a_deltaTime, const void* a_token);

		// Shared ozz sampling + unpack + clip pose callback + twist derivation step for 3P and 1P.
		bool SampleOutputPose(float& a_outWeight);

		// Evaluates skeleton.rig procedural twist drivers on a local pose buffer.
		// When a_requireDriven is true, only updates twist joints where both twist and driver are driven.
		void ApplyTwistDrivers(std::vector<ozz::math::Float4x4>& a_pose, bool a_requireDriven = false) noexcept;

		// Shared L0 composition pass used by both 3P StampPose and 1P StampNodePose.
		template <class Binding, class ValidFn>
		bool ComposeDisplayedPose(const Binding& a_binding, float a_weight, ValidFn&& a_isValid);

		// BGSModelNode::Update (vfunc 2) pre-hook: composes into displayedPose and flushes driven joints
		// into the rig local buffer in one pass. No-op until a_modelNode matches the cached binding.
		bool StampPose(const RE::BGSModelNode* a_modelNode);

		// BSFadeNode::Update / UpdateSelected pre-hook (1P skeletons without a BGSModelNode): flushes
		// driven joints directly into each bound bone's NiAVObject::local before NiNode::Update composes worlds.
		bool StampNodePose(const RE::BSFadeNode* a_fadeNode, bool a_rootVerified = false);

		// Non-null a_expectedModelNode: bind only if it is the actor's current node (compose-time recovery).
		bool ResolveAndBind(const RE::BGSModelNode* a_expectedModelNode = nullptr);
		bool BindFadeNode(RE::BSFadeNode* a_root);
		void InvalidateBinding();

		// Compose-time contact facade (used by GraphManager's compose hook).
		void PrepareComposeContact(
			const RE::BGSModelNode& a_model,
			bool                    a_stamped,
			bool                    a_hasParent,
			ParticipantPlacement&   a_ioPlacement,
			ComposeContactState&    a_out);
		void ApplyComposeContact(
			const RE::BGSModelNode& a_model,
			const RE::NiTransform&  a_root,
			const RE::NiPoint3&     a_logicalWorld,
			bool                    a_stamped,
			ComposeContactState&    a_io);
		void FinishComposeContact(
			const RE::BGSModelNode&    a_model,
			bool                       a_stillOwned,
			const ComposeContactState& a_state);

		void         ApplyHandContact(const RE::BGSModelNode& model, const RE::NiTransform& root, std::size_t handIndex, HandEdits& edits);
		void         PublishHandSurface(const RE::BGSModelNode& model, const FootPlant::Transform& root,
			const PlaybackSession::SegmentData& stage, std::size_t handIndex, bool fresh);
		void         SolveHandContact(const RE::BGSModelNode& model, const FootPlant::Transform& root,
			const PlaybackSession::SegmentData& stage, std::size_t handIndex, HandEdits& edits);
		ContactFrame PrepareContact(const RE::BGSModelNode& model);
		void         AimContactSegment(const RE::BGSModelNode& model, const RE::NiTransform& root, ContactFrame& frame);
		static void  RestoreContactAim(const RE::BGSModelNode& model, const ContactFrame& frame);
		void         PlantContactFeet(const RE::BGSModelNode& model, const RE::NiTransform& root,
			const RE::NiPoint3& logicalWorld, ContactFrame& frame);
		void         ObserveContact(const RE::BGSModelNode& model, const ContactFrame& frame);
	};
}
