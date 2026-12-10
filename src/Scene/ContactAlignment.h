#pragma once

#include <cmath>
#include <cstddef>
#include <optional>
#include "RE/N/NiPoint.h"

namespace OSF::Scene
{
	// The separation is moving minus fixed in the scene anchor's local axes, in game units.
	// If the moving marker already includes an automatic correction, pass that exact applied
	// offset. The result replaces it, even when the limit is reached on successive samples.
	inline std::optional<RE::NiPoint3> SolveContactAlignment(const RE::NiPoint3& fixedWorld,
		const RE::NiPoint3& movingWorld, const RE::NiPoint3& desiredLocalSeparation,
		float anchorHeading, float maxDistance, const RE::NiPoint3& appliedLocal = {})
	{
		const auto finite = [](const RE::NiPoint3& point) {
			return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
		};
		if (!finite(fixedWorld) || !finite(movingWorld) || !finite(desiredLocalSeparation) ||
			!finite(appliedLocal) || !std::isfinite(anchorHeading) || !std::isfinite(maxDistance) || maxDistance < 0.0f) {
			return std::nullopt;
		}

		// Invert PlacementToWorld's clockwise heading. Form differences in double so finite
		// coordinates can be bounded without overflowing an intermediate float.
		const double dx = static_cast<double>(fixedWorld.x) - movingWorld.x;
		const double dy = static_cast<double>(fixedWorld.y) - movingWorld.y;
		const double dz = static_cast<double>(fixedWorld.z) - movingWorld.z;
		const double c = std::cos(static_cast<double>(anchorHeading));
		const double s = std::sin(static_cast<double>(anchorHeading));
		const double x = dx * c - dy * s + desiredLocalSeparation.x + appliedLocal.x;
		const double y = dx * s + dy * c + desiredLocalSeparation.y + appliedLocal.y;
		const double z = dz + desiredLocalSeparation.z + appliedLocal.z;
		const double length = std::hypot(x, y, z);
		const double scale = length > maxDistance ? maxDistance / length : 1.0;
		return RE::NiPoint3{ static_cast<float>(x * scale), static_cast<float>(y * scale), static_cast<float>(z * scale) };
	}
}
