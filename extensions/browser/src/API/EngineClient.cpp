#include "API/EngineClient.h"
#include "API/BrowserClipLibrary.h"
#include "API/BrowserCatalogJson.h"
#include "Serialization/ClipDurationCache.h"
#include <algorithm>
#include <cctype>
#include <memory>

namespace OSF::API::EngineClient
{
	namespace { const OSFEngineAPI* g_api{}; }
	bool Connect(const OSFEngineAPI* api) {
		g_api=api && EngineTableSupported(kRequiredServices, api->version, api->size, EngineRequiredSize(kRequiredServices)) ? api : nullptr;
		if (api && !g_api) REX::ERROR("[API] Engine services incompatible: requested {:#x}/{} bytes, received {:#x}/{} bytes",
			kRequiredServices, EngineRequiredSize(kRequiredServices), api->version, api->size);
		return g_api != nullptr;
	}
	const OSFEngineAPI& Get() { return *g_api; }
	bool Post(std::function<void()> task)
	{
		if (!g_api) return false;
		auto context=std::make_unique<std::function<void()>>(std::move(task));
		const bool accepted=g_api->Post([](void* value, bool execute) noexcept {
			std::unique_ptr<std::function<void()>> owned(static_cast<std::function<void()>*>(value));
			if (execute) { try { (*owned)(); } catch (...) { REX::ERROR("[UI] Browser frame command failed"); } }
		},context.get());
		if (accepted) context.release();
		return accepted;
	}
	bool RequestContentReload(std::function<void(std::int32_t)> completed)
	{
		if (!g_api || !completed) return false;
		constexpr auto version = 0x00010003u;
		if (!EngineTableSupported(version, g_api->version, g_api->size, EngineRequiredSize(version))) {
			// Browser still supports the published services 1.0 minimum.
			if (!g_api->ReloadContent) return false;
			completed(g_api->ReloadContent());
			return true;
		}
		if (!g_api->RequestContentReload) return false;
		using Completion = std::function<void(std::int32_t)>;
		auto owned = std::make_unique<Completion>(std::move(completed));
		if (!g_api->RequestContentReload([](std::int32_t count, void* value) noexcept {
			std::unique_ptr<Completion> finish(static_cast<Completion*>(value));
			try { (*finish)(count); } catch (...) { REX::ERROR("[UI] Browser reload completion failed"); }
		}, owned.get())) return false;
		owned.release();
		return true;
	}
	void ReadJson(const char* text, void* context) noexcept
	{
		try { *static_cast<nlohmann::json*>(context)=nlohmann::json::parse(text); }
		catch (...) { *static_cast<nlohmann::json*>(context)=nullptr; }
	}
	nlohmann::json ActiveScenes() { auto result=nlohmann::json::array(); Get().ReadActiveScenes(ReadJson,&result); return result; }
	nlohmann::json MatchAnchor(RE::TESObjectREFR* ref) { auto result=nlohmann::json::array(); Get().MatchAnchor(ref,ReadJson,&result); return result; }
	nlohmann::json MatchCast(const std::vector<RE::Actor*>& actors) {
		auto result=nlohmann::json::array(); Get().MatchCast(actors.data(),static_cast<std::uint32_t>(actors.size()),ReadJson,&result); return result;
	}
	ActorIdentityInfo ActorIdentity(RE::Actor* actor) {
		nlohmann::json result=nlohmann::json::object(); Get().ReadActorIdentity(actor,ReadJson,&result);
		if (!result.is_object()) return {};
		return { result.value("species",std::string{}), result.value("gender",std::string{}) };
	}
	std::string ActorSpecies(RE::Actor* actor) { return ActorIdentity(actor).species; }
	std::string ActorGender(RE::Actor* actor) { return ActorIdentity(actor).gender; }
	CatalogData& CatalogData::GetSingleton() { static auto* value = new CatalogData(); return *value; }
	void CatalogData::Initialize(std::function<void(bool)> onChanged, std::function<void()> onDurationsChanged)
	{
		if (m_refresh) return;
		m_onChanged = std::move(onChanged);
		m_onDurationsChanged = std::move(onDurationsChanged);
		m_refresh = std::make_unique<CatalogRefreshQueue>([] {
			std::unique_ptr<Catalog::Snapshot> snapshot;
			if (!Get().ReadCatalog(BrowserCatalogJson::Read, &snapshot) || !snapshot)
				return std::unique_ptr<Catalog::Snapshot>{};
			BrowserClipLibrary::Decorate(*snapshot);
			return snapshot;
		}, [this] { Post([this] { PublishPending(); }); }, false);
	}
	void CatalogData::SetActive(bool active)
	{
		if (!m_refresh) return;
		if (active && m_refreshFailed) {
			m_refreshFailed = false;
			m_refresh->Request();
		}
		m_refresh->SetActive(active);
		if (active) PublishPending();
	}
	void CatalogData::PublishPending()
	{
		// Publish only in frame commands, never a nested metadata getter: references
		// returned by Find/FileStats remain valid throughout the current command.
		if (m_refresh) if (auto completed = m_refresh->Publish(m_snapshot)) {
			m_refreshFailed = !completed->success;
			if (completed->success) m_durationDirty.store(true, std::memory_order_release);
			if (completed->scan) Browser::ClipDurationCache::Scan(m_snapshot, m_onDurationsChanged);
			if (!completed->success) REX::ERROR("[UI] Could not refresh catalog metadata; retaining the previous catalog");
			if (m_onChanged) m_onChanged(completed->success);
		}
	}
	const Catalog::Node* CatalogData::Find(std::string_view id)
	{
		if (!m_snapshot) return nullptr;
		const auto equal=[](char a,char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
		const auto it=std::ranges::find_if(m_snapshot->nodes,[&](const auto& s) { return std::ranges::equal(s.id,id,equal); });
		return it == m_snapshot->nodes.end() ? nullptr : &*it;
	}
	void CatalogData::ForEachDef(const std::function<void(const Catalog::Node&)>& fn) { if (m_snapshot) for (const auto& scene:m_snapshot->nodes) fn(scene); }
	const std::vector<Catalog::File>& CatalogData::FileStats() { static const std::vector<Catalog::File> empty; return m_snapshot ? m_snapshot->files : empty; }
	const std::vector<std::string>& CatalogData::LoadErrors() { static const std::vector<std::string> empty; return m_snapshot ? m_snapshot->errors : empty; }
	std::size_t CatalogData::Size() { return m_snapshot ? m_snapshot->nodes.size() : 0; }
}
