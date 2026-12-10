#include "Animation/GraphManagerClipLoad.h"
#include "Profiling/Profile.h"

#include "Animation/GraphManager.h"
#include "Serialization/AFImport.h"
#include "Serialization/ClipDurations.h"
#include "Serialization/GLTFImport.h"
#include "Util/ClipPath.h"
#include "Util/Gzip.h"
#include "Util/Species.h"
#include "Util/StringUtil.h"

#include "RE/B/BSResourceNiBinaryStream.h"

#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace OSF::Animation
{
	namespace
	{
		void WarnImplicitClipFallback(std::string_view a_spec, std::string_view a_resolved)
		{
			// Warn once per spec: packs reuse a clip across many scenes.
			static std::mutex warnedLock;
			static std::unordered_set<std::string> warnedSpecs;
			bool first = false;
			{
				std::scoped_lock l{ warnedLock };
				first = warnedSpecs.emplace(a_spec).second;
			}
			if (first) {
				REX::WARN("[Anim] clip '{}' resolved through deprecated implicit fallback '{}' — use an explicit Data-relative path or naf: spec",
					a_spec, a_resolved);
			}
		}

		std::optional<std::vector<std::uint8_t>> ReadResourceFile(std::string_view a_relPath)
		{
			OSF_PROFILE_SCOPE("Load.ReadResource");
			const auto relPath = Util::NormalizeResourcePath(a_relPath);
			if (relPath.empty()) {
				return std::nullopt;
			}

			RE::BSResourceNiBinaryStream stream{ relPath.c_str() };
			if (!stream.Good()) {
				return std::nullopt;
			}

			const auto size = stream.GetSize();
			if (size > Util::kMaxClipBytes) {
				REX::ERROR("[Anim] resource '{}' exceeds the {}-byte clip size limit", relPath, Util::kMaxClipBytes);
				return std::nullopt;
			}
			std::vector<std::uint8_t> bytes(size);
			if (!bytes.empty()) {
				const auto read = stream.DoRead(bytes.data(), bytes.size());
				if (read != bytes.size()) {
					return std::nullopt;
				}
			}
			return bytes;
		}

		// Loose files override BA2 via BSResource, so an extracted rig still wins.
		std::optional<std::vector<std::uint8_t>> LoadHumanRigBytes()
		{
			OSF_PROFILE_SCOPE("Load.RigBytes.Human");
			const char* candidates[] = {
				"OSF\\skeleton.rig",
				"OSF\\Animations\\skeleton.rig",
				"meshes\\actors\\human\\characterassets\\skeleton.rig",
			};
			for (const auto* rel : candidates) {
				if (auto bytes = ReadResourceFile(rel); bytes && !bytes->empty()) {
					REX::TRACE("[Anim] rig: resource {} ({} bytes)", rel, bytes->size());
					return bytes;
				}
			}
			REX::ERROR("[Anim] rig: skeleton.rig unavailable through BSResource");
			return std::nullopt;
		}

		// First-person human clips decode strictly against the 1P arm rig (never fall back to 3P).
		std::optional<std::vector<std::uint8_t>> LoadFirstPersonHumanRigBytes()
		{
			OSF_PROFILE_SCOPE("Load.RigBytes.Human1P");
			if (auto bytes = ReadResourceFile(Util::kFirstPersonHumanRigPath); bytes && !bytes->empty()) {
				REX::TRACE("[Anim] rig: 1P resource {} ({} bytes)", Util::kFirstPersonHumanRigPath, bytes->size());
				return bytes;
			}
			REX::ERROR("[Anim] rig: first-person '{}' unavailable through BSResource", Util::kFirstPersonHumanRigPath);
			return std::nullopt;
		}

		// Falls back to the human rig so an unexpected path binds wrong-but-safe instead of failing.
		std::optional<std::vector<std::uint8_t>> LoadSpeciesRigBytes(const std::string& a_rigResPath)
		{
			OSF_PROFILE_SCOPE("Load.RigBytes.Species");
			if (auto bytes = ReadResourceFile(a_rigResPath); bytes && !bytes->empty()) {
				REX::TRACE("[Anim] rig: species resource {} ({} bytes)", a_rigResPath, bytes->size());
				return bytes;
			}
			REX::WARN("[Anim] rig: species rig '{}' unavailable — falling back to human", a_rigResPath);
			return LoadHumanRigBytes();
		}

		std::vector<std::byte> ToByteVector(const std::vector<std::uint8_t>& a_bytes)
		{
			std::vector<std::byte> out(a_bytes.size());
			if (!a_bytes.empty()) {
				std::memcpy(out.data(), a_bytes.data(), a_bytes.size());
			}
			return out;
		}

		bool IsAf(const Util::ClipCandidate& a_candidate)
		{
			const auto path = a_candidate.resource ? std::filesystem::path{ a_candidate.resourcePath } : a_candidate.filePath;
			return Util::ToLower(path.extension().string()) == ".af";
		}

		// Creature clips under meshes\actors\<species>\animations decode against their own skeleton.rig
		// (keyed by rig path so the AFImport cache partitions per species); everything else uses the human rig.
		struct RigSource
		{
			std::string                               key = "human-skeleton";
			Serialization::AFImport::RigBytesProvider provider = &LoadHumanRigBytes;
		};

		RigSource RigFor(const Util::ClipCandidate& a_candidate, SkeletonTarget a_skeleton)
		{
			if (a_skeleton == SkeletonTarget::kFirstPerson) {
				return { std::string(Util::kFirstPersonHumanRigPath), &LoadFirstPersonHumanRigBytes };
			}
			RigSource rig;
			const std::string animPath = a_candidate.resource ? a_candidate.resourcePath : a_candidate.filePath.string();
			const std::string species = Util::SpeciesFromAnimPath(animPath);
			if (!species.empty() && species != "human" && Util::IsKnownSpecies(species)) {
				if (std::string rigRes = Util::RigResourcePathFromAnimPath(animPath); !rigRes.empty()) {
					rig.key = rigRes;
					rig.provider = [rigRes]() { return LoadSpeciesRigBytes(rigRes); };
				}
			}
			return rig;
		}

		// A cache miss whose engine resources are already in memory; decoding it is engine-free.
		struct ColdClip
		{
			bool                                     af = false;
			std::string                              key;
			std::string                              animId;
			std::string                              rigKey;
			std::filesystem::path                    parent;
			std::vector<std::uint8_t>                bytes;
			std::optional<std::vector<std::uint8_t>> rig;
			std::uint64_t                            generation = 0;  // the importer's CacheGeneration() at read time
		};

		// Leaked on purpose, like the audio worker: a detached decoder must not race static destruction.
		class ClipWorker
		{
		public:
			static ClipWorker& GetSingleton()
			{
				static auto* instance = new ClipWorker();
				return *instance;
			}

			void Post(std::function<void()> a_job)
			{
				{
					std::lock_guard lock{ _mutex };
					_jobs.push_back(std::move(a_job));
				}
				_wake.notify_one();
			}

		private:
			ClipWorker()
			{
				std::thread([this] { Run(); }).detach();
			}

			void Run()
			{
				OSF_PROFILE_THREAD_NAME("OSF Clip Decode");
				for (;;) {
					std::function<void()> job;
					{
						std::unique_lock lock{ _mutex };
						_wake.wait(lock, [&] { return !_jobs.empty(); });
						job = std::move(_jobs.front());
						_jobs.pop_front();
					}
					try {
						job();
					} catch (...) {
						REX::ERROR("[Anim] background clip decode failed with an exception");
					}
				}
			}

			std::mutex                        _mutex;
			std::condition_variable           _wake;
			std::deque<std::function<void()>> _jobs;
		};
	}

	bool ResourceExists(std::string_view a_relPath)
	{
		const auto relPath = Util::NormalizeResourcePath(a_relPath);
		if (relPath.empty()) {
			return false;
		}
		RE::BSResourceNiBinaryStream stream{ relPath.c_str() };
		return stream.Good();
	}

	namespace GraphManagerClipLoad
	{
		// `.af` -> AFImport (against its species or 1P rig); anything else (`.glb`/`.gltf`) -> GLTFImport.
		Result Load(const Util::ClipSpec& a_spec, std::string_view a_animId, SkeletonTarget a_skeleton)
		{
			OSF_PROFILE_SCOPE("Load.Clip");
			Result out;
			for (std::size_t candidateIndex = 0; candidateIndex < a_spec.candidates.size(); candidateIndex++) {
				const auto& cand = a_spec.candidates[candidateIndex];
				const bool isAf = IsAf(cand);
				const auto rig = isAf ? RigFor(cand, a_skeleton) : RigSource{};
				const auto& rigKey = rig.key;
				const auto& rigProvider = rig.provider;

				if (!cand.resource) {
					if (isAf) {
						auto r = Serialization::AFImport::LoadAnimation(cand.filePath, rigKey, rigProvider);
						if (r.error != Serialization::AFError::kSuccess) {
							out.detail = std::format("af error {}: {}", static_cast<int>(r.error), r.detail);
							out.source = cand.filePath.string();
							return out;
						}
						out.skeleton = std::move(r.skeleton);
						out.anim = std::move(r.anim);
					} else {
						auto r = Serialization::GLTFImport::LoadAnimation(cand.filePath, a_animId);
						if (r.error != Serialization::GLTFError::kSuccess) {
							out.detail = std::format("gltf error {}: {}", static_cast<int>(r.error), r.detail);
							out.source = cand.filePath.string();
							return out;
						}
						out.skeleton = std::move(r.skeleton);
						out.anim = std::move(r.anim);
					}
					out.ok = true;
					out.source = cand.filePath.string();
					if (candidateIndex > 0) {
						WarnImplicitClipFallback(a_spec.display, out.source);
					}
					Serialization::ClipDurations::Record(a_spec.display, a_animId, out.anim->data->duration());
					return out;
				}

				// Every node transition re-prepares the plan's clips; a cache hit skips the resource read entirely.
				// Keys match the byte overloads below, so a hit is exactly what those calls would return.
				bool cached = false;
				if (isAf) {
					if (auto hit = Serialization::AFImport::TryCached(cand.resourcePath, rigKey)) {
						out.skeleton = std::move(hit->skeleton);
						out.anim = std::move(hit->anim);
						cached = true;
					}
				} else if (auto hit = Serialization::GLTFImport::TryCached(cand.resourcePath, a_animId)) {
					out.skeleton = std::move(hit->skeleton);
					out.anim = std::move(hit->anim);
					cached = true;
				}

				if (cached) {
					OSF_PROFILE_COUNTER("Load.Clip.CacheHit", 1);
				} else {
					OSF_PROFILE_COUNTER("Load.Clip.CacheMiss", 1);
				}
				if (!cached) {
					const auto generation = isAf ? Serialization::AFImport::CacheGeneration() :
						Serialization::GLTFImport::CacheGeneration();
					auto bytes = ReadResourceFile(cand.resourcePath);
					if (!bytes) {
						continue;
					}
					OSF_PROFILE_GAUGE("Load.Clip.Bytes", bytes->size());

					if (isAf) {
						auto r = Serialization::AFImport::LoadAnimation(cand.resourcePath, *bytes, rigKey, rigProvider, generation);
						if (r.error != Serialization::AFError::kSuccess) {
							out.detail = std::format("af error {}: {}", static_cast<int>(r.error), r.detail);
							out.source = cand.resourcePath;
							return out;
						}
						out.skeleton = std::move(r.skeleton);
						out.anim = std::move(r.anim);
					} else {
						auto r = Serialization::GLTFImport::LoadAnimation(cand.resourcePath, ToByteVector(*bytes), cand.filePath.parent_path(), a_animId, generation);
						if (r.error != Serialization::GLTFError::kSuccess) {
							out.detail = std::format("gltf error {}: {}", static_cast<int>(r.error), r.detail);
							out.source = cand.resourcePath;
							return out;
						}
						out.skeleton = std::move(r.skeleton);
						out.anim = std::move(r.anim);
					}
				}
				out.ok = true;
				out.source = cand.resourcePath;
				if (candidateIndex > 0) {
					WarnImplicitClipFallback(a_spec.display, out.source);
				}
				Serialization::ClipDurations::Record(a_spec.display, a_animId, out.anim->data->duration());
				return out;
			}

			const auto ext = a_spec.candidates.empty() ? std::string{} :
				Util::ToLower(std::filesystem::path{ a_spec.candidates.front().resourcePath }.extension().string());
			out.source = a_spec.display;
			if (ext == ".af") {
				out.detail = std::format("af error {}: .af missing or unreadable", static_cast<int>(Serialization::AFError::kAfReadFailed));
			} else {
				out.detail = std::format("gltf error {}: file missing, unreadable or gzip decompression failed", static_cast<int>(Serialization::GLTFError::kFileReadFailed));
			}
			return out;
		}

		std::shared_ptr<const std::atomic<bool>> Warm(const std::vector<AnimationClipSpec>& a_clips)
		{
			OSF_PROFILE_SCOPE("Load.Warm");
			std::vector<ColdClip>           cold;
			std::unordered_set<std::string> seen, rigs;
			for (const auto& clip : a_clips) {
				const std::string seenKey = clip.resourcePath + '|' + clip.animationId + '|' +
					(clip.skeleton == SkeletonTarget::kFirstPerson ? "1p" : "3p");
				if (clip.resourcePath.empty() || !seen.insert(seenKey).second) {
					continue;
				}
				const auto spec = Util::ResolveClipSpec(std::filesystem::path{ clip.resourcePath });
				// Same candidate walk as Load, stopping at the first candidate Load would settle on.
				for (const auto& cand : spec.candidates) {
					if (!cand.resource) {
						break;  // loose absolute paths are a development route; Load reads them inline
					}
					const bool af = IsAf(cand);
					const auto rig = af ? RigFor(cand, clip.skeleton) : RigSource{};
					if (af ? Serialization::AFImport::TryCached(cand.resourcePath, rig.key).has_value() :
							 Serialization::GLTFImport::TryCached(cand.resourcePath, clip.animationId).has_value()) {
						break;
					}
					auto bytes = ReadResourceFile(cand.resourcePath);
					if (!bytes) {
						continue;
					}
					ColdClip entry{ af, cand.resourcePath, clip.animationId, rig.key, cand.filePath.parent_path(), std::move(*bytes), std::nullopt,
						af ? Serialization::AFImport::CacheGeneration() : Serialization::GLTFImport::CacheGeneration() };
					// The rig is an engine resource too: read it here, once per batch, never on the worker.
					if (af && !Serialization::AFImport::RigCached(rig.key) && rigs.insert(rig.key).second) {
						entry.rig = rig.provider();
					}
					cold.push_back(std::move(entry));
					break;
				}
			}
			if (cold.empty()) {
				return {};
			}
			OSF_PROFILE_COUNTER("Load.Warm.Cold", cold.size());
			auto done = std::make_shared<std::atomic<bool>>(false);
			ClipWorker::GetSingleton().Post([cold = std::move(cold), done] {
				struct Finished
				{
					std::atomic<bool>& flag;
					~Finished() { flag.store(true, std::memory_order_release); }
				} finished{ *done };
				OSF_PROFILE_SCOPE("Load.Warm.Decode");
				// Successes land in the import caches. A failure caches nothing, so Load repeats it and reports it.
				// Bytes read before a content reload are stale: the importer keeps those results out of the cache.
				for (const auto& clip : cold) {
					if (clip.af) {
						if (clip.generation == Serialization::AFImport::CacheGeneration())
							(void)Serialization::AFImport::LoadAnimation(clip.key, clip.bytes, clip.rigKey, [&clip] { return clip.rig; }, clip.generation);
					} else if (clip.generation == Serialization::GLTFImport::CacheGeneration()) {
						(void)Serialization::GLTFImport::LoadAnimation(clip.key, ToByteVector(clip.bytes), clip.parent, clip.animId, clip.generation);
					}
				}
			});
			return done;
		}
	}
}
