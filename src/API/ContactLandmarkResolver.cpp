#include "API/ContactLandmarkResolver.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace
{
	std::atomic<OSF::API::ContactLandmarkResolverV1> resolver{};
}

extern "C" __declspec(dllexport) bool __cdecl OSF_RegisterContactLandmarkResolverV1(OSF::API::ContactLandmarkResolverV1 callback)
{
	if (!callback) return false;
	OSF::API::ContactLandmarkResolverV1 expected = nullptr;
	return resolver.compare_exchange_strong(expected, callback) || expected == callback;
}

namespace OSF::API
{
	std::optional<Animation::ContactMarker> ResolveContactLandmark(RE::Actor* actor, const Animation::ContactMarker& source)
	{
		const auto callback = resolver.load();
		if (!callback || !actor || source.landmark.empty()) return {};
		OSFContactLandmarkV1 result;
		if (!callback(actor, source.landmark.c_str(), &result) || result.size != sizeof(result)) return {};
		const auto end = std::find(std::begin(result.bone), std::end(result.bone), '\0');
		if (end == std::end(result.bone) || std::none_of(result.bone, end, [](char c){ return c != ' '; }) ||
			std::any_of(result.bone, end, [](unsigned char c){ return c < 32 || c == 127; }) ||
			!std::ranges::all_of(result.offset, [](float v){ return std::isfinite(v); })) return {};
		Animation::ContactMarker live;
		live.role = source.role;
		live.bone.assign(result.bone, end);
		live.offset = {result.offset[0], result.offset[1], result.offset[2]};
		return live;
	}
}
