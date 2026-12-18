#pragma once

// Synchronized playback: one shared clock drives every participant graph so they stay frame-locked
// regardless of job-thread order. All segment clips are preloaded at start.

#include "Animation/BoneMask.h"
#include "Animation/ContactMarkers.h"
#include "Animation/ContactTracking.h"
#include "Animation/FrameClock.h"
#include "Animation/OzzTypes.h"
#include "Util/MonotonicClock.h"
#ifdef OSF_ANIMATION_SMOKE
#include "Testing/D3AudioProbe.h"
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>

namespace OSF::Animation
{
	class Graph;
	using PlaybackId = std::uint64_t;
	using PlaybackSinkId = std::uint64_t;

	enum class PoseMode : std::uint8_t
	{
		kOverride,
		kAdditive
	};

	enum class SkeletonTarget : std::uint8_t
	{
		kThirdPerson,
		kFirstPerson
	};

	inline constexpr bool SkeletonTargetAcceptsActor(SkeletonTarget a_target, bool a_isPlayer) noexcept
	{
		return a_target != SkeletonTarget::kFirstPerson || a_isPlayer;
	}

	// Clamps to [0,1]; non-finite -> nullopt (rejected by the registry).
	inline std::optional<float> NormalizePoseWeight(double a_weight)
	{
		if (!std::isfinite(a_weight)) {
			return std::nullopt;
		}
		return static_cast<float>(std::clamp(a_weight, 0.0, 1.0));
	}

	// Offset from the scene anchor, rotated into the anchor's heading frame.
	struct ParticipantPlacement
	{
		float x = 0.0f, y = 0.0f, z = 0.0f;
		float heading = 0.0f;  // radians, relative to anchor heading
		bool operator==(const ParticipantPlacement&) const noexcept = default;
	};
	inline ParticipantPlacement AddPlacement(const ParticipantPlacement& a, const ParticipantPlacement& b)
	{
		return { a.x + b.x, a.y + b.y, a.z + b.z, a.heading + b.heading };
	}

	// Single source for the initial teleport and the compose-root pin; heading applied separately.
	// Starfield composes NiTransform basis rows with row vectors. The pinned yaw rows
	// { cos,-sin,0 }, { sin,cos,0 }, { 0,0,1 } therefore map local +Y to world +X
	// at +90 degrees. Placement must use that same basis or actor spacing rotates
	// opposite to the rendered poses (confirmed against a live composed rig).
	inline RE::NiPoint3 PlacementToWorld(const RE::NiPoint3& a_anchorPos, float a_anchorHeading,
		const ParticipantPlacement& a_placement)
	{
		const float cosH = std::cos(a_anchorHeading);
		const float sinH = std::sin(a_anchorHeading);
		return {
			a_anchorPos.x + (a_placement.x * cosH + a_placement.y * sinH),
			a_anchorPos.y + (-a_placement.x * sinH + a_placement.y * cosH),
			a_anchorPos.z + a_placement.z
		};
	}

	inline ParticipantPlacement WorldToPlacement(const RE::NiPoint3& a_anchorPos, float a_anchorHeading,
		const RE::NiPoint3& a_worldPos, float a_worldHeading)
	{
		const float dx = a_worldPos.x - a_anchorPos.x;
		const float dy = a_worldPos.y - a_anchorPos.y;
		const float dz = a_worldPos.z - a_anchorPos.z;
		const float cosH = std::cos(a_anchorHeading);
		const float sinH = std::sin(a_anchorHeading);
		return {
			dx * cosH - dy * sinH,
			dx * sinH + dy * cosH,
			dz,
			a_worldHeading - a_anchorHeading
		};
	}

	inline ParticipantPlacement LerpPlacement(const ParticipantPlacement& a_from,
		const ParticipantPlacement& a_to, float a_t)
	{
		const float t = std::clamp(a_t, 0.0f, 1.0f);
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kTwoPi = 6.28318530717958647692f;
		float dh = std::fmod((a_to.heading - a_from.heading) + kPi, kTwoPi);
		if (dh < 0.0f) {
			dh += kTwoPi;
		}
		dh -= kPi;
		return {
			a_from.x + (a_to.x - a_from.x) * t,
			a_from.y + (a_to.y - a_from.y) * t,
			a_from.z + (a_to.z - a_from.z) * t,
			a_from.heading + dh * t
		};
	}

	// kInterrupted comes from the stall watchdog (engine stopped ticking); the handler force-ends
	// without taking an edge.
	enum class PlaybackEndReason : std::uint8_t
	{
		kTimerComplete,
		kLoopComplete,
		kInterrupted,

		kTimer = kTimerComplete,
		kLoops = kLoopComplete
	};

	// Opaque lane+token fired at a time on a stage's clip timeline; the runtime assigns meaning.
	struct TimedMark
	{
		float         fraction = 0.0f;   // clip-local fraction in [0,1); ignored when atEnd or seconds >= 0
		float         seconds = -1.0f;   // clip-local seconds; < 0 = position by `fraction`
		bool          everyLoop = false;  // fire every loop (else first loop only)
		bool          atEnd = false;      // fire once at the clip end of the first loop
		std::uint8_t  lane = 0;
		std::string   token;
	};

	// Absolute marks (`seconds`) ignore clip length; marks past the clip end never fire.
	inline float MarkTime(const TimedMark& a_mark, float a_duration)
	{
		return a_mark.seconds >= 0.0f ? a_mark.seconds : a_mark.fraction * a_duration;
	}

	struct FiredMark
	{
		std::uint8_t lane = 0;
		std::string  token;
		std::uint64_t detectedNs = Util::MonotonicNs();
#ifdef OSF_ANIMATION_SMOKE
		std::uint64_t d3MotionLateNs = 0; // lateness within the engine-delivered delta, not wall-clock due time
		float d3InputDelta = 0;
#endif
	};

	// `resourcePath` may use NAF/GLB clip-spec syntax; resolved only at the GraphManager boundary.
	struct AnimationClipSpec
	{
		std::string resourcePath;
		std::string animationId;
		SkeletonTarget skeleton = SkeletonTarget::kThirdPerson;
	};

	enum class WorldPlacementMode : std::uint8_t
	{
		kAnchorAndPin,
		kFollowActor
	};

	inline constexpr WorldPlacementMode WorldPlacementFromFollowActor(bool a_followActor) noexcept
	{
		return a_followActor ? WorldPlacementMode::kFollowActor : WorldPlacementMode::kAnchorAndPin;
	}

	struct PlaybackPlan
	{
		struct Segment
		{
			std::vector<std::string> files;
			std::vector<std::string> animIds;              // optional, parallel to files; "" = first/default animation
			std::vector<ParticipantPlacement> placements;  // empty = all zero
			std::vector<std::string> masks;
			std::vector<std::vector<std::string>> preserveBones;  // optional stage override; empty = plan policy
			std::vector<PoseMode> poseModes;               // optional stage override; empty = plan policy
			std::vector<float> poseWeights;                // optional stage override; empty = plan policy
			float timer = 0.0f;                            // seconds; <= 0 = no auto-advance
			int32_t loops = 0;                             // clip loops; <= 0 = no auto-advance
			float hold = -1.0f;                            // freeze at this clip position [0,1]; < 0 = play normally
			float blendIn = -1.0f;                         // secs; < 0 = use plan blendIn
			float startTime = 0.0f;                        // clip-local entry secs (>= 0); skips earlier one-shot marks
			std::vector<TimedMark> marks;
			std::optional<ContactAlignmentSpec> contactAlignment;
			std::vector<HandContactSpec>        handContacts;
		};
		std::vector<Segment> stages;
		std::vector<std::vector<std::string>> preserveBones;
		std::vector<PoseMode> poseModes;                       // optional, one mode per actor; empty = all override
		std::vector<float> poseWeights;                        // [0,1]; empty = all 1
		std::vector<std::string> masks;                        // optional, one per actor ("" = unmasked); empty = all unmasked
		std::vector<SkeletonTarget> skeletonTargets;           // optional, one per actor; empty = all third-person
		std::vector<std::string> roleNames;                    // diagnostics only
		std::string animId;     // registry id ("" = ad-hoc)
		float speed = 1.0f;
		float blendIn = 0.4f;   // secs
		bool loopWhole = false; // restart at stage 0 after the last (vs end)
		bool autoAdvance = true; // false keeps sampling/cues active but suppresses timer/loop completion

		// false = follow each actor's live transform (no teleport/pin); true = teleport to anchor+offset and pin.
		bool anchored = true;

		void SetWorldPlacementMode(WorldPlacementMode a_mode) noexcept
		{
			anchored = a_mode == WorldPlacementMode::kAnchorAndPin;
		}
		
		// Resolving an anchor does not itself opt into restoring transforms on termination.
		bool anchorResolved = false;
		bool restoreTransformsOnEnd = false;

		RE::NiPoint3 anchorPos{};
		float anchorHeading = 0.0f;  // radians

		// Pre-scene transforms restored on teardown (empty = sample at start). A same-cast replacement passes
		// the original baseline, since its actors already stand where the outgoing scene put them.
		std::vector<std::pair<RE::NiPoint3, float>> baselineTransforms;
	};

	// Optional per-role policy vectors are all-or-none so actor/role indexing can't drift.
	inline bool HasValidRolePolicyShape(const PlaybackPlan& a_plan, std::size_t a_actorCount)
	{
		const auto optionalCountMatches = [a_actorCount](std::size_t a_size) {
			return a_size == 0 || a_size == a_actorCount;
		};
		if (!optionalCountMatches(a_plan.preserveBones.size()) ||
			!optionalCountMatches(a_plan.poseModes.size()) ||
			!optionalCountMatches(a_plan.poseWeights.size()) ||
			!optionalCountMatches(a_plan.masks.size()) ||
			!optionalCountMatches(a_plan.skeletonTargets.size()) ||
			!optionalCountMatches(a_plan.roleNames.size())) {
			return false;
		}
		return std::ranges::all_of(a_plan.poseModes, [](PoseMode a_mode) {
			return a_mode == PoseMode::kOverride || a_mode == PoseMode::kAdditive;
		}) && std::ranges::all_of(a_plan.poseWeights, [](float a_weight) {
			return std::isfinite(a_weight) && a_weight >= 0.0f && a_weight <= 1.0f;
		}) && std::ranges::all_of(a_plan.masks, [](const std::string& a_mask) {
			return a_mask.empty() || BoneMask::Find(a_mask) != nullptr;
		}) && std::ranges::all_of(a_plan.skeletonTargets, [](SkeletonTarget a_target) {
			return a_target == SkeletonTarget::kThirdPerson || a_target == SkeletonTarget::kFirstPerson;
		}) && std::ranges::all_of(a_plan.stages, [a_actorCount](const PlaybackPlan::Segment& a_stage) {
			return (a_stage.masks.empty() || a_stage.masks.size() == a_actorCount) &&
				(a_stage.preserveBones.empty() || a_stage.preserveBones.size() == a_actorCount) &&
				(a_stage.poseModes.empty() || a_stage.poseModes.size() == a_actorCount) &&
				(a_stage.poseWeights.empty() || a_stage.poseWeights.size() == a_actorCount) &&
				std::ranges::all_of(a_stage.poseModes, [](PoseMode a_mode) {
					return a_mode == PoseMode::kOverride || a_mode == PoseMode::kAdditive;
				}) && std::ranges::all_of(a_stage.poseWeights, [](float a_weight) {
					return std::isfinite(a_weight) && a_weight >= 0.0f && a_weight <= 1.0f;
				}) &&
				std::ranges::all_of(a_stage.masks, [](const std::string& a_mask) {
					return a_mask.empty() || BoneMask::Find(a_mask) != nullptr;
				});
		});
	}

class PlaybackSession : public std::enable_shared_from_this<PlaybackSession>
	{
	public:
		struct ParticipantSlot
		{
			std::shared_ptr<const OzzSkeleton> skeleton;
			std::shared_ptr<const OzzAnimation> anim;
			std::string file;
		};

		struct SegmentData
		{
			float timer = 0.0f;     // <= 0: hold
			int32_t loops = 0;      // <= 0: no loop-count advance
			// Freeze frame: clock parks at hold * duration; only `timer` or a manual advance/stop leaves.
			// < 0 = a normal playing stage.
			float hold = -1.0f;
			float duration = 0.0f;  // clip length (s)
			std::vector<ParticipantSlot> participants;
			std::vector<ParticipantPlacement> placements;
			std::vector<std::string> masks;
			std::vector<std::vector<std::string>> preserveBones;
			std::vector<PoseMode> poseModes;
			std::vector<float> poseWeights;
			float blendIn = 0.4f;
			float startTime = 0.0f;                        // clip-local entry secs (>= 0); skips earlier one-shot marks
			std::vector<TimedMark> marks;
			std::optional<ContactAlignmentSpec> contactAlignment;
			std::vector<HandContactSpec>        handContacts;
		};

		struct Tick
		{
			float time;
			uint32_t stage;
			// One-shot final stage ended: hold the clip's last frame (no wrap to 0) while the deferred stop
			// and fade-out land.
			bool holdEnd = false;
			bool holding = false;  // authored hold on the current stage, including while paused
			std::uint64_t stageRevision{};

			// Participant clips can differ from the reference duration used by the shared clock.
			// Holds clamp to each clip's end; normal playback wraps. Caller supplies a positive duration.
			float SampleTime(float a_duration) const
			{
				return SampleTime(a_duration, time);
			}

			// The solo clock resumes on detach. An authored hold keeps sampling the session's
			// parked time while the blend clock advances independently.
			float SampleTime(float a_duration, float a_clockTime) const
			{
				if (holding) return std::min(time, a_duration);
				if (holdEnd) return std::min(a_clockTime, a_duration);
				const float wrapped = std::fmod(a_clockTime, a_duration);
				return wrapped < 0.0f ? wrapped + a_duration : wrapped;
			}
		};
		struct DiagnosticSnapshot
		{
			float time;
			uint32_t stage;
			const void* owner;
			std::int64_t ownerAgeMs;
		};
		struct PlaybackSnapshot
		{
			float time;
			float duration;
			float speed;
			uint32_t stage;
			std::uint64_t stageRevision;
			int32_t loopIndex = 0;
		};

		std::mutex lock;
		ContactTracking contactTracking;
		float duration = 0.0f;
		// Written from Papyrus (under a graph lock), read under the scene lock.
		std::atomic<float> speed{ 1.0f };

		// World anchor; const after start. Participant positions are relative to it.
		RE::NiPoint3 anchorPos{};
		float anchorHeading = 0.0f;  // radians

		bool anchored = true;    // const after publish
		bool restoreParticipantTransforms = false;
		bool loopWhole = false;  // const after publish
		std::string animId;      // "" = ad-hoc; const after publish

		std::vector<std::shared_ptr<Graph>> participants;
		std::vector<std::pair<RE::NiPoint3, float>> originalTransforms;  // position + heading

		// Immutable after publish — graphs read it lock-free on a stage change.
		std::vector<SegmentData> stages;

		// Advance sets `ended` after the last stage; the hook consumes `endQueued` once and defers StopScene to the game thread.
		std::atomic<bool> ended{ false };
		std::atomic<bool> endQueued{ false };

		// Last frame any participant ticked (steady ms; seeded at publication). Goes stale when the engine stops
		// updating unloaded/AI-disabled actors, so the stall watchdog ends the scene.
		std::atomic<std::int64_t> lastAdvanceMs{ 0 };
		// Trace-only compose heartbeat: tells a stopped clock from one that ticks without stamping.
		std::atomic<std::int64_t> lastStampMs{ 0 };
		std::int64_t lastDiagnosticMs{ 0 };  // main-thread maintenance only

		// Valid once `ended`; set under `lock` in Advance, read by the auto-end task to pick the edge.
		std::atomic<PlaybackEndReason> endReason{ PlaybackEndReason::kLoopComplete };

		// Callbacks validate it so a deferred task can't act on a replacement with the same actors.
		PlaybackId playbackId = 0;
		PlaybackSinkId playbackSinkId = 0;  // 0 = standalone playback (no callback owner)
		std::uint64_t worldEpoch = 0;

		Tick Advance(const void* a_token, float a_deltaTime);
		// Hot path: the caller already read the steady clock for this Sample.
		Tick Advance(const void* a_token, float a_deltaTime, std::int64_t a_nowMs);

		// Starts or restarts the segment and returns its revision. Zero means the change was refused.
		std::uint64_t SetSegment(int32_t a_segment, bool a_prepared = false, ContactTracking::StageContacts a_contacts = {});
		bool PublishStageContacts(std::uint32_t a_stage, std::uint64_t a_revision, ContactTracking::StageContacts a_contacts);
		bool HoldForPreparation(bool hold);
		// Runtime-owned sessions gate all internal stage changes before the next clip is sampled.
        bool prepareStages = false; // immutable after publication
        std::atomic<int32_t> pendingSegment{-1};
        std::atomic<bool> preparationHeld{false};

		// Refuses an already-ended session. Re-enabling starts a fresh completion budget, without replaying cues.
		bool SetAutoAdvance(bool a_enabled);

		PlaybackSnapshot GetPlaybackSnapshot();

		// Updated immediately, unlike per-graph `appliedStage`. Caller must NOT hold `lock`.
		uint32_t CurrentSegment();

		DiagnosticSnapshot GetDiagnosticSnapshot(std::int64_t a_nowMs);

		// Swaps out marks fired since the last drain. Caller must NOT hold `lock`.
		void DrainFiredMarks(std::vector<FiredMark>& a_out);

		struct FrameEvents
		{
			std::vector<FiredMark> marks;
			std::int32_t nextStage = -1;
			bool end = false;
			std::uint64_t stageRevision{};
		};

		// The publisher only enqueues work. Keep insertion under the clock lock so neither
		// a different participant nor the next sample can post a boundary ahead of its marks.
		template <class Enqueue>
		void PublishFrameEvents(Enqueue&& enqueue)
		{
			std::scoped_lock guard{ lock };
			const auto stage = pendingSegment.load(std::memory_order_relaxed);
			const bool requestStage = stage >= 0 && !stageQueued;
			const bool end = ended.load(std::memory_order_relaxed) && !endQueued.load(std::memory_order_relaxed);
			if (firedMarks.empty() && !requestStage && !end) return;
			FrameEvents events{ {}, requestStage ? stage : -1, end, contactTracking.stageRevision };
			events.marks.swap(firedMarks);
			enqueue(std::move(events));
			if (requestStage) stageQueued = true;
			if (end) endQueued.store(true, std::memory_order_relaxed);
		}
		bool InterruptIfStalled(std::int64_t now, std::int64_t maxAge);

	private:
		bool stageQueued = false;  // protected by lock
		void AdvanceSegmentLocked(uint32_t a_segment);
		void ApplySegmentLocked(uint32_t a_segment, ContactTracking::StageContacts a_contacts = {});  // caller holds `lock`

		bool autoAdvance = true;  // protected by lock
		FrameClock clock;
		uint32_t currentSegment = 0;
		float stageElapsed = 0.0f;  // time in stage (doesn't wrap, unlike clock.time)
		int32_t stageLoops = 0;     // completed wraps in stage = 0-based loop index
		// A frozen stage fires marks at/before its hold point once, on its first update.
		bool holdMarksFired = false;

		// Under `lock`. markFired gates non-repeating marks once per stage pass (parallel to the stage's marks).
		std::vector<FiredMark> firedMarks;
		std::vector<bool>      markFired;
	};

	// Builds immutable clip resources without publishing graphs or mutating actors.
	// The host supplies its resource loader; tests exercise this same path with generated clips.
	using PlaybackClipLoader = std::function<std::optional<PlaybackSession::ParticipantSlot>(const AnimationClipSpec&)>;
	std::optional<std::vector<PlaybackSession::SegmentData>> PreparePlaybackStages(
		const PlaybackPlan& plan, std::size_t actorCount, const PlaybackClipLoader& load);
}
