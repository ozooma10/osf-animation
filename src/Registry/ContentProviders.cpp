#include "Registry/ContentRegistry.h"
#include "Profiling/Profile.h"
#include "Registry/ContentRegistryClips.h"
#include "Util/StringUtil.h"
#include "Util/Species.h"

namespace OSF::Registry
{
	bool ContentRegistry::RegisterClipProvider(std::string owner, ClipProvider callback, bool workerSafe)
	{
		if (owner.empty() || owner.size() > 128 || !callback) return false;
		auto provider = std::make_shared<Provider>();
		provider->callback = std::move(callback);
		provider->workerSafe = workerSafe;
		std::lock_guard lock(providerMutex);
		const auto [it, inserted] = providers.emplace(std::move(owner), std::move(provider));
		if (!inserted) return false;
		try { snapshot.store(BuildPublication(*base, providers, {})); }
		catch (...) { providers.erase(it); throw; }
		++providerRevision;
		return true;
	}

	bool ContentRegistry::UnregisterClipProvider(std::string_view owner)
	{
		std::lock_guard lock(providerMutex);
		auto removed = providers.extract(std::string(owner));
		if (removed.empty()) return false;
		try { snapshot.store(BuildPublication(*base, providers, {})); }
		catch (...) { providers.insert(std::move(removed)); throw; }
		++providerRevision;
		// A worker may have copied the old roster. Wait for a running opt-in callback,
		// then prevent invocation through any such copy after the owner releases context.
		std::lock_guard call(removed.mapped()->callMutex);
		removed.mapped()->registered = false;
		return true;
	}

	void ContentRegistry::LoadAll()
	{
		OSF_PROFILE_SCOPE("Registry.LoadAll");
		auto prepared = PrepareBase({});
		std::lock_guard lock(providerMutex);
		auto published = BuildPublication(*prepared, providers, {});
		base = std::move(prepared);
		snapshot.store(published);
		LogPublication(*base, *published);
	}

	bool ContentRegistry::ReloadAsync(const FrameDispatch& onFrame, const std::function<void()>& afterPublish)
	{
		OSF_PROFILE_SCOPE("Registry.LoadAll");
		std::shared_ptr<const Base> previous;
		{
			std::lock_guard lock(providerMutex);
			previous = base;
		}
		const auto prepared = PrepareBase(onFrame);
		for (;;) {
			Providers roster;
			std::uint64_t revision;
			{
				std::lock_guard lock(providerMutex);
				if (previous != base) return false;
				roster = providers;
				revision = providerRevision;
			}
			const auto publication = BuildPublication(*prepared, roster, onFrame);
			std::shared_ptr<const ContentRegistrySnapshot> retired;
			bool committed = false;
			onFrame([&] {
				{
					std::lock_guard lock(providerMutex);
					if (previous != base || revision != providerRevision) return;
					base = prepared;
					retired = snapshot.exchange(publication);
					committed = true;
				}
				if (afterPublish) afterPublish();
			});
			// Pin both retired snapshots until back on the worker. Rebuild only the provider
			// projection if a registration changed while parsing files or preparing a reply.
			if (committed) {
				LogPublication(*prepared, *publication);
				return true;
			}
		}
	}

	std::shared_ptr<const ContentRegistrySnapshot> ContentRegistry::BuildPublication(
		const Base& sourceBase, const Providers& roster, const FrameDispatch& onFrame)
	{
		OSF_PROFILE_SCOPE("Registry.PublishProviders");
		const auto& baseSnapshot = sourceBase.content;
		auto next = std::make_shared<ContentRegistrySnapshot>(*baseSnapshot);
		for (const auto& [owner, provider] : roster) {
			try {
				std::vector<API::ClipScene> entries;
				auto invoke = [&] {
					std::lock_guard call(provider->callMutex);
					if (provider->registered) entries = provider->callback(*baseSnapshot);
				};
				if (onFrame && !provider->workerSafe) onFrame(invoke);
				else invoke();
				if (entries.size() > 100000) throw std::runtime_error("too many clip scenes");
				std::unordered_map<std::string, NodeDef> additions;
				for (const auto& entry : entries) {
					const auto id = Util::ToLower(entry.id);
					if (id.empty() || id.size() > 512 || next->nodes.contains(id) || additions.contains(id))
						throw std::runtime_error("invalid or duplicate scene id");
					const auto source = baseSnapshot->nodes.find(Util::ToLower(entry.source));
					if (source == baseSnapshot->nodes.end())
						throw std::runtime_error("unknown source node");
					const auto& node = source->second;
					if (entry.stage >= node.stages.size() || entry.clip >= node.stages[entry.stage].clips.size())
						throw std::runtime_error("unknown source stage or clip");
					auto clip = node.stages[entry.stage].clips[entry.clip];
					const auto installed = baseSnapshot->clipAvailability.find(clip.file);
					if (installed == baseSnapshot->clipAvailability.end() || !installed->second)
						throw std::runtime_error("source clip is unavailable");
					if (entry.clearOffset) clip.offset.reset();
					NodeDef def;
					def.id = entry.id;
					def.name = entry.name;
					def.provider = owner;
					def.sourceKind = CatalogSourceKind::kProvidedScene;
					def.sourceFile = source->second.sourceFile;
					def.pack = source->second.pack;
					def.folder = source->second.folder;
					def.species = Util::SpeciesFromAnimPath(clip.file);
					if (def.species.empty()) def.species = "human";
					def.unlisted = entry.unlisted;
					def.library = entry.library;
					def.playerInputLock = entry.playerInputLock;
					def.fade = entry.fade;
					def.worldPlacement = Animation::WorldPlacementFromFollowActor(entry.followActor);
					def.roles.emplace_back();
					def.tags = entry.tags;
					for (const auto& tag : def.tags) def.tagSet.insert(Util::ToLower(tag));
					StageDef stage;
					stage.name = def.name;
					stage.tags = def.tags;
					stage.clips.push_back(std::move(clip));
					def.stages.push_back(std::move(stage));
					additions.emplace(id, std::move(def));
				}
				next->nodes.merge(additions);
			} catch (const std::exception& e) {
				REX::ERROR("[Registry] content provider '{}' rejected: {}", owner, e.what());
			} catch (...) {
				REX::ERROR("[Registry] content provider '{}' failed", owner);
			}
		}
		FinalizePublication(*next, sourceBase.files);
		return next;
	}
}
