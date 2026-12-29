#include "Graph.h"

#include "Animation/PoseMath.h"
#include "Animation/Scene.h"
#include "Profiling/Profile.h"
#include "Util/MonotonicClock.h"
#include "Util/Actor3D.h"
#include "Util/StringUtil.h"

#include "ozz/base/span.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace OSF::Animation
{
	using OSF::Util::ToLower;

	ParticipantPlacement Graph::EffectiveScenePlacement() const
	{
		if (participant.hasBlendFromPlacement && layer.blendPhase == BlendPhase::kIn && layer.blendFromValid) {
			const float w = layer.blendDuration > 0.0f
				? PoseMath::SmoothStep(layer.blendClock.time / layer.blendDuration)
				: 1.0f;
			if (w < 1.0f) {
				return LerpPlacement(participant.blendFromPlacement, participant.scenePlacement, w);
			}
		}
		return participant.scenePlacement;
	}

	void Graph::CaptureDisplayedVelocities(std::vector<PoseMath::PoseVelocity>& a_out) const
	{
		const std::size_t jointCount = layer.displayedPose.size();
		if (!layer.hasPose || jointCount == 0 || layer.displayedDriven.size() != jointCount) {
			a_out.clear();
			return;
		}
		if (layer.hasPrevDisplayed &&
			layer.prevDisplayedPose.size() == jointCount &&
			layer.prevDisplayedDriven.size() == jointCount &&
			layer.displayedPoseMs > layer.prevDisplayedPoseMs) {
			const float dt = static_cast<float>(layer.displayedPoseMs - layer.prevDisplayedPoseMs) * 0.001f;
			if (dt >= 0.002f && dt <= 0.100f) {
				a_out.resize(jointCount);
				for (std::size_t i = 0; i < jointCount; ++i) {
					if (layer.displayedDriven[i] && layer.prevDisplayedDriven[i]) {
						a_out[i] = PoseMath::ComputePoseVelocity(
							reinterpret_cast<const float*>(&layer.prevDisplayedPose[i]),
							reinterpret_cast<const float*>(&layer.displayedPose[i]),
							dt);
					} else {
						a_out[i] = {};
					}
				}
				return;
			}
		}
		// Back-to-back replacement before a second frame composes: carry decayed prior velocity.
		if (!layer.hasPrevDisplayed && layer.blendPhase == BlendPhase::kIn && layer.blendFromValid &&
			layer.blendFromVelocity.size() == jointCount) {
			const float lambda = layer.blendDuration > 1e-4f ? (4.0f / layer.blendDuration) : 16.0f;
			const float decay = layer.blendClock.time > 0.0f ? std::exp(-lambda * layer.blendClock.time) : 1.0f;
			a_out.resize(jointCount);
			for (std::size_t i = 0; i < jointCount; ++i) {
				const auto& v = layer.blendFromVelocity[i];
				a_out[i] = { v.vx * decay, v.vy * decay, v.vz * decay, v.wx * decay, v.wy * decay, v.wz * decay };
			}
			return;
		}
		a_out.clear();
	}

	void Graph::PrepareBlendSource()
	{
		if (!layer.hasPose) {
			layer.preparedBlendSource.Clear();
			participant.hasPreparedBlendWorld = false;
			return;
		}
		std::vector<PoseMath::PoseVelocity> velocities;
		CaptureDisplayedVelocities(velocities);
		layer.preparedBlendSource.Capture(layer.displayedPose, layer.displayedDriven, &velocities);
		if (participant.playbackSession && participant.playbackSession->anchored && participant.hasLiveScenePlacement) {
			const auto active = EffectiveScenePlacement();
			participant.preparedBlendWorld = PlacementToWorld(
				participant.playbackSession->anchorPos, participant.playbackSession->anchorHeading, active);
			participant.preparedBlendHeading = participant.playbackSession->anchorHeading + active.heading;
			participant.hasPreparedBlendWorld = true;
		} else {
			participant.hasPreparedBlendWorld = false;
		}
	}

	void Graph::SetAnimation(std::shared_ptr<const OzzSkeleton> a_skeleton, std::shared_ptr<const OzzAnimation> a_anim, std::string a_file)
	{
		if (++layer.playbackRevision == 0) {
			++layer.playbackRevision;  // reserve zero for a graph that has never started
		}

		const auto nextJointCount = static_cast<std::size_t>(a_skeleton->data->num_joints());
		const bool sameSkeleton = layer.skeleton == a_skeleton;  // rest pose and joint names are immutable per skeleton
		bool sameJointLayout = sameSkeleton;
		if (!sameJointLayout && layer.skeleton && layer.skeleton->data->num_joints() == a_skeleton->data->num_joints()) {
			const auto oldNames = layer.skeleton->data->joint_names();
			const auto newNames = a_skeleton->data->joint_names();
			sameJointLayout = std::equal(oldNames.begin(), oldNames.end(), newNames.begin(),
				[](const char* oldName, const char* newName) { return std::strcmp(oldName, newName) == 0; });
		}
		if (!sameJointLayout || rig.liveBaseCache.JointCount() != nextJointCount) {
			if (!sameJointLayout) {
				layer.preparedBlendSource.Clear();  // joint indices must retain their meaning, not just their count
				if (IsFirstPerson()) {
					// 1P live-base slots are keyed by skeleton jointIndex rather than physical rig index.
					rig.liveBaseCache.BindRig(nullptr, 0);
				}
			}
			rig.liveBaseCache.ResetJoints(nextJointCount);
		}
		// Crossfade from the on-screen pose: prepared before teardown on replacement, else captured live.
		if (layer.preparedBlendSource.Consume(nextJointCount, layer.blendFromPose, layer.blendFromDriven, &layer.blendFromVelocity)) {
			layer.blendFromValid = true;
		} else if (sameJointLayout && layer.hasPose && layer.displayedPose.size() == nextJointCount) {
			CaptureDisplayedVelocities(layer.blendFromVelocity);
			layer.blendFromPose = layer.displayedPose;
			layer.blendFromDriven = layer.displayedDriven;
			layer.blendFromValid = true;
		} else {
			layer.blendFromPose.clear();
			layer.blendFromDriven.clear();
			layer.blendFromVelocity.clear();
			layer.blendFromValid = false;
		}
		layer.prevDisplayedPose.clear();
		layer.prevDisplayedDriven.clear();
		layer.displayedPoseRevision = 0;
		layer.displayedPoseMs = 0;
		layer.prevDisplayedPoseMs = 0;
		layer.hasPrevDisplayed = false;
		layer.blendFromDrivesLowerBody = false;
		if (layer.blendFromValid) {
			for (const auto& [jointName, jointIdx] : a_skeleton->jointMap) {
				if (jointIdx < layer.blendFromDriven.size() && layer.blendFromDriven[jointIdx] &&
					BoneMask::IsLowerBodyBone(jointName)) {
					layer.blendFromDrivesLowerBody = true;
					break;
				}
			}
		}
		layer.blendPhase = BlendPhase::kIn;
		layer.blendClock.Reset();
		layer.removalQueued = false;
		lastSampleMs.store(static_cast<std::int64_t>(Util::MonotonicMs()), std::memory_order_relaxed);

		layer.skeleton = std::move(a_skeleton);
		layer.anim = std::move(a_anim);
		layer.currentFile = std::move(a_file);
		layer.localTime = 0.0f;
		layer.hasPose = layer.blendFromValid;
		layer.lastSessionTick = {};
		if (!participant.playbackSession) {
			participant.syncGroup = std::make_shared<SyncGroup>();  // new clip owns the clock if not in a scene
		}

		const int numJoints = static_cast<int>(nextJointCount);
		layer.samplingContext.Resize(numJoints);
		layer.localPose.resize(layer.skeleton->data->num_soa_joints());
		layer.outputPose.assign(numJoints, ozz::math::Float4x4::identity());
		layer.overrideBlendStates.assign(numJoints, {});
		if (layer.blendFromValid) {
			// Two commands can replace playback before any compose. The last displayed pose is still
			// the handoff source in that case, not this new clip's as-yet-unsampled first frame.
			layer.displayedPose = layer.blendFromPose;
			layer.displayedDriven = layer.blendFromDriven;
		} else {
			layer.displayedPose.assign(numJoints, ozz::math::Float4x4::identity());
			layer.displayedDriven.assign(numJoints, 0);
		}
		layer.stagedWrite.assign(numJoints, 0);
		rig.rigIndexByJoint.assign(numJoints, UINT16_MAX);

		layer.clipPoseFilter.Bind(layer.currentFile, layer.skeleton->jointMap);
		InvalidateBinding();
	}

	void Graph::ApplySegment(
		const PlaybackSession::SegmentData& a_stage,
		uint32_t                            a_stageIndex,
		int                                 a_participantIndex,
		const std::string&                  a_roleName)
	{
		const auto  idx = static_cast<std::size_t>(a_participantIndex);
		const auto& slot = a_stage.participants[idx];
		const bool  hadLivePlacement = participant.hasLiveScenePlacement;
		const auto  prevPlacement = EffectiveScenePlacement();
		SetPosePolicy(a_stage.poseModes[idx], a_stage.poseWeights[idx], a_roleName);
		SetPreserveBones(a_stage.preserveBones[idx]);
		SetBoneMask(a_stage.masks[idx]);
		SetAnimation(slot.skeleton, slot.anim, slot.file);
		layer.blendDuration = a_stage.blendIn;
		participant.scenePlacement = AddPlacement(a_stage.placements[idx], participant.alignDelta);
		participant.hasLiveScenePlacement = true;
		if (layer.blendFromValid) {
			if (participant.hasPreparedBlendWorld && participant.playbackSession && participant.playbackSession->anchored) {
				participant.blendFromPlacement = WorldToPlacement(
					participant.playbackSession->anchorPos, participant.playbackSession->anchorHeading,
					participant.preparedBlendWorld, participant.preparedBlendHeading);
				participant.hasBlendFromPlacement = true;
			} else if (hadLivePlacement) {
				participant.blendFromPlacement = prevPlacement;
				participant.hasBlendFromPlacement = true;
			} else {
				participant.hasBlendFromPlacement = false;
			}
		} else {
			participant.hasBlendFromPlacement = false;
		}
		participant.hasPreparedBlendWorld = false;
		participant.appliedStage = a_stageIndex;
	}

	void Graph::InvalidateBinding()
	{
		rig.cachedModelNode.store(nullptr, std::memory_order_relaxed);
		rig.cachedFadeNode.store(nullptr, std::memory_order_relaxed);
		rig.cachedRig = nullptr;
		rig.cachedBoneCount = 0;
		rig.cachedLocalData = nullptr;
		rig.cachedRigBoneCount = 0;
		rig.binding.clear();
		rig.nodeBinding.clear();
		rig.basePoseRevision = 0;
		rig.evaluatedBinding.Clear();
#ifdef OSF_ANIMATION_SMOKE
		rig.stampProbeValid = false;
#endif
	}

	void Graph::SetPosePolicy(PoseMode a_mode, float a_weight, std::string a_roleName)
	{
		layer.poseMode = a_mode;
		layer.poseWeight = std::isfinite(a_weight) ? std::clamp(a_weight, 0.0f, 1.0f) : 1.0f;
		layer.roleName = std::move(a_roleName);
		rig.loggedAdditivePlayback = false;
		rig.basePoseRevision = 0;
	}

	void Graph::SetPreserveBones(const std::vector<std::string>& a_bones)
	{
		if (a_bones.empty()) {
			if (layer.preserveBones.empty()) {
				return;
			}
			layer.preserveBones.clear();
			InvalidateBinding();
			return;
		}

		std::vector<std::string> next;
		next.reserve(a_bones.size());
		for (const auto& bone : a_bones) {
			if (!bone.empty()) {
				next.push_back(ToLower(bone));
			}
		}
		std::ranges::sort(next);
		const auto [first, last] = std::ranges::unique(next);
		next.erase(first, last);
		if (next == layer.preserveBones) {
			return;
		}

		layer.preserveBones = std::move(next);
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
		if (next == layer.boneMask) {
			return;
		}
		layer.boneMask = next;
		rig.loggedMaskBind = false;
		InvalidateBinding();
	}

	void Graph::SetSkeletonTarget(SkeletonTarget a_target)
	{
		if (rig.targetSkeleton.load(std::memory_order_relaxed) == a_target) {
			return;
		}
		rig.targetSkeleton.store(a_target, std::memory_order_relaxed);
		layer.preparedBlendSource.Clear();
		layer.blendFromPose.clear();
		layer.blendFromDriven.clear();
		layer.blendFromVelocity.clear();
		layer.prevDisplayedPose.clear();
		layer.prevDisplayedDriven.clear();
		layer.displayedPoseRevision = 0;
		layer.displayedPoseMs = 0;
		layer.prevDisplayedPoseMs = 0;
		layer.hasPrevDisplayed = false;
		layer.blendFromValid = false;
		layer.blendFromDrivesLowerBody = false;
		layer.hasPose = false;
		rig.liveBaseCache.BindRig(nullptr, 0);
		rig.liveBaseCache.ResetJoints(0);
		rig.loggedBind = false;
		rig.loggedFirstApply = false;
		rig.loggedMaskBind = false;
		InvalidateBinding();
	}

	bool Graph::BindFadeNode(RE::BSFadeNode* a_root)
	{
		if (!a_root || !layer.skeleton) {
			InvalidateBinding();
			return false;
		}
		if (a_root == rig.cachedFadeNode.load(std::memory_order_relaxed) && !rig.nodeBinding.empty()) {
			return true;
		}

		rig.cachedModelNode.store(nullptr, std::memory_order_relaxed);
		rig.cachedRig = nullptr;
		rig.cachedBoneCount = 0;
		rig.cachedLocalData = nullptr;
		rig.cachedRigBoneCount = 0;
		rig.binding.clear();
		rig.nodeBinding.clear();
		std::fill(rig.rigIndexByJoint.begin(), rig.rigIndexByJoint.end(), UINT16_MAX);

		const auto& referencePose = layer.skeleton->referencePose;
		const auto& jointMap = layer.skeleton->jointMap;
		std::vector<std::uint8_t> seenJoint(referencePose.size(), 0);
		std::vector<RE::NiAVObject*> queue;
		queue.reserve(128);
		queue.push_back(a_root);
		uint32_t skippedNonBody = 0;
		uint32_t skippedPreserved = 0;
		uint32_t skippedMasked = 0;
		for (std::size_t head = 0; head < queue.size(); ++head) {
			auto* obj = queue[head];
			if (!obj) {
				continue;
			}
			const char* name = obj->name.c_str();
			if (name && std::strcmp(name, "OSF_SceneProp") == 0) {
				continue;  // never bind bones inside attached scene props
			}
			if (name && name[0] != '\0') {
				auto& lowerName = rig.lowerNameScratch;
				ToLower(name, lowerName);
				if (std::ranges::binary_search(layer.preserveBones, lowerName)) {
					skippedPreserved++;
				} else if (layer.skeleton->IsNonBodyRigNode(lowerName)) {
					skippedNonBody++;
				} else if (auto iter = jointMap.find(lowerName);
					iter != jointMap.end() && iter->second < seenJoint.size() && !seenJoint[iter->second]) {
					seenJoint[iter->second] = 1;
					float boneWeight = 1.0f;
					if (layer.boneMask) {
						const auto mit = layer.boneMask->weights.find(lowerName);
						if (mit == layer.boneMask->weights.end()) {
							skippedMasked++;
							boneWeight = 0.0f;
						} else {
							boneWeight = mit->second;
						}
					}
					const bool retiring = layer.poseMode == PoseMode::kOverride && layer.blendPhase == BlendPhase::kIn &&
						layer.blendFromValid && iter->second < layer.blendFromDriven.size() && layer.blendFromDriven[iter->second];
					if (boneWeight > 0.0f || retiring) {
						rig.nodeBinding.push_back({ RE::NiPointer<RE::NiAVObject>{ obj }, iter->second, boneWeight });
					}
				}
			}
			if (auto* node = obj->GetAsNiNode(); node && node->children) {
				for (std::uint16_t i = 0; i < node->childrenSize; ++i) {
					if (auto* child = node->children[i]) {
						queue.push_back(child);
					}
				}
			}
		}

		rig.cachedFadeNode.store(a_root, std::memory_order_relaxed);
		rig.liveBaseCache.BindRig(reinterpret_cast<const float*>(a_root), referencePose.size());
		if (++rig.bindingRevision == 0) {
			++rig.bindingRevision;
		}
		rig.basePoseRevision = 0;
		rig.evaluatedBinding.Clear();
#ifdef OSF_ANIMATION_SMOKE
		rig.stampProbeValid = false;
#endif

		if (!rig.loggedBind) {
			rig.loggedBind = true;
			REX::DEBUG("[Anim] rig bind (1P NiNode) — {}/{} skeleton joints bound ({} preserved, {} face/eye/morph nodes skipped)",
				rig.nodeBinding.size(), jointMap.size(), skippedPreserved, skippedNonBody);
		}
		if (layer.poseMode == PoseMode::kAdditive && !rig.loggedAdditivePlayback) {
			rig.loggedAdditivePlayback = true;
			REX::DEBUG("[Anim] additive playback (1P) — actor {:08X}, role '{}', pose weight {:.3f}, {} driven bone(s), {} preserved bone(s)",
				target ? target->formID : 0, layer.roleName.empty() ? "<anonymous>" : layer.roleName,
				layer.poseWeight, rig.nodeBinding.size(), skippedPreserved);
		}
		if (layer.boneMask && !rig.loggedMaskBind) {
			rig.loggedMaskBind = true;
			REX::DEBUG("[Anim] bone mask '{}' (1P) — actor {:08X}, role '{}': {} driven bone(s){}, {} left engine-driven",
				layer.boneMask->id, target ? target->formID : 0, layer.roleName.empty() ? "<anonymous>" : layer.roleName,
				rig.nodeBinding.size(), layer.boneMask->feathered ? " (feathered seam)" : "", skippedMasked);
		}
		return !rig.nodeBinding.empty();
	}

	bool Graph::ResolveAndBind(const RE::BGSModelNode* a_expectedModelNode)
	{
		// cachedModelNode is the stamp hook's match key; once the chain stops resolving the address may be reused.
		const auto fail = [this, a_expectedModelNode]() {
			InvalidateBinding();
			// Compose hook expected this node: composes run unstamped (a visible vanilla-pose frame).
			if (a_expectedModelNode) {
				rig.composeResolveFailCount++;
				if (rig.composeResolveFailCount == 1 || (rig.composeResolveFailCount & 255u) == 0) {
					REX::TRACE("[Anim] compose resolve FAILED — actor {:08X} unstamped this compose (#{}, blendPhase {})",
						target ? target->formID : 0, rig.composeResolveFailCount, static_cast<int>(layer.blendPhase));
				}
			}
			return false;
		};

		auto* refr = target.get();
		if (!refr || !layer.skeleton) {
			return fail();
		}

		// refr -> 3P data3D or 1P Get3D(true) -> BSFadeNode -> BGSModelNode (3P) or NiNode tree (1P).
		const auto targetSkeleton = rig.targetSkeleton.load(std::memory_order_relaxed);
		const auto rawRoot = Util::ResolveActor3D(refr, targetSkeleton);
		auto* root = Util::GetAsFadeNode(rawRoot.get());
		if (!root) {
			return fail();
		}

		auto* modelNode = root->bgsModelNode.get();
		if (!modelNode) {
			if (targetSkeleton == SkeletonTarget::kFirstPerson) {
				// First-person skeletons have no BGSModelNode; BSFadeNode::Update composes NiAVObject::local directly.
				if (a_expectedModelNode) {
					return false;
				}
				return BindFadeNode(root);
			}
			return fail();
		}
		if (a_expectedModelNode && modelNode != a_expectedModelNode) {
			// Another skeleton hit the game-wide compose hook while we were unbound; wait for ours.
			return false;
		}

		auto* liveRig = modelNode->rig;
		if (!liveRig || !liveRig->local || !liveRig->local->data) {
			return fail();
		}

		const auto* previousModelNode = rig.cachedModelNode.load(std::memory_order_relaxed);
		// A compose-time recovery already found a stale or missing binding, even if the counts match.
		if (!a_expectedModelNode && modelNode == previousModelNode && !rig.binding.empty() && !rig.IsStale(*modelNode)) {
			return true;
		}

		// Different modelNode = 3D rebuilt under us (e.g. equipment restore at scene end).
		if (previousModelNode && previousModelNode != modelNode) {
			REX::TRACE("[Anim] rig REBIND — modelNode {} -> {} (3d rebuilt; blendPhase {})",
				static_cast<const void*>(previousModelNode), static_cast<const void*>(modelNode),
				static_cast<int>(layer.blendPhase));
		}
		// Same node, changed identity = node table / rig buffer mutated in place (helmet, props).
		if (previousModelNode == modelNode && rig.loggedBind) {
			REX::TRACE("[Anim] rig re-bind — same modelNode, identity changed (nodes {} -> {}, rigBones {} -> {})",
				rig.cachedBoneCount, modelNode->nodes.size(), rig.cachedRigBoneCount, modelNode->rigBoneCount);
		}

		rig.cachedModelNode.store(modelNode, std::memory_order_relaxed);
		rig.cachedFadeNode.store(nullptr, std::memory_order_relaxed);
		rig.cachedRig = liveRig;
		rig.cachedBoneCount = modelNode->nodes.size();
		rig.cachedLocalData = liveRig->local->data;
		rig.cachedRigBoneCount = modelNode->rigBoneCount;
		rig.liveBaseCache.BindRig(reinterpret_cast<const float*>(rig.cachedLocalData), rig.cachedRigBoneCount);
		rig.binding.clear();
		rig.nodeBinding.clear();
		rig.binding.reserve(rig.cachedBoneCount);
		std::fill(rig.rigIndexByJoint.begin(), rig.rigIndexByJoint.end(), UINT16_MAX);

		const auto& jointMap = layer.skeleton->jointMap;
		uint32_t skippedNonBody = 0;
		uint32_t skippedPreserved = 0;
		uint32_t skippedMasked = 0;
		for (uint32_t i = 0; i < modelNode->nodes.size(); ++i) {
			const auto& entry = modelNode->nodes[i];
			if (!entry.node) {
				continue;
			}
			const char* name = entry.node->name.c_str();
			if (!name) {
				continue;
			}
			auto& lowerName = rig.lowerNameScratch;
			ToLower(name, lowerName);
			const auto iter = jointMap.find(lowerName);
			if (iter != jointMap.end() && entry.rigIndex < rig.cachedRigBoneCount) {
				rig.rigIndexByJoint[iter->second] = entry.rigIndex;
			}
			if (std::ranges::binary_search(layer.preserveBones, lowerName)) {
				skippedPreserved++;
				continue;
			}
			if (layer.skeleton->IsNonBodyRigNode(lowerName)) {
				skippedNonBody++;
				continue;
			}
			if (iter != jointMap.end()) {
				if (entry.rigIndex >= rig.cachedRigBoneCount) {
					continue;  // node maps to a rig slot outside the live buffer; never stamp it
				}
				float boneWeight = 1.0f;
				if (layer.boneMask) {
					const auto mit = layer.boneMask->weights.find(lowerName);
					if (mit == layer.boneMask->weights.end()) {
						skippedMasked++;
						boneWeight = 0.0f;
					} else {
						boneWeight = mit->second;
					}
				}
				// Outgoing-only bones remain bound during the crossfade so a narrower mask releases
				// them to vanilla over the blend, rather than dropping the torso/head in one frame.
				const bool retiring = layer.poseMode == PoseMode::kOverride && layer.blendPhase == BlendPhase::kIn &&
					layer.blendFromValid && iter->second < layer.blendFromDriven.size() && layer.blendFromDriven[iter->second];
				if (boneWeight <= 0.0f && !retiring) {
					continue;
				}
				rig.binding.push_back({ entry.rigIndex, iter->second, boneWeight, i, entry.node->name });
			}
		}
		if (++rig.bindingRevision == 0) {
			++rig.bindingRevision;
		}
		// A compose-time rebind may precede evaluation. Keep each joint's last proven base.
		rig.basePoseRevision = 0;
		rig.evaluatedBinding.Clear();
#ifdef OSF_ANIMATION_SMOKE
		rig.stampProbeValid = false;
#endif

		if (!rig.loggedBind) {
			rig.loggedBind = true;
			REX::DEBUG("[Anim] rig bind ({}) — {}/{} mapped body bones matched skeleton joints ({} preserved, {} face/eye/morph nodes skipped)",
				rig.targetSkeleton.load(std::memory_order_relaxed) == SkeletonTarget::kFirstPerson ? "1P" : "3P",
				rig.binding.size(), rig.cachedBoneCount, skippedPreserved, skippedNonBody);
		}
		if (layer.poseMode == PoseMode::kAdditive && !rig.loggedAdditivePlayback) {
			rig.loggedAdditivePlayback = true;
			REX::DEBUG("[Anim] additive playback — actor {:08X}, role '{}', pose weight {:.3f}, {} driven bone(s), {} preserved bone(s)",
				target ? target->formID : 0, layer.roleName.empty() ? "<anonymous>" : layer.roleName,
				layer.poseWeight, rig.binding.size(), skippedPreserved);
		}
		if (layer.boneMask && !rig.loggedMaskBind) {
			rig.loggedMaskBind = true;
			REX::DEBUG("[Anim] bone mask '{}' — actor {:08X}, role '{}': {} driven bone(s){}, {} left engine-driven",
				layer.boneMask->id, target ? target->formID : 0, layer.roleName.empty() ? "<anonymous>" : layer.roleName,
				rig.binding.size(), layer.boneMask->feathered ? " (feathered seam)" : "", skippedMasked);
		}

		return !rig.binding.empty();
	}

	void Graph::BeginFadeOut()
	{
		if (layer.blendPhase == BlendPhase::kOut) {
			return;
		}
		layer.blendPhase = BlendPhase::kOut;
		layer.blendClock.Reset();
		layer.removalQueued = false;
		layer.fadeOutBeganMs = static_cast<std::int64_t>(Util::MonotonicMs());
		// Drop the node cache: if sampling stops mid-fade, a stale cachedModelNode could match a reused
		// address and stamp a foreign rig. A live fade re-binds on the next Sample.
		InvalidateBinding();
	}

	void Graph::DetachAndFadeOut()
	{
		const bool anchored = participant.playbackSession && participant.playbackSession->anchored;
		const bool isPlayer = target && target.get() == static_cast<RE::TESObjectREFR*>(RE::PlayerCharacter::GetSingleton());

		participant.playbackSession = nullptr;
		participant.participantIndex = -1;
		participant.hasLiveScenePlacement = false;
		participant.hasBlendFromPlacement = false;
		participant.syncGroup = std::make_shared<SyncGroup>();  // solo group of 1
		participant.syncGroup->clock.time = layer.localTime;

		// Hand C_Head back on the first teardown frame only for anchored NPCs: blending it through the
		// fade lets scene-end facial/equipment rebuilds cache a half-OSF head pose (stuck on NPCs).
		// Player and followActor scenes keep C_Head bound so it blends smoothly back to live look-at.
		if (PoseMath::ShouldReleaseHeadOnFadeOut(anchored, isPlayer)) {
			const auto it = std::ranges::lower_bound(layer.preserveBones, std::string_view{ "c_head" });
			if (it == layer.preserveBones.end() || *it != "c_head") {
				layer.preserveBones.emplace(it, "c_head");
			}
		}

		BeginFadeOut();
	}

	bool Graph::IsFadedOut() const
	{
		return layer.blendPhase == BlendPhase::kOut && layer.blendClock.time >= layer.blendDuration;
	}

	bool Graph::IsStranded(std::int64_t a_nowMs) const
	{
		constexpr std::int64_t kFadeSlackMs = 2000;  // beyond the ramp before a wall-clock fade counts as stranded
		constexpr std::int64_t kStarvedMs = 5000;    // unsampled this long (game running) = engine dropped the actor
		if (layer.blendPhase == BlendPhase::kOut && layer.fadeOutBeganMs > 0) {
			const auto rampMs = static_cast<std::int64_t>(layer.blendDuration * 1000.0f);
			return a_nowMs - layer.fadeOutBeganMs > rampMs + kFadeSlackMs;
		}
		const std::int64_t lastSample = lastSampleMs.load(std::memory_order_relaxed);
		return lastSample != 0 && a_nowMs - lastSample > kStarvedMs;
	}

	void Graph::Sample(float a_deltaTime, const void* a_token)
	{
		if (++rig.enginePoseRevision == 0) {
			++rig.enginePoseRevision;
		}
		// One clock read per Sample (~7x/frame per graph): heartbeat, blend clock, session and solo clocks share it.
		const auto nowMs = static_cast<std::int64_t>(Util::MonotonicMs());
		lastSampleMs.store(nowMs, std::memory_order_relaxed);

		if (layer.blendPhase != BlendPhase::kNone && layer.blendClock.ShouldAdvance(a_token, nowMs)) {
			layer.blendClock.time += a_deltaTime;
		}

		// A segment switch clears the binding, so the new clip binds again in this call.
		if (participant.playbackSession) {
			const auto tick = OSF_PROFILE_CALL("Anim.Sample.Advance", participant.playbackSession->Advance(a_token, a_deltaTime, nowMs));
			if (tick.stage != participant.appliedStage && participant.participantIndex >= 0 &&
				tick.stage < participant.playbackSession->stages.size()) {
				// Clip state rebuild on a job thread, under the manager (shared) and graph locks.
				OSF_PROFILE_SCOPE("Anim.Sample.StageSwitch");
				ApplySegment(participant.playbackSession->stages[tick.stage], tick.stage,
					participant.participantIndex, layer.roleName);
			}
			layer.localTime = tick.time;
			layer.lastSessionTick = tick;
			// Bound the sample to this participant's clip rather than the stage's reference duration.
			if (layer.anim && layer.anim->data && layer.anim->data->duration() > 0.0f) {
				layer.localTime = tick.SampleTime(layer.anim->data->duration());
			}
		}

		if (!layer.anim || !layer.skeleton) {
			return;
		}

		if (!OSF_PROFILE_CALL("Anim.Sample.ResolveAndBind", ResolveAndBind())) {
			return;
		}
		// Sample runs only after the engine evaluated this actor, authorizing capture for this binding generation.
		rig.evaluatedBinding.Mark(rig.enginePoseRevision, rig.bindingRevision);

		const float duration = layer.anim->data->duration();
		if (duration <= 0.0f) {
			return;
		}

		// Only the owner token advances solo time (e.g. 1st/3rd person graphs both report).
		if (!participant.playbackSession && participant.syncGroup) {
			OSF_PROFILE_SCOPE("Anim.Sample.SoloClock");
			OSF_PROFILE_LOCK(std::scoped_lock, sgl, "Lock.SyncGroup", participant.syncGroup->lock);
			auto& clk = participant.syncGroup->clock;
			if (clk.ShouldAdvance(a_token, nowMs)) {
				clk.time += a_deltaTime * participant.syncGroup->speed.load(std::memory_order_relaxed);
			}
			layer.localTime = layer.lastSessionTick.SampleTime(duration, clk.time);
		}

		// Sampling is deferred to StampPose (once per frame); this only advances time/stage/cues and keeps
		// the binding warm.
	}

	void Graph::ApplyTwistDrivers(std::vector<ozz::math::Float4x4>& a_pose, bool a_requireDriven) noexcept
	{
		if (!layer.skeleton || layer.skeleton->twistDrivers.empty()) {
			return;
		}
		OSF_PROFILE_SCOPE("Anim.Stamp.Twist");
		const auto& referencePose = layer.skeleton->referencePose;
		const std::size_t jointCount = a_pose.size();
		if (jointCount != referencePose.size()) {
			return;
		}
		if (a_requireDriven && layer.displayedDriven.size() != jointCount) {
			return;
		}
		for (const auto& td : layer.skeleton->twistDrivers) {
			if (td.twistJoint >= jointCount || td.driverJoint >= jointCount) {
				continue;
			}
			if (a_requireDriven && (!layer.displayedDriven[td.twistJoint] || !layer.displayedDriven[td.driverJoint])) {
				continue;
			}
			if (td.hasPrecomputedRefs) {
				PoseMath::ApplyTwistBone(
					reinterpret_cast<float*>(&a_pose[td.twistJoint]),
					td.twistRef,
					td.driverRefInv,
					reinterpret_cast<const float*>(&a_pose[td.driverJoint]),
					td.weight);
			} else {
				PoseMath::ApplyTwistBone(
					reinterpret_cast<float*>(&a_pose[td.twistJoint]),
					reinterpret_cast<const float*>(&referencePose[td.twistJoint]),
					reinterpret_cast<const float*>(&referencePose[td.driverJoint]),
					reinterpret_cast<const float*>(&a_pose[td.driverJoint]),
					td.weight);
			}
		}
	}

	bool Graph::SampleOutputPose(float& a_outWeight)
	{
		float weight = 1.0f;
		if (layer.blendPhase == BlendPhase::kIn) {
			const float raw = layer.blendDuration > 0.0f ? std::min(layer.blendClock.time / layer.blendDuration, 1.0f) : 1.0f;
			weight = PoseMath::SmoothStep(raw);
		} else if (layer.blendPhase == BlendPhase::kOut) {
			const float raw = layer.blendDuration > 0.0f ? 1.0f - std::min(layer.blendClock.time / layer.blendDuration, 1.0f) : 0.0f;
			if (raw <= 0.0f) {
				return false;
			}
			weight = PoseMath::SmoothStep(raw);
		}
		const float duration = layer.anim->data->duration();
		if (duration <= 0.0f) {
			return false;
		}
		ozz::animation::SamplingJob job;
		job.animation = layer.anim->data.get();
		job.context = &layer.samplingContext;
		job.ratio = layer.localTime / duration;
		job.output = ozz::make_span(layer.localPose);
		if (!OSF_PROFILE_CALL("Anim.Stamp.OzzSample", job.Run())) {
			if (!rig.loggedSampleFail) {
				rig.loggedSampleFail = true;
				REX::ERROR("[Anim] ozz SamplingJob failed validation (anim tracks={}, context max={}, output soa={})",
					layer.anim->data->num_tracks(), layer.samplingContext.max_tracks(), layer.localPose.size());
			}
			return false;
		}
		{
			OSF_PROFILE_SCOPE("Anim.Stamp.Unpack");
			UnpackSoaTransforms({ layer.localPose.data(), layer.localPose.size() },
				{ layer.outputPose.data(), layer.outputPose.size() }, layer.skeleton->data.get());
		}
		if (layer.clipPoseFilter.Bound()) {
			// Third-party code under the manager and graph locks; its cost gets its own scope.
			OSF_PROFILE_SCOPE("Anim.Stamp.ClipPose");
			if (!layer.clipPoseFilter.Apply(target ? target->formID : 0, layer.localTime, reinterpret_cast<float*>(layer.outputPose.data()))) {
				REX::ERROR("[API] clip pose callback for '{}' left a non-finite transform — callback dropped until the clip restarts (actor {:08X})",
					layer.currentFile, target ? target->formID : 0);
				UnpackSoaTransforms({ layer.localPose.data(), layer.localPose.size() },
					{ layer.outputPose.data(), layer.outputPose.size() }, layer.skeleton->data.get());
			}
		}
		// Full-body clips overwrite every driven twist bone in ComposeDisplayedPose; only pre-evaluate on
		// outputPose when a bone mask or preserveBones could leave a twist bone driven without its driver.
		if (layer.boneMask != nullptr || !layer.preserveBones.empty()) {
			ApplyTwistDrivers(layer.outputPose);
		}
		a_outWeight = weight;
		return true;
	}

	template <class Binding, class ValidFn>
	bool Graph::ComposeDisplayedPose(const Binding& a_binding, float a_weight, ValidFn&& a_isValid)
	{
		if (layer.hasPose && layer.displayedPoseRevision != 0 && rig.enginePoseRevision != layer.displayedPoseRevision) {
			layer.prevDisplayedPose = layer.displayedPose;
			layer.prevDisplayedDriven = layer.displayedDriven;
			layer.prevDisplayedPoseMs = layer.displayedPoseMs;
			layer.hasPrevDisplayed = true;
		}
		std::fill(layer.displayedDriven.begin(), layer.displayedDriven.end(), 0);
		std::fill(layer.stagedWrite.begin(), layer.stagedWrite.end(), 0);
		layer.hasPose = false;
#ifdef OSF_ANIMATION_SMOKE
		rig.stampProbeValid = false;
#endif

		// L0 Pass 1: compose the displayed pose entirely in OSF-owned memory (no engine rig writes yet).
		OSF_PROFILE_SCOPE("Anim.Stamp.Write");
		bool allHaveBase = true;
		const auto& referencePose = layer.skeleton->referencePose;
		const float effectiveWeight = PoseMath::EffectiveWeight(a_weight, layer.poseWeight);
		const bool hasSnapshot = layer.blendPhase == BlendPhase::kIn && layer.blendFromValid;
		const bool hasVelocities = hasSnapshot && layer.blendClock.time > 0.0f &&
			layer.blendFromVelocity.size() == layer.blendFromPose.size();
		for (const auto& bound : a_binding) {
			if (!a_isValid(bound)) {
				allHaveBase = false;
				continue;
			}
			const float* base = rig.liveBaseCache.Base(bound.jointIndex);
			if (!base) {
				allHaveBase = false;
			}
			float*       dst = reinterpret_cast<float*>(&layer.displayedPose[bound.jointIndex]);
			const float* sample = reinterpret_cast<const float*>(&layer.outputPose[bound.jointIndex]);
			if (layer.poseMode == PoseMode::kAdditive) {
				if (!base) {
					continue;
				}
				const float strength = effectiveWeight * bound.weight;
				PoseMath::WriteAdditive(dst, base,
					reinterpret_cast<const float*>(&referencePose[bound.jointIndex]), sample, strength);
				layer.stagedWrite[bound.jointIndex] = 1;
				if (strength > 0.0f) {
					layer.displayedDriven[bound.jointIndex] = 1;
					layer.hasPose = true;
				}
			} else {
				// A snapshot can hold an outgoing joint before the new binding is evaluated.
				const bool  fromSnapshot = hasSnapshot && layer.blendFromDriven[bound.jointIndex];
				const float strength = layer.poseWeight * bound.weight;
				float       extrapolated[16];
				const float* outgoing = nullptr;
				if (fromSnapshot) {
					const float* snap = reinterpret_cast<const float*>(&layer.blendFromPose[bound.jointIndex]);
					if (hasVelocities && layer.blendFromVelocity[bound.jointIndex].NonZero()) {
						PoseMath::ExtrapolateDeadBlend(extrapolated, snap,
							layer.blendFromVelocity[bound.jointIndex], layer.blendClock.time, layer.blendDuration);
						outgoing = extrapolated;
					} else {
						outgoing = snap;
					}
				}
				if (PoseMath::WriteOverrideTransition(dst, base, sample,
					outgoing, a_weight, strength, &layer.overrideBlendStates[bound.jointIndex])) {
					layer.stagedWrite[bound.jointIndex] = 1;
					if (strength > 0.0f || (fromSnapshot && (a_weight < 1.0f || !base))) {
						layer.displayedDriven[bound.jointIndex] = 1;
						layer.hasPose = true;
					}
				}
			}
		}

		// Keep procedural twist bones locked to the final blended/additive driver pose before flushing.
		ApplyTwistDrivers(layer.displayedPose, /*a_requireDriven*/ true);
		if (layer.hasPose && rig.enginePoseRevision != layer.displayedPoseRevision) {
			layer.displayedPoseMs = static_cast<std::int64_t>(Util::MonotonicMs());
			layer.displayedPoseRevision = rig.enginePoseRevision;
		}
		return allHaveBase;
	}

	bool Graph::StampPose(const RE::BGSModelNode* a_modelNode)
	{
		if (a_modelNode != rig.cachedModelNode.load(std::memory_order_relaxed) ||
			rig.binding.empty() || !layer.anim || !layer.skeleton ||
			layer.outputPose.size() != layer.skeleton->referencePose.size()) {
			return false;
		}
		float weight = 1.0f;
		if (!SampleOutputPose(weight)) {
			return false;
		}

		// Locomotion can leave its own pose on the nodes before the upper-body override runs.
		const bool mirrorNodes = !IsFirstPerson() && layer.poseMode == PoseMode::kOverride &&
			!BoneMask::DrivesLowerBody(layer.boneMask);
		// Helmet/prop patches mutate the node table (and may remap rig slots) at the same address before
		// Sample notices; stamping the old binding would scramble the frame, so re-bind now.
		if (rig.IsStale(*a_modelNode) || (mirrorNodes && !LiveBasePose::MatchesNodes(a_modelNode->nodes, rig.binding))) {
			OSF_PROFILE_SCOPE("Anim.Stamp.StaleRebind");
			const auto prevNodes = rig.cachedBoneCount;
			rig.staleStampRebindCount++;
			if (!ResolveAndBind(a_modelNode)) {
				REX::TRACE("[Anim] stamp SKIPPED — node-table mutation and re-bind failed (actor {:08X}, mutation #{}, nodes {} -> {})",
					target ? target->formID : 0, rig.staleStampRebindCount, prevNodes, a_modelNode->nodes.size());
				return false;
			}
			REX::TRACE("[Anim] compose re-bound after node-table mutation — actor {:08X}, mutation #{}, nodes {} -> {}, {} driven bone(s)",
				target ? target->formID : 0, rig.staleStampRebindCount, prevNodes, rig.cachedBoneCount, rig.binding.size());
		}

		OSF_PROFILE_GAUGE("Anim.Stamp.BoundBones", rig.binding.size());
		auto* locals = a_modelNode->rig->local->data;
		const uint16_t rigBoneCount = a_modelNode->rigBoneCount;

		// Read the evaluated rig before writing any joints. Repeated composes in one update
		// always use the same base, including handoffs that rebind before the next evaluation.
		if (rig.basePoseRevision != rig.enginePoseRevision) {
			OSF_PROFILE_SCOPE("Anim.Stamp.LiveBase");
			if (rig.evaluatedBinding.IsCurrent(rig.enginePoseRevision, rig.bindingRevision)) {
				rig.liveBaseCache.CaptureEvaluated(rig.binding);
			} else {
				++rig.rebindBaseCarryCount;
				if (rig.rebindBaseCarryCount == 1 || (rig.rebindBaseCarryCount & 63u) == 0) {
					REX::TRACE("[Anim] live-base capture deferred — binding has no post-engine evaluation (actor {:08X}, #{})",
						target ? target->formID : 0, rig.rebindBaseCarryCount);
				}
			}
			rig.basePoseRevision = rig.enginePoseRevision;
		}

		const bool allHaveBase = ComposeDisplayedPose(rig.binding, weight,
			[rigBoneCount](const BoundBone& a_bound) { return a_bound.rigIndex < rigBoneCount; });

		// L0 Pass 2: the rig and the fallback node update must see the same blended pose.
		for (const auto& bound : rig.binding) {
			if (!layer.stagedWrite[bound.jointIndex] || bound.rigIndex >= rigBoneCount) {
				continue;
			}
			const float* src = reinterpret_cast<const float*>(&layer.displayedPose[bound.jointIndex]);
			auto* nodeLocal = mirrorNodes ? &a_modelNode->nodes[bound.nodeIndex].node->local : nullptr;
			LiveBasePose::WriteRigLocal(locals[bound.rigIndex], src, nodeLocal);
			rig.liveBaseCache.RecordWrite(bound.rigIndex, src);
#ifdef OSF_ANIMATION_SMOKE
			if (!rig.stampProbeValid) {
				std::memcpy(rig.stampProbe.data(), src, sizeof(rig.stampProbe));
				rig.stampProbeValid = true;
			}
#endif
		}

		if (layer.blendPhase == BlendPhase::kIn && weight >= 1.0f && allHaveBase) {
			layer.blendPhase = BlendPhase::kNone;
		}

		if (!rig.loggedFirstApply) {
			rig.loggedFirstApply = true;
			REX::TRACE("[Anim] first pose stamped pre-compose ({} bones)", rig.binding.size());
		}
		return layer.hasPose;
	}

	bool Graph::StampNodePose(const RE::BSFadeNode* a_fadeNode, bool a_rootVerified)
	{
		static_assert(sizeof(RE::NiTransform) == 16 * sizeof(float));
		if (a_fadeNode != rig.cachedFadeNode.load(std::memory_order_relaxed) ||
			rig.nodeBinding.empty() || !layer.anim || !layer.skeleton ||
			layer.outputPose.size() != layer.skeleton->referencePose.size()) {
			return false;
		}
		if (!a_rootVerified) {
			const auto liveRoot = Util::ResolveActor3D(target.get(), SkeletonTarget::kFirstPerson);
			if (liveRoot.get() != static_cast<const RE::NiAVObject*>(a_fadeNode)) {
				InvalidateBinding();
				return false;
			}
		}
		// Rebind if any bound non-root child bone was detached by an in-place 1P mesh/weapon rebuild.
		OSF_PROFILE_SCOPE("Anim.Stamp.FirstPerson");
		for (const auto& bound : rig.nodeBinding) {
			if (!bound.node || (bound.node.get() != static_cast<const RE::NiAVObject*>(a_fadeNode) && !bound.node->parent)) {
				InvalidateBinding();
				if (!BindFadeNode(const_cast<RE::BSFadeNode*>(a_fadeNode))) {
					return false;
				}
				break;
			}
		}

		OSF_PROFILE_GAUGE("Anim.Stamp.BoundBones", rig.nodeBinding.size());
		float weight = 1.0f;
		if (!SampleOutputPose(weight)) {
			return false;
		}

		if (rig.basePoseRevision != rig.enginePoseRevision) {
			OSF_PROFILE_SCOPE("Anim.Stamp.LiveBase");
			if (rig.evaluatedBinding.IsCurrent(rig.enginePoseRevision, rig.bindingRevision)) {
				rig.liveBaseCache.CaptureEvaluatedIndexed(rig.nodeBinding, [](const BoundNode& a_bound) {
					return a_bound.node ? reinterpret_cast<const float*>(&a_bound.node->local) : nullptr;
				});
			} else {
				++rig.rebindBaseCarryCount;
				if (rig.rebindBaseCarryCount == 1 || (rig.rebindBaseCarryCount & 63u) == 0) {
					REX::TRACE("[Anim] live-base capture deferred (1P) — binding has no post-engine evaluation (actor {:08X}, #{})",
						target ? target->formID : 0, rig.rebindBaseCarryCount);
				}
			}
			rig.basePoseRevision = rig.enginePoseRevision;
		}

		const bool allHaveBase = ComposeDisplayedPose(rig.nodeBinding, weight,
			[](const BoundNode& a_bound) { return static_cast<bool>(a_bound.node); });

		const std::size_t jointCount = layer.skeleton->referencePose.size();
		for (const auto& bound : rig.nodeBinding) {
			if (!bound.node || !layer.stagedWrite[bound.jointIndex] || bound.jointIndex >= jointCount) {
				continue;
			}
			const float* src = reinterpret_cast<const float*>(&layer.displayedPose[bound.jointIndex]);
			std::memcpy(&bound.node->local, src, sizeof(RE::NiTransform));
			rig.liveBaseCache.RecordWrite(bound.jointIndex, src);
#ifdef OSF_ANIMATION_SMOKE
			if (!rig.stampProbeValid) {
				std::memcpy(rig.stampProbe.data(), src, sizeof(rig.stampProbe));
				rig.stampProbeValid = true;
			}
#endif
		}

		if (layer.blendPhase == BlendPhase::kIn && weight >= 1.0f && allHaveBase) {
			layer.blendPhase = BlendPhase::kNone;
		}

		if (!rig.loggedFirstApply) {
			rig.loggedFirstApply = true;
			REX::TRACE("[Anim] first pose stamped pre-compose (1P NiNode, {} bones)", rig.nodeBinding.size());
		}
		OSF_PROFILE_COUNTER("Anim.FirstPersonPoseApplied", layer.hasPose ? 1 : 0);
		return layer.hasPose;
	}
}
