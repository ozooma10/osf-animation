#pragma once

// The graph keeps one proven engine transform per skeleton joint across rig-slot rebinds.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace OSF::Animation::LiveBasePose
{
	// An attachment can reorder the table without changing the number of bones.
	template <class Nodes, class Binding>
	[[nodiscard]] bool MatchesNodes(const Nodes& nodes, const Binding& binding)
	{
		for (const auto& bone : binding) {
			if (bone.nodeIndex >= nodes.size()) return false;
			const auto& entry = nodes[bone.nodeIndex];
			if (entry.rigIndex != bone.rigIndex || !entry.node || entry.node->name != bone.name) return false;
		}
		return true;
	}

	template <class Transform>
	void WriteRigLocal(Transform& local, const float* pose, Transform* nodeLocal)
	{
		static_assert(sizeof(Transform) == 16 * sizeof(float));
		std::memcpy(&local, pose, sizeof(local));
		if (nodeLocal) {
			// A scene-graph update or rig rebuild can read the node between normal composes.
			// Keep its own scale, including any character or equipment scaling.
			nodeLocal->rotate = local.rotate;
			nodeLocal->translate = local.translate;
		}
	}

	class Cache
	{
	public:
		// Joint identities change at clip setup. Writes in the physical rig may still be ours.
		void ResetJoints(std::size_t a_jointCount)
		{
			_byJoint.assign(a_jointCount, {});
		}

		[[nodiscard]] std::size_t JointCount() const noexcept
		{
			return _byJoint.size();
		}

		void BindRig(const float* a_rig, std::size_t a_slotCount)
		{
			if (_rig != a_rig) {
				_bySlot.clear();
				_rig = a_rig;
			}
			_bySlot.resize(a_slotCount);
		}

		// The engine may rewrite only some bound slots. Across a remap, compare the bytes
		// at each physical slot and keep a skipped joint's own last proven base.
		template <class Binding>
		void CaptureEvaluated(const Binding& a_binding)
		{
			for (const auto& bone : a_binding) {
				if (bone.rigIndex >= _bySlot.size()) continue;
				const float* slot = _rig + static_cast<std::size_t>(bone.rigIndex) * 16;
				auto& write = _bySlot[bone.rigIndex];
				if (write.valid && std::memcmp(slot, write.pose.data(), sizeof(write.pose)) == 0) continue;
				auto& base = _byJoint[bone.jointIndex];
				std::memcpy(base.pose.data(), slot, sizeof(base.pose));
				base.valid = true;
				write.valid = false;
			}
		}

		// Indexed node-tree variant (for 1P skeletons without a flat BGSModelNode rig buffer).
		// Callers bind `_bySlot` sized to the skeleton joint count and key writes by `jointIndex`,
		// so mask/preserveBones rebinds on the same root never cross-wire slots between bones.
		template <class Binding, class ReadSlotFn>
		void CaptureEvaluatedIndexed(const Binding& a_binding, ReadSlotFn&& a_readSlot)
		{
			for (const auto& bone : a_binding) {
				if (bone.jointIndex >= _bySlot.size() || bone.jointIndex >= _byJoint.size()) continue;
				const float* slot = a_readSlot(bone);
				if (!slot) continue;
				auto& write = _bySlot[bone.jointIndex];
				if (write.valid && std::memcmp(slot, write.pose.data(), sizeof(write.pose)) == 0) continue;
				auto& base = _byJoint[bone.jointIndex];
				std::memcpy(base.pose.data(), slot, sizeof(base.pose));
				base.valid = true;
				write.valid = false;
			}
		}

		void RecordWrite(std::size_t a_rigIndex, const float* a_slot)
		{
			auto& write = _bySlot[a_rigIndex];
			std::memcpy(write.pose.data(), a_slot, sizeof(write.pose));
			write.valid = true;
		}

		[[nodiscard]] const float* Base(std::size_t a_joint) const
		{
			const auto& base = _byJoint[a_joint];
			return base.valid ? base.pose.data() : nullptr;
		}

	private:
		struct Transform {
			std::array<float, 16> pose{};
			bool valid = false;
		};
		std::vector<Transform> _byJoint;
		std::vector<Transform> _bySlot;
		const float* _rig = nullptr;
	};

	// An engine update authorizes only the binding generation it evaluated; a rebind invalidates it.
	class Evaluation
	{
	public:
		void Clear()
		{
			_engineRevision = 0;
			_bindingRevision = 0;
		}

		void Mark(std::uint64_t a_engineRevision, std::uint64_t a_bindingRevision)
		{
			_engineRevision = a_engineRevision;
			_bindingRevision = a_bindingRevision;
		}

		[[nodiscard]] bool IsCurrent(std::uint64_t a_engineRevision,
			std::uint64_t a_bindingRevision) const
		{
			return _engineRevision == a_engineRevision &&
			       _bindingRevision == a_bindingRevision;
		}

	private:
		std::uint64_t _engineRevision = 0;
		std::uint64_t _bindingRevision = 0;
	};
}
