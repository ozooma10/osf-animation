#pragma once
#include "Profiling/Profile.h"
#include "Util/NativeMainThreadQueue.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace OSF::API
{
	// Engine notification state only. Holding the recursive lock through dispatch permits self-removal
	// while making removal from another thread wait for its callback to finish.
	class EngineServiceState
	{
	public:
		using Callback = std::function<void(std::uint32_t)>;
		std::uint64_t Subscribe(Callback callback)
		{
			if (!callback) return 0;
			std::lock_guard lock(m_mutex);
			const auto token = ++m_next;
			m_callbacks.emplace(token, std::make_shared<Callback>(std::move(callback)));
			return token;
		}
		bool Unsubscribe(std::uint64_t token)
		{
			std::lock_guard lock(m_mutex);
			return m_callbacks.erase(token) != 0;
		}
		void Notify(std::uint32_t event)
		{
			std::lock_guard lock(m_mutex);
			const auto callbacks = m_callbacks;
			for (const auto& [token, callback] : callbacks) {
				if (m_callbacks.contains(token)) { try { (*callback)(event); } catch (...) {} }
			}
		}
		bool Post(void (*callback)(void*, bool), void* context)
		{
			return PostImpl(callback, context, false);
		}
		bool PostPersistent(void (*callback)(void*, bool), void* context)
		{
			return PostImpl(callback, context, true);
		}
		std::uint64_t Epoch() const { return m_epoch.load(std::memory_order_acquire); }
		void ResetWorld() { m_epoch.fetch_add(1, std::memory_order_acq_rel); Notify(1); }
	private:
		bool PostImpl(void (*callback)(void*, bool), void* context, bool persistent)
		{
			if (!callback) return false;
			struct PostedCallback
			{
				PostedCallback(void (*fn)(void*, bool), void* ctx) noexcept : callback(fn), context(ctx) {}
				PostedCallback(const PostedCallback&) = delete;
				PostedCallback& operator=(const PostedCallback&) = delete;
				void (*callback)(void*, bool){};
				void* context{};
				void Invoke(bool execute) noexcept
				{
					if (const auto fn = std::exchange(callback, nullptr)) {
						try { fn(context, execute); } catch (...) {}
					}
				}
				~PostedCallback() { Invoke(false); }
			};
			std::shared_ptr<PostedCallback> posted;
			try {
				posted = std::make_shared<PostedCallback>(callback, context);
				if (persistent) {
					Util::NativeMainThreadQueue::PostPersistent(OSF_PROFILE_TASK("API.PersistentFrameCallback",
						[posted] { posted->Invoke(true); }));
				} else {
					const auto epoch = Epoch();
					Util::NativeMainThreadQueue::Post(OSF_PROFILE_TASK("API.FrameCallback",
						[posted, epoch, this] { posted->Invoke(epoch == Epoch()); }));
				}
				return true;
			} catch (...) {
				// Queue rejected/threw before taking ownership; caller keeps context.
				if (posted) posted->callback = nullptr;
				return false;
			}
		}
		std::recursive_mutex m_mutex;
		std::map<std::uint64_t, std::shared_ptr<Callback>> m_callbacks;
		std::uint64_t m_next{};
		std::atomic<std::uint64_t> m_epoch{1};
	};
}
