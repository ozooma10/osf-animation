#pragma once

#include <cstdint>

namespace RE { class Actor; }

namespace OSF::API
{
	// Optional OSF Animation.dll export. Multiple process-lifetime resolvers may register and
	// run synchronously in registration order on the publication/game thread after equipment
	// readiness; the first returning true with a valid output wins. Return false for an
	// unrecognized landmark, body or equipment state. All output is copied immediately.
	struct OSFContactLandmarkV1
	{
		std::uint32_t size = sizeof(OSFContactLandmarkV1);
		char bone[128]{};
		float offset[3]{};  // bone-local game units, before actor scale
	};
	static_assert(sizeof(OSFContactLandmarkV1) == 144);

	using ContactLandmarkResolverV1 = bool (__cdecl *)(RE::Actor*, const char*, OSFContactLandmarkV1*);
	using RegisterContactLandmarkResolverV1 = bool (__cdecl *)(ContactLandmarkResolverV1);
	inline constexpr char kRegisterContactLandmarkResolverV1[] = "OSF_RegisterContactLandmarkResolverV1";
}
