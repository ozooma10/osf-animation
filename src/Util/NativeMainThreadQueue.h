#pragma once

#include <functional>
#include <vector>

namespace OSF::Util::NativeMainThreadQueue
{
	// Any thread. Always deferred, including posts made by a command during Drain().
	// Discarded by DiscardWorldTasks() on world replacement.
	void Post(std::function<void()> a_task);

	// Any thread. Survives DiscardWorldTasks() (process-scoped work such as HUD/profiler tasks).
	void PostPersistent(std::function<void()> a_task);

	// Order preserved within one frame batch.
	void PostBatch(std::vector<std::function<void()>> a_tasks);

	// Drops all queued world-scoped tasks without executing them so captured old-world
	// NiPointers and cross-DLL contexts release before world teardown.
	void DiscardWorldTasks();

	bool IsDraining();  // current thread is executing the verified frame batch

	// Frame-hook owner only. Runs one finite batch without holding the queue lock, then `a_then`,
	// still inside the drain. A task that throws is reported and skipped; the rest still runs.
	void Drain(void (*a_then)() = nullptr);

	// Receives the exception text of a failed task (nullptr when it was not a std::exception).
	using FailureHandler = void (*)(const char* a_what) noexcept;
	void SetFailureHandler(FailureHandler a_handler);
}
