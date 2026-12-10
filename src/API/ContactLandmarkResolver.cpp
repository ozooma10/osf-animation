#include "API/ContactLandmarkResolver.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

namespace
{
	constexpr std::size_t kMaxLandmarkResolvers = 64;
	std::array<std::atomic<OSF::API::ContactLandmarkResolverV1>, kMaxLandmarkResolvers> resolvers{};
}

extern "C" __declspec(dllexport) bool __cdecl OSF_RegisterContactLandmarkResolverV1(OSF::API::ContactLandmarkResolverV1 callback)
{
	if (!callback) return false;
	for (auto& slot : resolvers) {
		auto current = slot.load(std::memory_order_acquire);
		if (current == callback) return true;
		if (!current) {
			if (slot.compare_exchange_strong(current, callback, std::memory_order_acq_rel, std::memory_order_acquire) ||
				current == callback) {
				return true;
			}
		}
	}
	return false;
}

namespace OSF::API
{
	std::optional<Animation::ContactMarker> ResolveContactLandmark(RE::Actor* actor, const Animation::ContactMarker& source)
	{
		if (!actor || source.landmark.empty()) return {};
		for (const auto& slot : resolvers) {
			const auto callback = slot.load(std::memory_order_acquire);
			if (!callback) break;
			OSFContactLandmarkV1 result;
			if (!callback(actor, source.landmark.c_str(), &result) || result.size != sizeof(result)) continue;
			const auto end = std::find(std::begin(result.bone), std::end(result.bone), '\0');
			if (end == std::end(result.bone) || std::none_of(result.bone, end, [](char c){ return c != ' '; }) ||
				std::any_of(result.bone, end, [](unsigned char c){ return c < 32 || c == 127; }) ||
				!std::ranges::all_of(result.offset, [](float v){ return std::isfinite(v); })) continue;
			Animation::ContactMarker live;
			live.role = source.role;
			live.bone.assign(result.bone, end);
			live.offset = {result.offset[0], result.offset[1], result.offset[2]};
			return live;
		}
		return {};
	}
}
