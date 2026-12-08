#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace OSF::Papyrus
{
	// A waiting Papyrus stack saves its ticket as a local. The process namespace
	// and world generation keep a restored stack from consuming another job.
	// A VM task can poll while the frame owner completes a job.
	class ReloadTickets
	{
	public:
		static constexpr std::int32_t pending = -2, missing = -3;
		explicit ReloadTickets(std::string session) : prefix(std::move(session)) {}
		std::string Open(std::uint64_t world)
		{
			std::lock_guard lock(mutex);
			if (!CheckWorld(world)) return {};
			// Abandoned stacks may never poll. Reclaim completed tickets first.
			if (entries.size() >= 4096) {
				auto done = std::find_if(entries.begin(), entries.end(), [](const auto& row) { return row.second != pending; });
				if (done == entries.end()) return {};
				entries.erase(done);
			}
			auto ticket = prefix + "-" + std::to_string(++next);
			entries.emplace(ticket, pending);
			return ticket;
		}
		void Finish(std::uint64_t world, const std::string& ticket, std::int32_t result)
		{
			std::lock_guard lock(mutex);
			if (!CheckWorld(world)) return;
			if (auto it = entries.find(ticket); it != entries.end()) it->second = result;
		}
		std::int32_t Poll(std::uint64_t world, const std::string& ticket)
		{
			std::lock_guard lock(mutex);
			if (!CheckWorld(world)) return missing;
			const auto found = entries.find(ticket);
			if (found == entries.end()) return missing;
			const auto result = found->second;
			if (result != pending) entries.erase(found);
			return result;
		}
	private:
		bool CheckWorld(std::uint64_t world)
		{
			if (world < lastWorld) return false;
			if (lastWorld != world) {
				entries.clear();
				lastWorld = world;
			}
			return true;
		}
		std::mutex mutex;
		std::string prefix;
		std::uint64_t next{}, lastWorld{};
		std::map<std::string, std::int32_t> entries;
	};
}
