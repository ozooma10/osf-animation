#include "Animation/ClipPoseFilter.h"

#include "Util/ClipPath.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <atomic>
#include <emmintrin.h>
#include <filesystem>
#include <shared_mutex>
#include <vector>

namespace
{
	struct Registration
	{
		std::vector<std::string> joints;  // lowercase, caller order
		OSF::API::ClipPoseCallbackV1 callback;
	};

	std::shared_mutex lock;
	std::unordered_map<std::string, Registration> registrations;
	// Every clip start and stage switch binds; with no registration it skips the key build and the lock.
	std::atomic<bool> anyRegistered{ false };

	// The duration cache's clip identity: one spelling per spec whatever its case, slashes or Data prefix.
	std::string ClipKey(std::string_view a_spec)
	{
		std::string key = OSF::Util::ToLower(OSF::Util::ClipSpecDisplay(std::filesystem::path{ a_spec }));
		std::replace(key.begin(), key.end(), '/', '\\');
		return key;
	}
}

extern "C" __declspec(dllexport) bool __cdecl OSF_RegisterClipPoseV1(const char* a_resource, const char* const* a_joints,
	std::uint32_t a_count, OSF::API::ClipPoseCallbackV1 a_callback)
{
	try {
		if (!a_resource || !*a_resource || !a_joints || !a_callback || !a_count || a_count > OSF::API::kClipPoseMaxJoints) {
			return false;
		}
		Registration registration{ {}, a_callback };
		registration.joints.reserve(a_count);
		for (std::uint32_t i = 0; i < a_count; ++i) {
			if (!a_joints[i] || !*a_joints[i]) {
				return false;
			}
			registration.joints.push_back(OSF::Util::ToLower(a_joints[i]));
		}
		auto key = ClipKey(a_resource);
		if (key.empty()) {
			return false;
		}
		std::unique_lock guard{ lock };
		// try_emplace leaves `registration` intact when the clip already has an owner.
		const auto [entry, inserted] = registrations.try_emplace(std::move(key), std::move(registration));
		if (inserted) {
			anyRegistered.store(true, std::memory_order_release);
			return true;
		}
		return entry->second.callback == a_callback && entry->second.joints == registration.joints;
	} catch (...) {
		return false;
	}
}

namespace OSF::Animation
{
	void ClipPoseFilter::Bind(std::string_view a_file, const std::unordered_map<std::string, std::uint16_t>& a_joints)
	{
		callback = nullptr;
		count = 0;
		base = nullptr;  // new indices: rebuild the slot table even if the pose buffer kept its address
		slots.fill(nullptr);
		if (a_file.empty() || !anyRegistered.load(std::memory_order_acquire)) {
			return;
		}
		const auto key = ClipKey(a_file);
		std::shared_lock guard{ lock };
		const auto entry = registrations.find(key);
		if (entry == registrations.end()) {
			return;
		}
		const auto& registration = entry->second;
		count = static_cast<std::uint32_t>(registration.joints.size());
		for (std::uint32_t i = 0; i < count; ++i) {
			const auto joint = a_joints.find(registration.joints[i]);
			indices[i] = joint == a_joints.end() ? std::int16_t{ -1 } : static_cast<std::int16_t>(joint->second);
		}
		callback = registration.callback;
	}

	bool ClipPoseFilter::Apply(std::uint32_t a_actor, float a_seconds, float* a_matrices) noexcept
	{
		if (!callback || !a_matrices) {
			return false;
		}
		// The pose buffer only moves when the clip changes, so the slot table is built once per bind.
		if (a_matrices != base) {
			base = a_matrices;
			for (std::uint32_t i = 0; i < count; ++i) {
				slots[i] = indices[i] >= 0 ? a_matrices + 16 * static_cast<std::size_t>(indices[i]) : nullptr;
			}
		}
		callback(a_actor, a_seconds, slots.data(), count);

		// The pose goes straight into the rig and the next crossfade source; a NaN would outlive the clip.
		// x - x is zero for a finite float and NaN otherwise, so one accumulator covers every edited joint.
		__m128 residue = _mm_setzero_ps();
		for (std::uint32_t i = 0; i < count; ++i) {
			const float* matrix = slots[i];
			if (!matrix) {
				continue;
			}
			for (int k = 0; k < 16; k += 4) {
				const __m128 lane = _mm_loadu_ps(matrix + k);
				residue = _mm_or_ps(residue, _mm_sub_ps(lane, lane));
			}
		}
		if (_mm_movemask_ps(_mm_cmpunord_ps(residue, residue)) != 0) {
			callback = nullptr;
			return false;
		}
		return true;
	}
}
