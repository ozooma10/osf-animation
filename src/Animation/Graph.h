#pragma once

// Samples the active ozz clip into the engine's flat rig local buffers (the path the renderer reads).
// - The ozz plumbing is adapted from NativeAnimationFrameworkSF (GPL-3.0, Copyright (C) Deweh); 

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
		std::mutex stateLock;
		RE::NiPointer<RE::TESObjectREFR> target;

		// graph state is guarded by `stateLock`
		std::shared_ptr<const OzzSkeleton> skeleton;
		std::shared_ptr<const OzzAnimation> anim;
		float localTime = 0.0f;

		// Current clip file; "" = none.
		std::string currentFile;

		// Solo-graph anchor (OSF.SetAnchor); scene participants are pinned by their scene.
		bool hasAnchor = false;
		RE::NiPoint3 anchorPos{};
		RootMode rootMode = RootMode::kPin;
		std::uint64_t anchorRevision = 0;  // invalidates deferred SetAnchor teleports

		// Non-null for all non-scene graphs; the (possibly shared) group owns the clock.
		std::shared_ptr<SyncGroup> syncGroup;

		// Non-null while a scene participant; the scene owns the clock.
		PlaybackSession* playbackSession = nullptr;
		int participantIndex = -1;
		// Stage placement copied under stateLock so the compose hook never reads the scene's (data race).
		ParticipantPlacement scenePlacement{};
		ParticipantPlacement alignDelta{};
		ContactBones contactBones;
		struct LegBinding
		{
			std::array<std::uint16_t, 3> rig{UINT16_MAX, UINT16_MAX, UINT16_MAX};
			std::array<std::uint16_t, 3> joints{UINT16_MAX, UINT16_MAX, UINT16_MAX};
		};
		std::array<LegBinding, 2> contactLegs;
		struct HandBinding
		{
			std::uint64_t                                    revision{};
			std::uint32_t                                    stage = UINT32_MAX;
			PlaybackId                                       playback{};
			std::array<std::uint16_t, 3>                     bones{};
			std::array<std::uint16_t, 3>                     joints{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
			std::vector<std::uint16_t>                       skinBones;
			std::vector<std::optional<FootPlant::Transform>> skinPose;
			const SurfacePatch*                              patch{};
			struct Digit
			{
				std::array<std::uint16_t, 3> bones{};
				std::array<std::uint16_t, 3> joints{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
				float                        closure{};
			};
			std::array<Digit, kMaxHandDigits>                digits{};
			std::uint8_t                                     digitCount{};
		} handBinding;
		// The arm chain, then three joints for each declared digit.
		using HandEdits = std::array<SegmentRotationEdit, 3 + 3 * kMaxHandDigits>;
		void ApplyHandContact(const RE::BGSModelNode& model, const RE::NiTransform& root, HandEdits& edits);
		struct ContactFrame
		{
			PlaybackId playback{};
			std::uint32_t stage{};
			std::uint64_t binding{};
			std::uint32_t beforeCompose{};
			float phase{};
			RE::NiPoint3 applied{};
			struct FootTarget { std::uint16_t rig = UINT16_MAX; RE::NiPoint3 world{}; };
			std::array<FootTarget, 2> feet{};
			RE::NiPoint3 authored{}, liveOffset{}, authoredBase{}, baseOffset{};
			std::uint64_t landmarkRevision{};
			std::optional<RE::NiPoint3> aimAt;
			RE::NiPoint3 referenceSource{}, unaidedTip{};
			bool measuredSegment{};
			float aimWeight{}, aimDegrees{}, reachableDepth{};
			const char* aimStatus = "missing-pair";
			std::array<FootTarget, 8> supports{};
			SegmentRotationEdit pivotEdit;
		};
		ContactFrame PrepareContact(const RE::BGSModelNode& model);
		void AimContactSegment(const RE::BGSModelNode& model, const RE::NiTransform& root, ContactFrame& frame);
		static void RestoreContactAim(const RE::BGSModelNode& model, const ContactFrame& frame);
		void PlantContactFeet(const RE::BGSModelNode& model, const RE::NiTransform& root,
			const RE::NiPoint3& logicalWorld, ContactFrame& frame);
		void ObserveContact(const RE::BGSModelNode& model, const ContactFrame& frame);
		uint32_t appliedStage = 0;

		// Blend-out keeps sampling while weight ramps to 0 (lands on the live pose), then queues RemoveFadedGraph.
		BlendPhase blendPhase = BlendPhase::kNone;
		float blendDuration = 0.4f;
		bool removalQueued = false;

		// Wall-clock stamps for the stranded-graph sweep: blendClock stalls when the engine stops updating the actor.
		std::atomic<std::int64_t> lastSampleMs{ 0 };  // also stamped at SetAnimation so a never-sampled graph ages from birth
		std::int64_t fadeOutBeganMs = 0;              // guarded by stateLock
		std::uint64_t playbackRevision = 0;           // invalidates deferred cleanup from an older clip

		// Call before replacement teardown clears the binding.
		void PrepareBlendSource();
		// a_file is the clip spec: diagnostics, and the key a registered clip pose callback binds by.
		void SetAnimation(std::shared_ptr<const OzzSkeleton> a_skeleton, std::shared_ptr<const OzzAnimation> a_anim, std::string a_file = "");
		void SetPosePolicy(PoseMode a_mode, float a_weight, std::string a_roleName = "");
		// Case-insensitive rig bone names left engine-driven; replaced at every solo/scene start.
		void SetPreserveBones(const std::vector<std::string>& a_bones);
		// "" = none. With a mask only its bones are stamped (per-bone weighted); a change forces a rebind.
		void SetBoneMask(const std::string& a_maskName);

		void BeginFadeOut();
		bool IsFadedOut() const;

		// Engine stopped updating the actor (judged on wall clock, generous slack). Takes stateLock.
		bool IsStranded(std::int64_t a_nowMs) const;

		void DetachAndFadeOut();

		// Atomic: the compose hook uses it as a lock-free gate, then rechecks under stateLock.
		const RE::BGSModelNode* StampTarget() const
		{
			return cachedModelNode.load(std::memory_order_relaxed);
		}

		// AnimationManager::Update hook (job threads, ~7x/frame, subdivided dt): resolves the binding only;
		// a pose write here would be clobbered by the engine's snapshot applier.
		void Sample(float a_deltaTime, const void* a_token);

		// BGSModelNode::Update (vfunc 2) pre-hook: samples and stamps into the rig local buffer the same
		// call then composes. No-op until a_modelNode matches the cached binding.
		bool StampPose(const RE::BGSModelNode* a_modelNode);

		// Non-null a_expectedModelNode: bind only if it is the actor's current node (compose-time recovery).
		bool ResolveAndBind(const RE::BGSModelNode* a_expectedModelNode = nullptr);
		void InvalidateBinding();

		ozz::animation::SamplingJob::Context samplingContext;
		std::vector<ozz::math::SoaTransform> localPose;
		std::vector<ozz::math::Float4x4> outputPose;
		// Actual rig writes, including transition/pose/mask weights; never the raw clip sample.
		std::vector<ozz::math::Float4x4> displayedPose;
		std::vector<std::uint8_t> displayedDriven;
		// Per skeleton joint, surviving rig-slot rebinds; reset at each clip replacement.
		std::vector<PoseMath::OverrideBlendState> overrideBlendStates;
		std::vector<ozz::math::Float4x4> referencePose;  // local rest pose
		std::unordered_map<std::string, uint16_t> jointMap;
		ClipPoseFilter clipPoseFilter;
		std::unordered_set<std::string> preserveBones;
		const BoneMask::Mask* boneMask = nullptr;            // static storage; null = every body bone binds
		PoseMode poseMode = PoseMode::kOverride;
		float poseWeight = 1.0f;
		std::string roleName;

		bool hasPose = false;  // at least one displayed joint is available for the next handoff

		std::atomic<const RE::BGSModelNode*> cachedModelNode{ nullptr };
		const RE::BGSModelNode::Rig* cachedRig = nullptr;
		uint32_t cachedBoneCount = 0;
		const void* cachedLocalData = nullptr;  // rig->local->data at bind time; a fresh buffer invalidates the cache
		uint16_t cachedRigBoneCount = 0;         // modelNode+0x78 at bind time; a rebuilt rig re-binds
		struct BoundBone
		{
			uint16_t rigIndex;
			uint16_t jointIndex;
			float weight;
		};
		std::vector<BoundBone> binding;
		std::vector<std::uint16_t> rigIndexByJoint;
		// Sized at clip setup and rig bind. Ordinary captures and stamps never allocate.
		LiveBasePose::Cache liveBaseCache;
		std::uint64_t enginePoseRevision = 1;
		std::uint64_t basePoseRevision = 0;
		std::uint64_t bindingRevision = 0;
		LiveBasePose::Evaluation evaluatedBinding;
#ifdef OSF_ANIMATION_SMOKE
		// The private smoke harness observes an actual sample of the last write to this binding.
		std::array<float, 16> stampProbe{};
		bool stampProbeValid = false;
#endif
		// glitch-frame diagnostics (guarded by stateLock)
		std::uint32_t rebindBaseCarryCount = 0;
		std::uint32_t staleStampRebindCount = 0;
		std::uint32_t composeResolveFailCount = 0;

		// Retains the authored sample position and wrap/clamp policy through the exit blend.
		PlaybackSession::Tick lastSessionTick{};

		FrameClock blendClock;  // owner-token gated

		std::vector<ozz::math::Float4x4> blendFromPose;
		std::vector<std::uint8_t> blendFromDriven;       // joints stamped before the stage/clip change
		BlendSource::Prepared<ozz::math::Float4x4> preparedBlendSource;
		bool blendFromValid = false;

		bool loggedBind = false;
		bool loggedFirstApply = false;
		bool loggedSampleFail = false;
		bool loggedAdditivePlayback = false;
		bool loggedMaskBind = false;
	};
}
