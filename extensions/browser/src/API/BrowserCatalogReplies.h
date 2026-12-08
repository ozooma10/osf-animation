#pragma once
#include "API/CatalogRefreshQueue.h"
#include <array>
#include <set>
#include <string>
#include <utility>

namespace OSF::API
{
	// Catalog and library replies share one immutable metadata revision. Requests from a
	// new document still get a delivery, but concurrent requests share the same worker job.
	class BrowserCatalogReplies
	{
	public:
		using Documents = std::array<std::string, 2>;
		using Queue = EngineClient::CatalogWorkQueue<Documents>;
		using Prepare = std::function<Queue::Work()>;
		using Send = std::function<void(const std::string&, bool, std::shared_ptr<const std::string>)>;

		BrowserCatalogReplies(Prepare prepare, std::function<void()> notify, Send send) :
			m_prepare(std::move(prepare)), m_send(std::move(send)), m_queue({}, std::move(notify)) {}

		// All four operations run on the frame owner. Only the returned Work runs on the worker.
		void Request(const std::string& view, bool library)
		{
			if (m_current) {
				Deliver(view, library);
				return;
			}
			m_waiting[library].insert(view);
			Publish(); // Recover a completed notification canceled by world replacement.
			if (!m_current) Start();
		}
		void Invalidate()
		{
			m_current.reset();
			m_building = false;
			if (!m_waiting[0].empty() || !m_waiting[1].empty()) Start();
		}
		void Hide()
		{
			for (auto& lane : m_waiting) {
				m_replayOnShow |= !lane.empty();
				lane.clear();
			}
		}
		void Refresh(const std::string& view, bool visible)
		{
			Invalidate();
			m_replayOnShow = true;
			if (visible) Show(view);
		}
		void Show(const std::string& view)
		{
			if (!std::exchange(m_replayOnShow, false)) return;
			Request(view, false);
			Request(view, true);
		}
		void Publish()
		{
			if (!m_building) return;
			const auto completed = m_queue.Publish(m_current);
			if (!completed) return;
			m_building = false;
			if (!completed->success) return; // A subsequent request retries.
			for (std::size_t lane = 0; lane < m_waiting.size(); ++lane) {
				for (const auto& view : m_waiting[lane]) Deliver(view, lane != 0);
				m_waiting[lane].clear();
			}
		}
	private:
		void Start()
		{
			if (m_building) return;
			if (auto work = m_prepare()) {
				m_queue.Request(false, std::move(work));
				m_building = true;
			}
		}
		void Deliver(const std::string& view, bool library)
		{
			m_send(view, library, std::shared_ptr<const std::string>(m_current, &(*m_current)[library]));
		}
		Prepare m_prepare;
		Send m_send;
		std::array<std::set<std::string>, 2> m_waiting;
		std::shared_ptr<const Documents> m_current;
		bool m_building{};
		bool m_replayOnShow{};
		Queue m_queue;
	};
}
