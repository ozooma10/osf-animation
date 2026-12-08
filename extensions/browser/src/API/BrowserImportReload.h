#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace OSF::API
{
	// Frame-owner state. A reload reply needs both the published engine content and the
	// Browser's metadata for that publication. Old-world completions cannot reply to a new view.
	class BrowserImportReload
	{
	public:
		using Finish = std::function<void(std::int32_t, bool)>;
		std::uint64_t Begin(Finish finish)
		{
			if (m_finish || !finish) return 0;
			if (++m_token == 0) ++m_token;
			m_finish = std::move(finish);
			return m_token;
		}
		bool EngineCompleted(std::uint64_t token, std::int32_t count)
		{
			if (!m_finish || token != m_token || m_count) return false;
			if (count < 0) {
				auto finish = std::exchange(m_finish, {});
				finish(count, false);
				return false;
			}
			m_count = count;
			return true;
		}
		bool MetadataPublished(bool success)
		{
			if (!m_count) return false;
			auto count = std::exchange(m_count, std::nullopt);
			auto finish = std::exchange(m_finish, {});
			finish(*count, success);
			return true;
		}
		void Reset()
		{
			m_finish = {};
			m_count.reset();
		}
	private:
		std::uint64_t m_token{};
		std::optional<std::int32_t> m_count;
		Finish m_finish;
	};
}
