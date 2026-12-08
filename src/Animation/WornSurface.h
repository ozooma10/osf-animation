#pragma once
#include "Animation/ContactMarkers.h"
#include <memory>
#include <span>

namespace RE
{
	class Actor;
}
namespace OSF::Animation
{
	// Retain only the garment triangles in the authored contact neighborhood.
	struct SurfacePatch
	{
		struct Influence
		{
			std::uint16_t joint;
			float         weight;
			RE::NiPoint3  local;
		};
		struct Vertex
		{
			RE::NiPoint3           bind;
			std::vector<Influence> weights;
		};
		std::vector<std::string>                  bones;
		std::vector<Vertex>                       vertices;
		std::vector<std::array<std::uint32_t, 3>> triangles;

		// XY is tangent space. For overlapping folds, keep the surface facing the palm.
		std::optional<float> OuterDepth(std::span<const RE::NiPoint3> posed, float x, float y) const
		{
			if (posed.size() < vertices.size())
				return {};
			std::optional<float> depth;
			for (const auto& tri : triangles) {
				const auto a = posed[tri[0]], b = posed[tri[1]], c = posed[tri[2]];
				if (x < std::min({ a.x, b.x, c.x }) || x > std::max({ a.x, b.x, c.x }) || y < std::min({ a.y, b.y, c.y }) || y > std::max({ a.y, b.y, c.y }))
					continue;
				const auto  u = b - a, v = c - a;
				const float area = u.x * v.y - u.y * v.x;
				if (std::abs(area) < 1e-10f)
					continue;
				const float j = ((x - a.x) * v.y - (y - a.y) * v.x) / area, k = (u.x * (y - a.y) - u.y * (x - a.x)) / area;
				if (j < 0 || k < 0 || j + k > 1)
					continue;
				const float z = a.z + j * u.z + k * v.z;
				if (!depth || z > *depth)
					depth = z;
			}
			return depth;
		}

		// True distance from a point to the posed surface, negative beneath its outer side.
		// Nothing when the point is neither within `reach` of a triangle nor beneath one.
		std::optional<float> Distance(std::span<const RE::NiPoint3> posed, const RE::NiPoint3& p, float reach) const
		{
			if (posed.size() < vertices.size())
				return {};
			const auto dot = [](const RE::NiPoint3& u, const RE::NiPoint3& v) { return u.x * v.x + u.y * v.y + u.z * v.z; };
			float      nearest = reach, squared = reach * reach;
			bool       found = false;
			for (const auto& tri : triangles) {
				const auto a = posed[tri[0]], b = posed[tri[1]], c = posed[tri[2]];
				if (p.x < std::min({ a.x, b.x, c.x }) - nearest || p.x > std::max({ a.x, b.x, c.x }) + nearest || p.y < std::min({ a.y, b.y, c.y }) - nearest || p.y > std::max({ a.y, b.y, c.y }) + nearest ||
					p.z < std::min({ a.z, b.z, c.z }) - nearest || p.z > std::max({ a.z, b.z, c.z }) + nearest)
					continue;
				// Closest point on the triangle, by its vertex, edge and face regions.
				const auto  ab = b - a, ac = c - a, ap = p - a, bp = p - b, cp = p - c;
				const float d1 = dot(ab, ap), d2 = dot(ac, ap), d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
				const float va = d3 * d6 - d5 * d4, vb = d5 * d2 - d1 * d6, vc = d1 * d4 - d3 * d2;
				RE::NiPoint3 q;
				if (d1 <= 0 && d2 <= 0)
					q = a;
				else if (d3 >= 0 && d4 <= d3)
					q = b;
				else if (d6 >= 0 && d5 <= d6)
					q = c;
				else if (vc <= 0 && d1 >= 0 && d3 <= 0)
					q = a + ab * (d1 / (d1 - d3));
				else if (vb <= 0 && d2 >= 0 && d6 <= 0)
					q = a + ac * (d2 / (d2 - d6));
				else if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
					q = b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
				else if (const float sum = va + vb + vc; std::abs(sum) > 1e-20f)
					q = a + ab * (vb / sum) + ac * (vc / sum);
				else
					continue;
				const auto  offset = p - q;
				const float distance = dot(offset, offset);
				if (distance < squared) {
					squared = distance;
					nearest = std::sqrt(distance);
					found = true;
				}
			}
			const auto under = OuterDepth(posed, p.x, p.y);
			const bool inside = under && p.z < *under;
			if (!found && !inside)
				return {};
			if (inside && !found)
				return p.z - *under;
			return inside ? -nearest : nearest;
		}
	};
	struct SurfaceFit
	{
		float                         depth{};
		std::string                   source;
		std::shared_ptr<SurfacePatch> patch;
	};
	SurfaceFit MeasureWornSurface(RE::Actor*, const HandContactSpec&);
}
