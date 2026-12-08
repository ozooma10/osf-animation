#include "Scene/AlignmentStore.h"
#include "API/Health.h"
#include "Util/RegistryFiles.h"
#include <fstream>
#include <Windows.h>
#undef ERROR

namespace OSF::Scene::Alignment
{
	namespace
	{
		std::mutex g_lock;
		StoredOverrides g_overrides;
#ifdef OSF_ANIMATION_SMOKE
		std::filesystem::path g_smokeFile;
#endif
		std::filesystem::path DefaultFilePath()
		{
			if (const auto dir = SFSE::log::log_directory()) return dir->parent_path() / "OSF" / "alignment-overrides.json";
			return {};
		}
		std::filesystem::path UserFilePath()
		{
#ifdef OSF_ANIMATION_SMOKE
			if (!g_smokeFile.empty()) return g_smokeFile;
#endif
			return DefaultFilePath();
		}
		void Problem(const char* detail)
		{
			REX::ERROR("[Scene] alignment-overrides.json: {}", detail);
			API::Health::Report("alignment.overrides", "alignment.storage", API::Health::Severity::kWarning, detail);
		}
	}
#ifdef OSF_ANIMATION_SMOKE
	void SetFileForSmoke(const std::filesystem::path& file)
	{
		{ std::lock_guard l{ g_lock }; g_smokeFile = file; Table empty; g_overrides.Saved(empty); }
		Load();
	}
#endif
	void Load()
	{
		PrepareReload()();
	}
	std::function<void()> PrepareReload()
	{
		std::uint64_t generation{};
		std::filesystem::path file;
		std::optional<Table> next;
		const char* problem = nullptr;
		try {
			{
				std::lock_guard l{ g_lock };
				generation = g_overrides.generation;
#ifdef OSF_ANIMATION_SMOKE
				file = g_smokeFile;
#endif
			}
			if (file.empty()) file = DefaultFilePath();
			if (file.empty()) {
				problem = "User directory is unavailable; alignment overrides were not loaded.";
			} else if (!std::filesystem::exists(file)) {
				next.emplace();
			} else if (std::filesystem::file_size(file) > Util::kMaxRegistryFileBytes) {
				problem = "Alignment file exceeds the size limit; previous overrides retained.";
			} else {
				std::uint64_t bytes{};
				const auto input = Util::ReadRegistryFile(file, Util::kMaxRegistryFileBytes, bytes);
				std::size_t skipped{};
				if (input) next = Parse(nlohmann::json::parse(*input, nullptr, false, true), &skipped);
				if (!next) problem = "Invalid or unreadable alignment file; previous overrides retained.";
				else if (skipped) problem = "Invalid alignment entries were skipped; valid overrides were loaded.";
			}
		} catch (...) { problem = "Alignment file could not be loaded; previous overrides retained."; }
		return [generation, next = std::move(next), problem]() mutable {
			std::lock_guard l{ g_lock };
			if (!g_overrides.Publish(generation, next)) return;
			if (problem) Problem(problem);
			else API::Health::Clear("alignment.overrides");
		};
	}
	std::vector<Delta> Read(std::string_view node, const std::vector<std::string>& roles)
	{
		std::lock_guard l{ g_lock };
		std::vector<Delta> result;
		for (const auto& role : RoleKeys(roles)) result.push_back(Find(g_overrides.table, node, role));
		return result;
	}
	bool Save(const std::string& node, const std::vector<std::string>& roles, const std::vector<Delta>& values)
	{
		if (node.empty() || roles.size() != values.size() || !std::ranges::all_of(values, Valid)) return false;
		std::lock_guard l{ g_lock };
		if (g_overrides.loadFailed) { Problem("Alignment file was not loaded; repair it and reload before saving. Changes remain unsaved."); return false; }
		try {
			auto next = g_overrides.table;
			const auto keys = RoleKeys(roles);
			for (std::size_t i = 0; i < keys.size(); ++i) Put(next, node, keys[i], values[i]);
			const auto doc = Serialize(next);
			const auto text = doc.dump(2);
			std::size_t skipped = 0;
			if (text.size() > Util::kMaxRegistryFileBytes || !Parse(doc, &skipped) || skipped) { Problem("Alignment table contains invalid entries or exceeds supported limits; changes remain unsaved."); return false; }
			const auto file = UserFilePath();
			if (file.empty()) { Problem("User directory is unavailable; changes remain unsaved."); return false; }
			std::filesystem::create_directories(file.parent_path());
			auto tmp = file; tmp += ".tmp";
			std::ofstream output(tmp, std::ios::binary | std::ios::trunc);
			output << text;
			output.close();
			if (!output || !::MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
				Problem("Alignment file could not be replaced; changes remain unsaved."); return false;
			}
			g_overrides.Saved(next);
			API::Health::Clear("alignment.overrides");
			return true;
		} catch (...) { Problem("Alignment file could not be saved; changes remain unsaved."); return false; }
	}
}
