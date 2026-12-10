#pragma once

#include "API/OSFContactLandmark.h"
#include "Animation/ContactMarkers.h"
#include <optional>

namespace OSF::API
{
	std::optional<Animation::ContactMarker> ResolveContactLandmark(RE::Actor* actor, const Animation::ContactMarker& source);
}
