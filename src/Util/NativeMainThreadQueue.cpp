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
		thread_local bool                  g_draining = false;
		std::mutex g_lock;
		std::vector<std::function<void()>> g_pending;
		std::atomic<FailureHandler>        g_failure{ nullptr };

		void Report(const char* a_what) noexcept
		{
			if (const auto handler = g_failure.load(std::memory_order_acquire))
				handler(a_what);
		}
	}

	void SetFailureHandler(FailureHandler a_handler) { g_failure.store(a_handler, std::memory_order_release); }

	void Post(std::function<void()> a_task)
	{
		std::lock_guard lock{ g_lock };
		g_pending.push_back(std::move(a_task));
	}

	void PostBatch(std::vector<std::function<void()>> a_tasks)
	{
		if (a_tasks.empty()) return;
		std::lock_guard lock{ g_lock };
		g_pending.insert(g_pending.end(),
			std::make_move_iterator(a_tasks.begin()), std::make_move_iterator(a_tasks.end()));
	}

	bool IsDraining() { return g_draining; }

	void Drain(void (*a_then)())
	{
		if (g_draining)
			return;  // a callback cannot pull next-frame work into this batch
		std::vector<std::function<void()>> batch;
		{
			std::lock_guard lock{ g_lock };
			batch.swap(g_pending);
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
		for (auto& task : batch) {
			// Untagged tasks are measured here; OSF_PROFILE_TASK call sites add their own named scope.
			OSF_PROFILE_SCOPE("MainQueue.Task");
			run(task);
		}
		if (a_then)
			run(a_then);
	}
}
