#include "Graph.h"

#include "Animation/PoseMath.h"
#include "Animation/Scene.h"
#include "Profiling/Profile.h"
#include "Util/StringUtil.h"

#include "ozz/base/span.h"

#include <chrono>
#include <cmath>

namespace OSF::Animation
{
	namespace
	{
		using OSF::Util::ToLower;

		// NiTransform slot: 3 rotation rows of 4 floats, translation +0x30, scale +0x3C (byte-identical to ozz column-major).
		// BGSModelNode+0x78 = u16 rigBoneCount: element count of rig->local/world/prevWorld.
		constexpr std::uintptr_t kModelNodeRigBoneCountOffset = 0x78;
		inline uint16_t GetRigBoneCount(const RE::BGSModelNode* a_modelNode)
		{
			return *reinterpret_cast<const uint16_t*>(
				reinterpret_cast<std::uintptr_t>(a_modelNode) + kModelNodeRigBoneCountOffset);
		}

	}

	void Graph::PrepareBlendSource()
	{
		if (!hasPose) {
			preparedBlendSource.Clear();
			return;
		}
		preparedBlendSource.Capture(displayedPose, displayedDriven);
	}

	void Graph::SetAnimation(std::shared_ptr<const OzzSkeleton> a_skeleton, std::shared_ptr<const OzzAnimation> a_anim, std::string a_file)
	{
		if (++playbackRevision == 0) {
			++playbackRevision;  // reserve zero for a graph that has never started
		}

		const auto nextJointCount = static_cast<std::size_t>(a_skeleton->data->num_joints());
		const bool sameSkeleton = skeleton == a_skeleton;  // rest pose and joint names are immutable per skeleton
		bool sameJointLayout = sameSkeleton;
		if (!sameJointLayout && skeleton && skeleton->data->num_joints() == a_skeleton->data->num_joints()) {
			const auto oldNames = skeleton->data->joint_names();
			const auto newNames = a_skeleton->data->joint_names();
			sameJointLayout = std::equal(oldNames.begin(), oldNames.end(), newNames.begin(),
				[](const char* oldName, const char* newName) { return std::strcmp(oldName, newName) == 0; });
		}
		if (!sameJointLayout) {
			preparedBlendSource.Clear();  // joint indices must retain their meaning, not just their count
			liveBaseCache.ResetJoints(nextJointCount);
		}
		// Crossfade from the on-screen pose: prepared before teardown on replacement, else captured live.
		if (preparedBlendSource.Consume(nextJointCount, blendFromPose, blendFromDriven)) {
			blendFromValid = true;
		} else if (sameJointLayout && hasPose && displayedPose.size() == nextJointCount) {
			blendFromPose = displayedPose;
			blendFromDriven = displayedDriven;
			blendFromValid = true;
		} else {
			blendFromPose.clear();
			blendFromDriven.clear();
			blendFromValid = false;
		}
		blendPhase = BlendPhase::kIn;
		blendClock.Reset();
		removalQueued = false;
		lastSampleMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);

		skeleton = std::move(a_skeleton);
		anim = std::move(a_anim);
		currentFile = std::move(a_file);
		localTime = 0.0f;
		hasPose = blendFromValid;
		lastSessionTick = {};
		if (!playbackSession) {
			syncGroup = std::make_shared<SyncGroup>();	// new clip owns the clock if not in a scene
		}

		const int numJoints = static_cast<int>(nextJointCount);
		samplingContext.Resize(numJoints);
		localPose.resize(skeleton->data->num_soa_joints());
		outputPose.assign(numJoints, ozz::math::Float4x4::identity());
		overrideBlendStates.assign(numJoints, {});
		if (blendFromValid) {
			// Two commands can replace playback before any compose. The last displayed pose is still
			// the handoff source in that case, not this new clip's as-yet-unsampled first frame.
			displayedPose = blendFromPose;
			displayedDriven = blendFromDriven;
		} else {
			displayedPose.assign(numJoints, ozz::math::Float4x4::identity());
			displayedDriven.assign(numJoints, 0);
		}
		rigIndexByJoint.assign(numJoints, UINT16_MAX);
		if (!sameSkeleton || referencePose.size() != nextJointCount) {
			referencePose.assign(numJoints, ozz::math::Float4x4::identity());
			const auto restPose = skeleton->data->joint_rest_poses();
			UnpackSoaTransforms({ restPose.data(), restPose.size() },
				{ referencePose.data(), referencePose.size() }, skeleton->data.get());

			jointMap.clear();
			auto jointNames = skeleton->data->joint_names();
			for (size_t i = 0; i < jointNames.size(); i++) {
				jointMap[ToLower(jointNames[i])] = static_cast<uint16_t>(i);
			}
		}

		clipPoseFilter.Bind(currentFile, jointMap);
		InvalidateBinding();
	}

	void Graph::InvalidateBinding()
	{
		cachedModelNode.store(nullptr, std::memory_order_relaxed);
		cachedRig = nullptr;
		cachedBoneCount = 0;
		cachedLocalData = nullptr;
		cachedRigBoneCount = 0;
		binding.clear();
		basePoseRevision = 0;
		evaluatedBinding.Clear();
#ifdef OSF_ANIMATION_SMOKE
		stampProbeValid = false;
#endif
	}

	void Graph::SetPosePolicy(PoseMode a_mode, float a_weight, std::string a_roleName)
	{
		poseMode = a_mode;
		poseWeight = std::isfinite(a_weight) ? std::clamp(a_weight, 0.0f, 1.0f) : 1.0f;
		roleName = std::move(a_roleName);
		loggedAdditivePlayback = false;
		basePoseRevision = 0;
	}

	void Graph::SetPreserveBones(const std::vector<std::string>& a_bones)
	{
		preserveBones.clear();
		preserveBones.reserve(a_bones.size());
		for (const auto& bone : a_bones) {
			if (!bone.empty()) {
				preserveBones.emplace(ToLower(bone));
			}
		}

		// The binding is the write policy; rebuild even if the rig is unchanged.
		InvalidateBinding();
	}

	void Graph::SetBoneMask(const std::string& a_maskName)
	{
		const BoneMask::Mask* next = a_maskName.empty() ? nullptr : BoneMask::Find(a_maskName);
		if (!a_maskName.empty() && !next) {
			REX::WARN("[Anim] unknown bone mask '{}' — playing unmasked (known: {})",
				a_maskName, BoneMask::KnownList());
		}
		if (next == boneMask) {
			return;
		}
		boneMask = next;
		loggedMaskBind = false;
		InvalidateBinding();
	}

	bool Graph::ResolveAndBind(const RE::BGSModelNode* a_expectedModelNode)
	{
		// cachedModelNode is the stamp hook's match key; once the chain stops resolving the address may be reused.
		const auto fail = [this, a_expectedModelNode]() {
			InvalidateBinding();
			// Compose hook expected this node: composes run unstamped (a visible vanilla-pose frame).
			if (a_expectedModelNode) {
				composeResolveFailCount++;
				if (composeResolveFailCount == 1 || (composeResolveFailCount & 255u) == 0) {
					REX::TRACE("[Anim] compose resolve FAILED — actor {:08X} unstamped this compose (#{}, blendPhase {})",
						target ? target->formID : 0, composeResolveFailCount, static_cast<int>(blendPhase));
				}
			}
			return false;
		};

		auto* refr = target.get();
		if (!refr || !skeleton) {
			return fail();
		}

		// refr -> data3D -> BSFadeNode -> BGSModelNode -> rig -> local buffer.
		RE::NiPointer<RE::BSFadeNode> root;
		{
			auto loadedData = refr->loadedData.LockRead();
			if (*loadedData == nullptr) {
				return fail();
			}
			root.reset(static_cast<RE::BSFadeNode*>((*loadedData)->data3D.get()));
		}
		if (!root) {
			return fail();
		}

		auto* modelNode = root->bgsModelNode.get();
		if (!modelNode) {
			return fail();
		}
		if (a_expectedModelNode && modelNode != a_expectedModelNode) {
			// Another skeleton hit the game-wide compose hook while we were unbound; wait for ours.
			return false;
		}

		auto* rig = modelNode->rig;
		if (!rig || !rig->local || !rig->local->data) {
			return fail();
		}

		const auto* previousModelNode = cachedModelNode.load(std::memory_order_relaxed);
		// Identity includes the buffer base and rigBoneCount: a modelNode reused at the same address with a
		// smaller buffer would otherwise keep rig indices past its end.
		if (modelNode == previousModelNode && rig == cachedRig
			&& rig->local->data == cachedLocalData
			&& modelNode->nodes.size() == cachedBoneCount
			&& GetRigBoneCount(modelNode) == cachedRigBoneCount) {
			return !binding.empty();
		}

		// Different modelNode = 3D rebuilt under us (e.g. equipment restore at scene end).
		if (previousModelNode && previousModelNode != modelNode) {
			REX::TRACE("[Anim] rig REBIND — modelNode {} -> {} (3d rebuilt; blendPhase {})",
				static_cast<const void*>(previousModelNode), static_cast<const void*>(modelNode),
				static_cast<int>(blendPhase));
		}
		// Same node, changed identity = node table / rig buffer mutated in place (helmet, props).
		if (previousModelNode == modelNode && loggedBind) {
			REX::TRACE("[Anim] rig re-bind — same modelNode, identity changed (nodes {} -> {}, rigBones {} -> {})",
				cachedBoneCount, modelNode->nodes.size(), cachedRigBoneCount, GetRigBoneCount(modelNode));
		}

		cachedModelNode.store(modelNode, std::memory_order_relaxed);
		cachedRig = rig;
		cachedBoneCount = modelNode->nodes.size();
		cachedLocalData = rig->local->data;
		cachedRigBoneCount = GetRigBoneCount(modelNode);
		liveBaseCache.BindRig(reinterpret_cast<const float*>(cachedLocalData), cachedRigBoneCount);
		binding.clear();
		binding.reserve(cachedBoneCount);
		std::fill(rigIndexByJoint.begin(), rigIndexByJoint.end(), UINT16_MAX);

		uint32_t skippedNonBody = 0;
		uint32_t skippedPreserved = 0;
		uint32_t skippedMasked = 0;
		for (uint32_t i = 0; i < modelNode->nodes.size(); i++) {
			const auto& entry = modelNode->nodes[i];
			if (!entry.node) {
				continue;
			}
			const char* name = entry.node->name.c_str();
			if (!name) {
				continue;
			}
			const auto lowerName = ToLower(name);
			if (auto iter = jointMap.find(lowerName); iter != jointMap.end() && entry.rigIndex < cachedRigBoneCount) {
				rigIndexByJoint[iter->second] = entry.rigIndex;
			}
			if (preserveBones.contains(lowerName)) {
				skippedPreserved++;
				continue;
			}
			if (skeleton->IsNonBodyRigNode(lowerName)) {
				skippedNonBody++;
				continue;
			}
			if (auto iter = jointMap.find(lowerName); iter != jointMap.end()) {
				if (entry.rigIndex >= cachedRigBoneCount) {
					continue;  // node maps to a rig slot outside the live buffer; never stamp it
				}
				float boneWeight = 1.0f;
				if (boneMask) {
					const auto mit = boneMask->weights.find(lowerName);
					if (mit == boneMask->weights.end()) {
						skippedMasked++;
						boneWeight = 0.0f;
					} else {
						boneWeight = mit->second;
					}
				}
				// Outgoing-only bones remain bound during the crossfade so a narrower mask releases
				// them to vanilla over the blend, rather than dropping the torso/head in one frame.
				const bool retiring = poseMode == PoseMode::kOverride && blendPhase == BlendPhase::kIn &&
					blendFromValid && iter->second < blendFromDriven.size() && blendFromDriven[iter->second];
				if (boneWeight <= 0.0f && !retiring) {
					continue;
				}
				binding.push_back({ entry.rigIndex, iter->second, boneWeight });
			}
		}
		if (++bindingRevision == 0) {
			++bindingRevision;
		}
		// A compose-time rebind may precede evaluation. Keep each joint's last proven base.
		basePoseRevision = 0;
		evaluatedBinding.Clear();
#ifdef OSF_ANIMATION_SMOKE
		stampProbeValid = false;
#endif

		if (!loggedBind) {
			loggedBind = true;
			REX::DEBUG("[Anim] rig bind — {}/{} mapped body bones matched skeleton joints ({} preserved, {} face/eye/morph nodes skipped)",
				binding.size(), cachedBoneCount, skippedPreserved, skippedNonBody);
		}
		if (poseMode == PoseMode::kAdditive && !loggedAdditivePlayback) {
			loggedAdditivePlayback = true;
			REX::DEBUG("[Anim] additive playback — actor {:08X}, role '{}', pose weight {:.3f}, {} driven bone(s), {} preserved bone(s)",
				target ? target->formID : 0, roleName.empty() ? "<anonymous>" : roleName,
				poseWeight, binding.size(), skippedPreserved);
		}
		if (boneMask && !loggedMaskBind) {
			loggedMaskBind = true;
			REX::DEBUG("[Anim] bone mask '{}' — actor {:08X}, role '{}': {} driven bone(s){}, {} left engine-driven",
				boneMask->id, target ? target->formID : 0, roleName.empty() ? "<anonymous>" : roleName,
				binding.size(), boneMask->feathered ? " (feathered seam)" : "", skippedMasked);
		}

		return !binding.empty();
	}

	void Graph::BeginFadeOut()
	{
		if (blendPhase == BlendPhase::kOut) {
			return;
		}
		blendPhase = BlendPhase::kOut;
		blendClock.Reset();
		removalQueued = false;
		fadeOutBeganMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		// Drop the node cache: if sampling stops mid-fade, a stale cachedModelNode could match a reused
		// address and stamp a foreign rig. A live fade re-binds on the next Sample.
		InvalidateBinding();
	}

	void Graph::DetachAndFadeOut()
	{
		playbackSession = nullptr;
		participantIndex = -1;
		syncGroup = std::make_shared<SyncGroup>();  // solo group of 1
		syncGroup->clock.time = localTime;

		// Hand C_Head back on the first teardown frame: blending it through the fade lets facial/equipment
		// rebuilds cache a half-OSF head pose (stuck on NPCs). BeginFadeOut's rebind picks this up.
		preserveBones.emplace("c_head");

		BeginFadeOut();
	}
	bool Graph::IsFadedOut() const
	{
		return blendPhase == BlendPhase::kOut && blendClock.time >= blendDuration;
	}

	bool Graph::IsStranded(std::int64_t a_nowMs) const
	{
		constexpr std::int64_t kFadeSlackMs = 2000;  // beyond the ramp before a wall-clock fade counts as stranded
		constexpr std::int64_t kStarvedMs = 5000;    // unsampled this long (game running) = engine dropped the actor
		if (blendPhase == BlendPhase::kOut && fadeOutBeganMs > 0) {
			const auto rampMs = static_cast<std::int64_t>(blendDuration * 1000.0f);
			return a_nowMs - fadeOutBeganMs > rampMs + kFadeSlackMs;
		}
		const std::int64_t lastSample = lastSampleMs.load(std::memory_order_relaxed);
		return lastSample != 0 && a_nowMs - lastSample > kStarvedMs;
	}

	void Graph::Sample(float a_deltaTime, const void* a_token)
	{
		if (++enginePoseRevision == 0) {
			++enginePoseRevision;
		}
		// One clock read per Sample (~7x/frame per graph): heartbeat, blend clock, session and solo clocks share it.
		const std::int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		lastSampleMs.store(nowMs, std::memory_order_relaxed);

		if (blendPhase != BlendPhase::kNone && blendClock.ShouldAdvance(a_token, nowMs)) {
			blendClock.time += a_deltaTime;
		}

		// A segment switch clears the binding, so the new clip binds again in this call.
		if (playbackSession) {
			const auto tick = OSF_PROFILE_CALL("Anim.Sample.Advance", playbackSession->Advance(a_token, a_deltaTime, nowMs));
			if (tick.stage != appliedStage && participantIndex >= 0 && tick.stage < playbackSession->stages.size()) {
				// Clip state rebuild on a job thread, under the manager (shared) and graph locks.
				OSF_PROFILE_SCOPE("Anim.Sample.StageSwitch");
				const auto& stage = playbackSession->stages[tick.stage];
				const auto& slot = stage.participants[participantIndex];
				SetAnimation(slot.skeleton, slot.anim, slot.file);
				SetPosePolicy(stage.poseModes[participantIndex], stage.poseWeights[participantIndex], roleName);
				SetBoneMask(stage.masks[participantIndex]);
				blendDuration = stage.blendIn;
				scenePlacement = AddPlacement(stage.placements[participantIndex], alignDelta);
				appliedStage = tick.stage;
			}
			localTime = tick.time;
			lastSessionTick = tick;
			// Bound the sample to this participant's clip rather than the stage's reference duration.
			if (anim && anim->data && anim->data->duration() > 0.0f) {
				localTime = tick.SampleTime(anim->data->duration());
			}
		}

		if (!anim || !skeleton) {
			return;
		}

		if (!OSF_PROFILE_CALL("Anim.Sample.ResolveAndBind", ResolveAndBind())) {
			return;
		}
		// Sample runs only after the engine evaluated this actor, authorizing capture for this binding generation.
		evaluatedBinding.Mark(enginePoseRevision, bindingRevision);

		const float duration = anim->data->duration();
		if (duration <= 0.0f) {
			return;
		}

		// Only the owner token advances solo time (e.g. 1st/3rd person graphs both report).
		if (!playbackSession && syncGroup) {
			OSF_PROFILE_SCOPE("Anim.Sample.SoloClock");
			OSF_PROFILE_LOCK(std::scoped_lock, sgl, "Lock.SyncGroup", syncGroup->lock);
			auto& clk = syncGroup->clock;
			if (clk.ShouldAdvance(a_token, nowMs)) {
				clk.time += a_deltaTime * syncGroup->speed.load(std::memory_order_relaxed);
			}
			localTime = lastSessionTick.SampleTime(duration, clk.time);
		}

		// Sampling is deferred to StampPose (once per frame); this only advances time/stage/cues and keeps
		// the binding warm.
	}

	bool Graph::StampPose(const RE::BGSModelNode* a_modelNode)
	{
		if (a_modelNode != cachedModelNode.load(std::memory_order_relaxed) ||
			binding.empty() || !anim || !skeleton ||
			outputPose.size() != referencePose.size()) {
			return false;
		}
		// Helmet/prop patches mutate the node table (and may remap rig slots) at the same address before
		// Sample notices; stamping the old binding would scramble the frame, so re-bind now.
		{
			auto* liveRig = a_modelNode->rig;
			const bool stale = !liveRig || !liveRig->local || liveRig->local->data != cachedLocalData ||
			                   a_modelNode->nodes.size() != cachedBoneCount ||
			                   GetRigBoneCount(a_modelNode) != cachedRigBoneCount;
			if (stale) {
				OSF_PROFILE_SCOPE("Anim.Stamp.StaleRebind");
				const auto prevNodes = cachedBoneCount;
				staleStampRebindCount++;
				if (!ResolveAndBind(a_modelNode)) {
					REX::TRACE("[Anim] stamp SKIPPED — node-table mutation and re-bind failed (actor {:08X}, mutation #{}, nodes {} -> {})",
						target ? target->formID : 0, staleStampRebindCount, prevNodes, a_modelNode->nodes.size());
					return false;
				}
				REX::TRACE("[Anim] compose re-bound after node-table mutation — actor {:08X}, mutation #{}, nodes {} -> {}, {} driven bone(s)",
					target ? target->formID : 0, staleStampRebindCount, prevNodes, cachedBoneCount, binding.size());
			}
		}

		// Slots hold the engine's live pose for this frame, so blends are against what the actor would do.
		float weight = 1.0f;
		if (blendPhase == BlendPhase::kIn) {
			weight = blendDuration > 0.0f ? std::min(blendClock.time / blendDuration, 1.0f) : 1.0f;
		} else if (blendPhase == BlendPhase::kOut) {
			weight = blendDuration > 0.0f ? 1.0f - std::min(blendClock.time / blendDuration, 1.0f) : 0.0f;
			if (weight <= 0.0f) {
				return false;
			}
		}
		const float duration = anim->data->duration();
		if (duration <= 0.0f) {
			return false;
		}
		ozz::animation::SamplingJob job;
		job.animation = anim->data.get();
		job.context = &samplingContext;
		job.ratio = localTime / duration;
		job.output = ozz::make_span(localPose);
		OSF_PROFILE_GAUGE("Anim.Stamp.BoundBones", binding.size());
		if (!OSF_PROFILE_CALL("Anim.Stamp.OzzSample", job.Run())) {
			if (!loggedSampleFail) {
				loggedSampleFail = true;
				REX::ERROR("[Anim] ozz SamplingJob failed validation (anim tracks={}, context max={}, output soa={})",
					anim->data->num_tracks(), samplingContext.max_tracks(), localPose.size());
			}
			return false;
		}
		{
			OSF_PROFILE_SCOPE("Anim.Stamp.Unpack");
			UnpackSoaTransforms({ localPose.data(), localPose.size() }, { outputPose.data(), outputPose.size() }, skeleton->data.get());
		}
		if (clipPoseFilter.Bound()) {
			// Third-party code under the manager and graph locks; its cost gets its own scope.
			OSF_PROFILE_SCOPE("Anim.Stamp.ClipPose");
			if (!clipPoseFilter.Apply(target ? target->formID : 0, localTime, reinterpret_cast<float*>(outputPose.data()))) {
				REX::ERROR("[API] clip pose callback for '{}' left a non-finite transform — callback dropped until the clip restarts (actor {:08X})",
					currentFile, target ? target->formID : 0);
				UnpackSoaTransforms({ localPose.data(), localPose.size() }, { outputPose.data(), outputPose.size() }, skeleton->data.get());
			}
		}

		auto* rig = a_modelNode->rig;
		if (!rig || !rig->local || !rig->local->data) {
			return false;
		}
		float* buf = reinterpret_cast<float*>(rig->local->data);

		// Bound every write: the rig can shrink between bind and stamp.
		const uint16_t rigBoneCount = GetRigBoneCount(a_modelNode);
		if (buf != cachedLocalData || rigBoneCount != cachedRigBoneCount) return false;
		// Read the evaluated rig before writing any joints. Repeated composes in one update
		// always use the same base, including handoffs that rebind before the next evaluation.
		if (basePoseRevision != enginePoseRevision) {
			OSF_PROFILE_SCOPE("Anim.Stamp.LiveBase");
			if (evaluatedBinding.IsCurrent(enginePoseRevision, bindingRevision)) {
				liveBaseCache.CaptureEvaluated(binding);
			} else {
				++rebindBaseCarryCount;
				if (rebindBaseCarryCount == 1 || (rebindBaseCarryCount & 63u) == 0) {
					REX::TRACE("[Anim] live-base capture deferred — binding has no post-engine evaluation (actor {:08X}, #{})",
						target ? target->formID : 0, rebindBaseCarryCount);
				}
			}
			basePoseRevision = enginePoseRevision;
		}

		std::fill(displayedDriven.begin(), displayedDriven.end(), 0);
		hasPose = false;
#ifdef OSF_ANIMATION_SMOKE
		stampProbeValid = false;
#endif
		const auto recordWrite = [&](const float* a_slot, const BoundBone& a_bound, bool a_driven) {
			liveBaseCache.RecordWrite(a_bound.rigIndex, a_slot);
			if (a_driven) {
				std::memcpy(&displayedPose[a_bound.jointIndex], a_slot, 16 * sizeof(float));
				displayedDriven[a_bound.jointIndex] = 1;
				hasPose = true;
			}
#ifdef OSF_ANIMATION_SMOKE
			if (!stampProbeValid) {
				std::memcpy(stampProbe.data(), a_slot, sizeof(stampProbe));
				stampProbeValid = true;
			}
#endif
		};

		OSF_PROFILE_SCOPE("Anim.Stamp.Write");
		bool allHaveBase = true;
		const float effectiveWeight = PoseMath::EffectiveWeight(weight, poseWeight);
		const bool hasSnapshot = blendPhase == BlendPhase::kIn && blendFromValid;
		for (const auto& bound : binding) {
			if (bound.rigIndex >= rigBoneCount) {
				allHaveBase = false;
				continue;
			}
			const float* base = liveBaseCache.Base(bound.jointIndex);
			if (!base) allHaveBase = false;
			float* slot = buf + static_cast<std::size_t>(bound.rigIndex) * 16;
			const float* sample = reinterpret_cast<const float*>(&outputPose[bound.jointIndex]);
			if (poseMode == PoseMode::kAdditive) {
				if (!base) continue;
				const float strength = effectiveWeight * bound.weight;
				PoseMath::WriteAdditive(slot, base,
					reinterpret_cast<const float*>(&referencePose[bound.jointIndex]), sample, strength);
				recordWrite(slot, bound, strength > 0.0f);
			} else {
				// A snapshot can hold an outgoing joint before the new binding is evaluated.
				const bool fromSnapshot = hasSnapshot && blendFromDriven[bound.jointIndex];
				const float strength = poseWeight * bound.weight;
				if (PoseMath::WriteOverrideTransition(slot, base, sample,
					fromSnapshot ? reinterpret_cast<const float*>(&blendFromPose[bound.jointIndex]) : nullptr,
					weight, strength, &overrideBlendStates[bound.jointIndex])) {
					recordWrite(slot, bound, strength > 0.0f || (fromSnapshot && (weight < 1.0f || !base)));
				}
			}
		}
		if (blendPhase == BlendPhase::kIn && weight >= 1.0f && allHaveBase) {
			blendPhase = BlendPhase::kNone;
		}

		if (!loggedFirstApply) {
			loggedFirstApply = true;
			REX::TRACE("[Anim] first pose stamped pre-compose ({} bones)", binding.size());
		}
		return hasPose;
	}
}
