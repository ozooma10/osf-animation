#include "Animation/WornSurface.h"
#include "Profiling/Profile.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/StringUtil.h"

#include <cstring>
#include <set>
#include <span>
#include <stdexcept>

namespace OSF::Animation
{
	namespace
	{
		using Bytes = std::span<const std::uint8_t>;
		using P = RE::NiPoint3;
		struct InvalidAsset
		{};
		struct Reader
		{
			Bytes bytes;
			Bytes Take(size_t n)
			{
				if (n > bytes.size())
					throw InvalidAsset{};
				auto result = bytes.first(n);
				bytes = bytes.subspan(n);
				return result;
			}
			template <class T>
			T Read()
			{
				T value;
				std::memcpy(&value, Take(sizeof(T)).data(), sizeof(T));
				return value;
			}
			template <class Count = std::uint32_t>
			std::string String()
			{
				auto b = Take(Read<Count>());
				return { reinterpret_cast<const char*>(b.data()), b.size() };
			}
		};
		std::vector<std::uint8_t> Resource(const std::string& path)
		{
			RE::BSResourceNiBinaryStream stream(path.c_str());
			const auto                   n = stream.Good() ? stream.GetSize() : 0;
			if (!n || n > 32 * 1024 * 1024)
				return {};
			std::vector<std::uint8_t> bytes(n);
			if (stream.DoRead(bytes.data(), n) != n)
				return {};
			return bytes;
		}
		std::string Path(std::string path, std::string_view prefix)
		{
			path = Util::ToLower(path);
			std::replace(path.begin(), path.end(), '\\', '/');
			if (path.empty() || path.front() == '/' || path.find(':') != path.npos || path.find("..") != path.npos)
				return {};
			return path.starts_with(prefix) ? path : std::string(prefix) + path;
		}
		float Dot(P a, P b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		P     Cross(P a, P b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		P     Unit(P a)
		{
			const float lenSq = Dot(a, a);
			if (!std::isfinite(lenSq) || lenSq <= 1e-20f)
				throw InvalidAsset{};
			return a * (1.0f / std::sqrt(lenSq));
		}

		// Intersect a small patch of parallel rays with the triangles in bone bind space.
		// The furthest positive intersection is the outer fabric, including overlapping pieces.
		P BonePoint(const std::array<float, 13>& bind, P p)
		{
			auto row = [&](int j) { return bind[9 + j] + bind[12] * (bind[3 * j] * p.x + bind[3 * j + 1] * p.y + bind[3 * j + 2] * p.z); };
			return { row(0), row(1), row(2) };
		}
		float MeasureMesh(Reader r, unsigned joint, const std::vector<std::array<float, 13>>& binds, const std::vector<std::string>& names, const HandContactSpec& s, SurfacePatch& patch)
		{
			const auto version = r.Read<unsigned>(), ni = r.Read<unsigned>();
			if ((version != 1 && version != 2) || !ni || ni % 3 || ni > 3000000)
				throw InvalidAsset{};
			Reader      indices{ r.Take(2ull * ni) };
			const float scale = r.Read<float>();
			const auto  wpv = r.Read<unsigned>();
			if (!wpv || wpv > 8)
				throw InvalidAsset{};
			const auto nv = r.Read<unsigned>();
			if (!nv || nv > 65536 || !std::isfinite(scale) || scale <= 0)
				throw InvalidAsset{};
			const P        tangent = Unit(Cross(s.normal, std::abs(s.normal.x) < .8f ? P{ 1, 0, 0 } : P{ 0, 1, 0 }));
			const P        bitangent = Cross(s.normal, tangent);
			std::vector<P> vertices, raw;
			vertices.reserve(nv);
			raw.reserve(nv);
			for (unsigned i = 0; i < nv; ++i) {
				auto coord = [&] {
					auto x = r.Read<std::int16_t>();
					return scale * x / (x < 0 ? 32768.f : 32767.f);
				};
				const float x = coord(), y = coord(), z = coord();
				raw.emplace_back(x, y, z);
				const P p = BonePoint(binds[joint], raw.back()) - s.center;
				vertices.emplace_back(Dot(tangent, p), Dot(bitangent, p), Dot(s.normal, p));
			}
			for (int i = 0; i < 5; ++i) {
				const auto n = r.Read<unsigned>();
				if (n && n != nv)
					throw InvalidAsset{};
				r.Take(4ull * n);
			}
			if (r.Read<unsigned>() != wpv * nv)
				throw InvalidAsset{};
			const auto                 weights = r.Take(4ull * wpv * nv);
			std::vector<std::uint32_t> mapped(nv, UINT32_MAX);
			std::vector<std::uint16_t> boneMap(names.size(), UINT16_MAX);
			auto                       vertex = [&](unsigned idx) {
				auto& id = mapped[idx];
				if (id != UINT32_MAX)
					return id;
				SurfacePatch::Vertex v{ BonePoint(binds[joint], raw[idx]), static_cast<std::uint32_t>(patch.influences.size()), 0 };
				Reader               influences{ weights.subspan(4ull * wpv * idx) };
				for (unsigned j = 0; j < wpv; ++j) {
					const auto k = influences.Read<std::uint16_t>(), w = influences.Read<std::uint16_t>();
					if (!w)
						continue;
					if (k >= binds.size())
						throw InvalidAsset{};
					auto index = boneMap[k];
					if (index == UINT16_MAX) {
						index = static_cast<std::uint16_t>(patch.bones.size());
						boneMap[k] = index;
						patch.bones.push_back(names[k]);
					}
					patch.influences.push_back({ index, w / 65535.f, BonePoint(binds[k], raw[idx]) });
					++v.weightCount;
				}
				id = static_cast<std::uint32_t>(patch.vertices.size());
				patch.vertices.push_back(v);
				return id;
			};
			const float            d = s.patchRadius;
			const std::array<P, 5> rays{ P{}, P{ d, 0, 0 }, P{ -d, 0, 0 }, P{ 0, d, 0 }, P{ 0, -d, 0 } };
			float                  patchExtent = d + .035f;
			const auto cover = [&](const RE::NiPoint3& probe) {
				const auto offset = probe - s.palm;
				patchExtent = std::max(patchExtent, std::sqrt(Dot(offset, offset)) + .025f);
			};
			std::ranges::for_each(s.handProbes, cover);
			for (const auto& digit : s.digits)
				std::ranges::for_each(digit.probes, cover);
			float result = 0;
			for (unsigned i = 0; i < ni; i += 3) {
				const auto ia = indices.Read<std::uint16_t>(), ib = indices.Read<std::uint16_t>(), ic = indices.Read<std::uint16_t>();
				if (std::max({ ia, ib, ic }) >= nv)
					throw InvalidAsset{};
				const auto a = vertices[ia], b = vertices[ib], c = vertices[ic];
				// Include enough surface around the palm for its wrist and finger pads.
				const float extent = patchExtent;
				if (std::min({ a.x, b.x, c.x }) < extent && std::max({ a.x, b.x, c.x }) > -extent && std::min({ a.y, b.y, c.y }) < extent && std::max({ a.y, b.y, c.y }) > -extent && std::min({ a.z, b.z, c.z }) < s.fallbackDepth + s.maxDistance &&
					std::max({ a.z, b.z, c.z }) > -.02f && patch.triangles.size() < 8192)
					patch.triangles.push_back({ vertex(ia), vertex(ib), vertex(ic) });
				if (std::min({ a.x, b.x, c.x }) > d || std::max({ a.x, b.x, c.x }) < -d || std::min({ a.y, b.y, c.y }) > d || std::max({ a.y, b.y, c.y }) < -d)
					continue;
				const auto  u = b - a, v = c - a;
				const float area = u.x * v.y - u.y * v.x;
				if (std::abs(area) < 1e-10f)
					continue;
				for (const auto ray : rays) {
					const auto  q = ray - a;
					const float i1 = (q.x * v.y - q.y * v.x) / area, i2 = (u.x * q.y - u.y * q.x) / area;
					if (i1 < 0 || i2 < 0 || i1 + i2 > 1)
						continue;
					const float depth = a.z + u.z * i1 + v.z * i2;
					// Ignore unrelated geometry on the far side of the body.
					if (depth > result && depth <= s.fallbackDepth + s.maxDistance)
						result = depth;
				}
			}
			return result;
		}

		struct Block
		{
			std::string_view type;
			Bytes            bytes;
		};
		void MeasureModel(const std::string& path, RE::NiAVObject* root, const HandContactSpec& spec, SurfaceFit& visible, SurfaceFit& equipped)
		{
			auto       file = Resource(path);
			Reader     r{ file };
			const auto newline = std::ranges::find(r.bytes, '\n');
			if (newline == r.bytes.end())
				return;
			r.Take(newline - r.bytes.begin() + 1);
			if (r.Read<unsigned>() != 0x14020007 || r.Read<std::uint8_t>() != 1 || r.Read<unsigned>() != 12)
				return;
			const auto count = r.Read<unsigned>(), version = r.Read<unsigned>();
			if (!count || count > 32768 || (version != 172 && version != 173 && version != 175))
				return;
			r.String<std::uint8_t>();
			r.Take(4);
			r.String<std::uint8_t>();
			r.String<std::uint8_t>();
			std::vector<std::string> types;
			auto                     nt = r.Read<std::uint16_t>();
			types.reserve(nt);
			for (unsigned i = 0; i < nt; ++i) types.push_back(r.String());
			Reader     typeIds{ r.Take(2ull * count) }, sizes{ r.Take(4ull * count) };
			const auto ns = r.Read<unsigned>();
			if (ns > 65536)
				return;
			r.Take(4);
			std::vector<std::string> strings;
			strings.reserve(ns);
			for (unsigned i = 0; i < ns; ++i) strings.push_back(r.String());
			r.Take(4ull * r.Read<unsigned>());
			std::vector<Block> blocks;
			blocks.reserve(count);
			for (unsigned i = 0; i < count; ++i) {
				const auto index = typeIds.Read<std::uint16_t>();
				if (index >= types.size())
					throw InvalidAsset{};
				blocks.push_back({ types[index], r.Take(sizes.Read<unsigned>()) });
			}
			SurfacePatch candidate;
			for (const auto& block : blocks) {
				if (block.type != "BSGeometry")
					continue;
				try {
					Reader     geo{ block.bytes };
					const auto name = geo.Read<unsigned>(), nex = geo.Read<unsigned>();
					if (name >= strings.size())
						continue;
					const auto& nameStr = strings[name];
					auto*       node = root ? root->GetObjectByName(RE::BSFixedString(nameStr.c_str())) : nullptr;
					bool        shown = node != nullptr;
					for (auto* obj = node; obj && shown; obj = obj->parent) shown = (obj->flags & 1) == 0;
					// Skip hidden/occluded scene nodes before parsing skin blocks or reading .mesh resources.
					if (node && !shown)
						continue;
					std::optional<unsigned>  joint;
					std::vector<std::string> names;
					for (unsigned i = 0; i < nex; ++i) {
						const auto idx = geo.Read<unsigned>();
						if (idx >= count || blocks[idx].type != "SkinAttach")
							continue;
						Reader skin{ blocks[idx].bytes };
						skin.Take(4);
						const auto n = skin.Read<unsigned>();
						if (n > 1024 || !names.empty())
							throw InvalidAsset{};
						names.reserve(n);
						for (unsigned j = 0; j < n; ++j) {
							names.push_back(skin.String());
							if (_stricmp(names.back().c_str(), spec.surfaceBone.c_str()) == 0)
								joint = j;
						}
					}
					if (!joint)
						continue;
					geo.Take(4);
					const auto flags = geo.Read<unsigned>();
					geo.Take(52 + 4 + 40);  // AV transform, collision reference, geometry bounds
					const auto skin = geo.Read<unsigned>();
					if (skin >= count || blocks[skin].type != "BSSkin::Instance")
						continue;
					Reader inst{ blocks[skin].bytes };
					inst.Take(4);
					const auto data = inst.Read<unsigned>();
					if (data >= count || blocks[data].type != "BSSkin::BoneData")
						continue;
					Reader bones{ blocks[data].bytes };
					if (names.size() != bones.Read<unsigned>())
						continue;
					std::vector<std::array<float, 13>> binds;
					binds.reserve(names.size());
					for (size_t i = 0; i < names.size(); ++i) {
						bones.Take(16);
						const auto bind = bones.Read<std::array<float, 13>>();
						for (const float v : bind) {
							if (!std::isfinite(v))
								throw InvalidAsset{};
						}
						binds.push_back(bind);
					}
					geo.Take(8);
					if (geo.Read<std::uint8_t>() != 1)
						continue;
					geo.Take(12);
					candidate.bones.clear();
					candidate.vertices.clear();
					candidate.influences.clear();
					candidate.triangles.clear();
					float depth = 0;
					if (flags & 512)
						depth = MeasureMesh(geo, *joint, binds, names, spec, candidate);
					else {
						auto geometry = Path(geo.String(), "geometries/");
						if (geometry.empty())
							continue;
						auto mesh = Resource(geometry + ".mesh");
						if (!mesh.empty())
							depth = MeasureMesh({ mesh }, *joint, binds, names, spec, candidate);
					}
					if (depth <= 0)
						continue;
					const bool betterVisible = shown && depth > visible.depth;
					const bool betterEquipped = !node && depth > equipped.depth;
					if (betterVisible || betterEquipped) {
						auto patch = std::make_shared<SurfacePatch>(std::move(candidate));
						candidate = {};
						if (betterVisible)
							visible = { depth, path, patch };
						if (betterEquipped)
							equipped = { depth, path, std::move(patch) };
					}
				} catch (InvalidAsset&) {
					continue;
				}
			}
		}
	}

	SurfaceFit MeasureWornSurface(RE::Actor* actor, const HandContactSpec& spec)
	{
		SurfaceFit fallback{ spec.fallbackDepth, "authored fallback" };
		if (!actor || !Util::NativeMainThreadQueue::IsDraining())
			return fallback;
		OSF_PROFILE_SCOPE("Contact.MeasureWorn");
		const auto base = actor->GetBaseObject();
		auto*      npc = base ? base->As<RE::TESNPC>() : nullptr;
		if (!npc)
			return fallback;
		const unsigned        sex = npc->GetSex() == RE::SEX::kFemale ? 1 : 0;
		std::set<std::string> paths;
		auto                  collect = [&](const RE::TESObjectARMO* armor) {
			if (!armor)
				return;
			for (const auto& item : armor->modelArray) {
				const auto* addon = item.armorAddon;
				if (!addon)
					continue;
				const auto* path = addon->bipedModel[sex].model.c_str();
				if (!path || !*path)
					path = addon->bipedModel[0].model.c_str();
				if (path && *path) {
					const auto key = Path(path, "meshes/");
					if (!key.empty())
						paths.insert(key);
				}
			}
		};
		collect(npc->GetSkin());
		{
			const auto guard = actor->inventoryList.LockRead();
			if (const auto* inventory = *guard)
				for (const auto& entry : inventory->data)
					if (entry.object && entry.IsEquipped())
						collect(entry.object->As<RE::TESObjectARMO>());
		}
		RE::NiPointer<RE::NiAVObject> root;
		{
			const auto loaded = actor->loadedData.LockRead();
			if (*loaded)
				root = (*loaded)->data3D;
		}
		SurfaceFit visible{}, equipped{};
		for (const auto& path : paths) {
			try {
				MeasureModel(path, root.get(), spec, visible, equipped);
			} catch (InvalidAsset&) {
				REX::TRACE("[Anim] unsupported hand contact geometry {}", path);
			}
		}
		if (visible.depth > 0)
			return visible;
		if (equipped.depth > 0)
			return equipped;
		return fallback;
	}
}
