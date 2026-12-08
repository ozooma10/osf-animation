#pragma once
#include "Animation/ContactMarkers.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace RE
{
	class Actor;
}
namespace OSF::Animation
{
	struct SurfacePatch;

	// Immutable per-frame posed surface vertices + uniform 2D XY spatial grid in tangent space.
	struct PosedSurface
	{
		static constexpr int kGridDim = 16;
		static constexpr int kCellCount = kGridDim * kGridDim;

		std::vector<RE::NiPoint3>                 posed;
		float                                     minX{}, maxX{}, minY{}, maxY{};
		float                                     invCellX{}, invCellY{};
		std::array<std::uint32_t, kCellCount + 1> cellOffsets{};
		std::vector<std::uint32_t>                cellTriangles;
		bool                                      hasGrid{ false };

		static int CellIndex(float a_v, float a_origin, float a_invCell) noexcept
		{
			const float f = std::floor((a_v - a_origin) * a_invCell);
			if (!(f > 0.0f))
				return 0;
			if (f >= static_cast<float>(kGridDim - 1))
				return kGridDim - 1;
			return static_cast<int>(f);
		}

		void BuildGrid(const SurfacePatch& a_patch);
	};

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
			RE::NiPoint3  bind;
			std::uint32_t weightStart{};
			std::uint8_t  weightCount{};
		};
		std::vector<std::string>                  bones;
		std::vector<Vertex>                       vertices;
		std::vector<Influence>                    influences;
		std::vector<std::array<std::uint32_t, 3>> triangles;

	private:
		static void TestOuterDepthTriangle(
			const RE::NiPoint3& a, const RE::NiPoint3& b, const RE::NiPoint3& c,
			float x, float y, std::optional<float>& depth) noexcept
		{
			if (x < std::min({ a.x, b.x, c.x }) || x > std::max({ a.x, b.x, c.x }) ||
				y < std::min({ a.y, b.y, c.y }) || y > std::max({ a.y, b.y, c.y }))
				return;
			const auto  u = b - a, v = c - a;
			const float area = u.x * v.y - u.y * v.x;
			if (std::abs(area) < 1e-10f)
				return;
			const float invArea = 1.0f / area;
			const float j = ((x - a.x) * v.y - (y - a.y) * v.x) * invArea;
			const float k = (u.x * (y - a.y) - u.y * (x - a.x)) * invArea;
			if (j < 0.0f || k < 0.0f || j + k > 1.0f)
				return;
			const float z = a.z + j * u.z + k * v.z;
			if (!depth || z > *depth)
				depth = z;
		}

		static void TestDistanceTriangle(
			const RE::NiPoint3& a, const RE::NiPoint3& b, const RE::NiPoint3& c,
			const RE::NiPoint3& p, float& nearest, float& squared, bool& found) noexcept
		{
			if (p.x < std::min({ a.x, b.x, c.x }) - nearest || p.x > std::max({ a.x, b.x, c.x }) + nearest ||
				p.y < std::min({ a.y, b.y, c.y }) - nearest || p.y > std::max({ a.y, b.y, c.y }) + nearest ||
				p.z < std::min({ a.z, b.z, c.z }) - nearest || p.z > std::max({ a.z, b.z, c.z }) + nearest)
				return;
			const auto dot = [](const RE::NiPoint3& u, const RE::NiPoint3& v) { return u.x * v.x + u.y * v.y + u.z * v.z; };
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
				return;
			const auto  offset = p - q;
			const float distance = dot(offset, offset);
			if (distance < squared) {
				squared = distance;
				nearest = std::sqrt(distance);
				found = true;
			}
		}

	public:
		// XY is tangent space. For overlapping folds, keep the surface facing the palm.
		std::optional<float> OuterDepth(std::span<const RE::NiPoint3> posed, float x, float y) const
		{
			if (posed.size() < vertices.size())
				return {};
			std::optional<float> depth;
			for (const auto& tri : triangles) {
				TestOuterDepthTriangle(posed[tri[0]], posed[tri[1]], posed[tri[2]], x, y, depth);
			}
			return depth;
		}

		std::optional<float> OuterDepth(const PosedSurface& surface, float x, float y) const
		{
			if (!surface.hasGrid)
				return OuterDepth(surface.posed, x, y);
			if (surface.posed.size() < vertices.size())
				return {};
			if (x < surface.minX || x > surface.maxX || y < surface.minY || y > surface.maxY)
				return {};
			const int           cx = PosedSurface::CellIndex(x, surface.minX, surface.invCellX);
			const int           cy = PosedSurface::CellIndex(y, surface.minY, surface.invCellY);
			const int           cell = cy * PosedSurface::kGridDim + cx;
			const std::uint32_t begin = surface.cellOffsets[cell];
			const std::uint32_t end = surface.cellOffsets[cell + 1];
			std::optional<float> depth;
			for (std::uint32_t k = begin; k < end; ++k) {
				const auto& tri = triangles[surface.cellTriangles[k]];
				TestOuterDepthTriangle(surface.posed[tri[0]], surface.posed[tri[1]], surface.posed[tri[2]], x, y, depth);
			}
			return depth;
		}

		// True distance from a point to the posed surface, negative beneath its outer side.
		// Nothing when the point is neither within `reach` of a triangle nor beneath one.
		std::optional<float> Distance(std::span<const RE::NiPoint3> posed, const RE::NiPoint3& p, float reach) const
		{
			if (posed.size() < vertices.size())
				return {};
			float                nearest = reach, squared = reach * reach;
			bool                 found = false;
			std::optional<float> under;
			for (const auto& tri : triangles) {
				const auto a = posed[tri[0]], b = posed[tri[1]], c = posed[tri[2]];
				TestOuterDepthTriangle(a, b, c, p.x, p.y, under);
				TestDistanceTriangle(a, b, c, p, nearest, squared, found);
			}
			const bool inside = under && p.z < *under;
			if (!found && !inside)
				return {};
			if (inside && !found)
				return p.z - *under;
			return inside ? -nearest : nearest;
		}

		std::optional<float> Distance(const PosedSurface& surface, const RE::NiPoint3& p, float reach) const
		{
			if (!surface.hasGrid)
				return Distance(surface.posed, p, reach);
			if (surface.posed.size() < vertices.size())
				return {};
			if (p.x + reach < surface.minX || p.x - reach > surface.maxX ||
				p.y + reach < surface.minY || p.y - reach > surface.maxY)
				return {};
			const int  cx0 = PosedSurface::CellIndex(p.x - reach, surface.minX, surface.invCellX);
			const int  cx1 = PosedSurface::CellIndex(p.x + reach, surface.minX, surface.invCellX);
			const int  cy0 = PosedSurface::CellIndex(p.y - reach, surface.minY, surface.invCellY);
			const int  cy1 = PosedSurface::CellIndex(p.y + reach, surface.minY, surface.invCellY);
			// A wide probe can visit the same triangle in many neighboring cells.
			// One prefix subtraction per row bounds the work before testing any triangles.
			std::size_t candidates = 0;
			for (int cy = cy0; cy <= cy1; ++cy) {
				const int row = cy * PosedSurface::kGridDim;
				candidates += surface.cellOffsets[row + cx1 + 1] - surface.cellOffsets[row + cx0];
			}
			if (candidates >= triangles.size())
				return Distance(surface.posed, p, reach);
			const bool pInXY = p.x >= surface.minX && p.x <= surface.maxX && p.y >= surface.minY && p.y <= surface.maxY;
			const int  pCx = pInXY ? PosedSurface::CellIndex(p.x, surface.minX, surface.invCellX) : -1;
			const int  pCy = pInXY ? PosedSurface::CellIndex(p.y, surface.minY, surface.invCellY) : -1;
			float                nearest = reach, squared = reach * reach;
			bool                 found = false;
			std::optional<float> under;
			for (int cy = cy0; cy <= cy1; ++cy) {
				const int row = cy * PosedSurface::kGridDim;
				for (int cx = cx0; cx <= cx1; ++cx) {
					const bool          isPointCell = pInXY && cx == pCx && cy == pCy;
					const int           cell = row + cx;
					const std::uint32_t begin = surface.cellOffsets[cell];
					const std::uint32_t end = surface.cellOffsets[cell + 1];
					for (std::uint32_t k = begin; k < end; ++k) {
						const auto& tri = triangles[surface.cellTriangles[k]];
						const auto  a = surface.posed[tri[0]], b = surface.posed[tri[1]], c = surface.posed[tri[2]];
						if (isPointCell)
							TestOuterDepthTriangle(a, b, c, p.x, p.y, under);
						TestDistanceTriangle(a, b, c, p, nearest, squared, found);
					}
				}
			}
			const bool inside = under && p.z < *under;
			if (!found && !inside)
				return {};
			if (inside && !found)
				return p.z - *under;
			return inside ? -nearest : nearest;
		}
	};

	inline void PosedSurface::BuildGrid(const SurfacePatch& a_patch)
	{
		hasGrid = false;
		cellTriangles.clear();
		if (a_patch.triangles.empty() || posed.size() < a_patch.vertices.size())
			return;
		float x0 = std::numeric_limits<float>::infinity();
		float y0 = std::numeric_limits<float>::infinity();
		float x1 = -std::numeric_limits<float>::infinity();
		float y1 = -std::numeric_limits<float>::infinity();
		for (const auto& tri : a_patch.triangles) {
			if (tri[0] >= posed.size() || tri[1] >= posed.size() || tri[2] >= posed.size())
				return;
			for (const std::uint32_t vi : tri) {
				const auto& p = posed[vi];
				x0 = std::min(x0, p.x);
				x1 = std::max(x1, p.x);
				y0 = std::min(y0, p.y);
				y1 = std::max(y1, p.y);
			}
		}
		if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1))
			return;
		minX = x0;
		maxX = x1;
		minY = y0;
		maxY = y1;
		const float spanX = std::max(x1 - x0, 1e-4f);
		const float spanY = std::max(y1 - y0, 1e-4f);
		invCellX = static_cast<float>(kGridDim) / spanX;
		invCellY = static_cast<float>(kGridDim) / spanY;

		std::array<std::uint32_t, kCellCount> counts{};
		// Large overlapping faces can each cover all 256 cells. Fall back before
		// filling them; reserve at most 16 cell references per triangle on average.
		const std::size_t maxReferences = 16 * a_patch.triangles.size();
		std::size_t references = 0;
		for (const auto& tri : a_patch.triangles) {
			const auto& a = posed[tri[0]], &b = posed[tri[1]], &c = posed[tri[2]];
			const int   cx0 = CellIndex(std::min({ a.x, b.x, c.x }), minX, invCellX);
			const int   cx1 = CellIndex(std::max({ a.x, b.x, c.x }), minX, invCellX);
			const int   cy0 = CellIndex(std::min({ a.y, b.y, c.y }), minY, invCellY);
			const int   cy1 = CellIndex(std::max({ a.y, b.y, c.y }), minY, invCellY);
			references += (cx1 - cx0 + 1) * (cy1 - cy0 + 1);
			if (references > maxReferences)
				return;
			for (int cy = cy0; cy <= cy1; ++cy) {
				const int row = cy * kGridDim;
				for (int cx = cx0; cx <= cx1; ++cx) {
					++counts[row + cx];
				}
			}
		}
		std::uint32_t total = 0;
		for (int i = 0; i < kCellCount; ++i) {
			cellOffsets[i] = total;
			total += counts[i];
		}
		cellOffsets[kCellCount] = total;
		cellTriangles.resize(total);
		std::array<std::uint32_t, kCellCount> writePos{};
		std::copy(cellOffsets.begin(), cellOffsets.begin() + kCellCount, writePos.begin());
		for (std::uint32_t ti = 0; ti < static_cast<std::uint32_t>(a_patch.triangles.size()); ++ti) {
			const auto& tri = a_patch.triangles[ti];
			const auto& a = posed[tri[0]], &b = posed[tri[1]], &c = posed[tri[2]];
			const int   cx0 = CellIndex(std::min({ a.x, b.x, c.x }), minX, invCellX);
			const int   cx1 = CellIndex(std::max({ a.x, b.x, c.x }), minX, invCellX);
			const int   cy0 = CellIndex(std::min({ a.y, b.y, c.y }), minY, invCellY);
			const int   cy1 = CellIndex(std::max({ a.y, b.y, c.y }), minY, invCellY);
			for (int cy = cy0; cy <= cy1; ++cy) {
				const int row = cy * kGridDim;
				for (int cx = cx0; cx <= cx1; ++cx) {
					cellTriangles[writePos[row + cx]++] = ti;
				}
			}
		}
		hasGrid = true;
	}

	struct SurfaceFit
	{
		float                         depth{};
		std::string                   source;
		std::shared_ptr<SurfacePatch> patch;
	};
	SurfaceFit MeasureWornSurface(RE::Actor*, const HandContactSpec&);
}
