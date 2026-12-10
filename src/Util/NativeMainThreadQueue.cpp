#include "Util/NativeMainThreadQueue.h"

#include "Profiling/Profile.h"

#include <atomic>
#include <exception>
#include <iterator>
#include <mutex>
#include <utility>

namespace OSF::Util::NativeMainThreadQueue
{
	namespace
	{
		struct QueueState
		{
			struct Entry
			{
				std::function<void()> task;
				bool                  worldScoped{ true };
			};
			std::mutex         lock;
			std::vector<Entry> pending;
		};

		QueueState& State()
		{
			// Process lifetime: never destroy queued closures (which may hold engine NiPointers)
			// during DLL_PROCESS_DETACH after Starfield has torn down world/memory pools.
			static auto* const state = new QueueState();
			return *state;
		}

		thread_local bool           g_draining = false;
		std::atomic<FailureHandler> g_failure{ nullptr };

		void Report(const char* a_what) noexcept
		{
			if (const auto handler = g_failure.load(std::memory_order_acquire))
				handler(a_what);
		}
	}

	void SetFailureHandler(FailureHandler a_handler) { g_failure.store(a_handler, std::memory_order_release); }

	void Post(std::function<void()> a_task)
	{
		auto& state = State();
		std::lock_guard lock{ state.lock };
		state.pending.push_back({ std::move(a_task), true });
	}

	void PostPersistent(std::function<void()> a_task)
	{
		auto& state = State();
		std::lock_guard lock{ state.lock };
		state.pending.push_back({ std::move(a_task), false });
	}

	void PostBatch(std::vector<std::function<void()>> a_tasks)
	{
		if (a_tasks.empty()) return;
		auto& state = State();
		std::lock_guard lock{ state.lock };
		state.pending.reserve(state.pending.size() + a_tasks.size());
		for (auto& task : a_tasks) {
			state.pending.push_back({ std::move(task), true });
		}
	}

	void DiscardWorldTasks()
	{
		std::vector<std::function<void()>> discarded;
		{
			auto& state = State();
			std::lock_guard lock{ state.lock };
			if (state.pending.empty()) return;
			std::vector<QueueState::Entry> kept;
			kept.reserve(state.pending.size());
			discarded.reserve(state.pending.size());
			for (auto& entry : state.pending) {
				if (entry.worldScoped) {
					discarded.push_back(std::move(entry.task));
				} else {
					kept.push_back(std::move(entry));
				}
			}
			state.pending.swap(kept);
		}
		// Destroy outside state.lock so cancellation callbacks cannot deadlock if they re-post.
		discarded.clear();
	}

	bool IsDraining() { return g_draining; }

	void Drain(void (*a_then)())
	{
		if (g_draining)
			return;  // a callback cannot pull next-frame work into this batch
		std::vector<QueueState::Entry> batch;
		{
			auto& state = State();
			std::lock_guard lock{ state.lock };
			batch.swap(state.pending);
		}
		struct Guard
		{
			Guard() { g_draining = true; }
			~Guard() { g_draining = false; }
		} guard;
		// The frame hook is noexcept: one failing task must not terminate the game or strand
		// the cleanup tasks (ledger undo, lock release) queued behind it.
		const auto run = [](auto&& a_task) {
			try {
				a_task();
			} catch (const std::exception& e) {
				Report(e.what());
			} catch (...) {
				Report(nullptr);
			}
		};
		OSF_PROFILE_GAUGE("MainQueue.BatchSize", batch.size());
		for (auto& entry : batch) {
			// Untagged tasks are measured here; OSF_PROFILE_TASK call sites add their own named scope.
			OSF_PROFILE_SCOPE("MainQueue.Task");
			run(entry.task);
		}
		if (a_then)
			run(a_then);
	}
}
