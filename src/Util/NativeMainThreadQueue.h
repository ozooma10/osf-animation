#pragma once

#include <functional>
#include <vector>

namespace OSF::Util::NativeMainThreadQueue
{
	// Any thread. Always deferred, including posts made by a command during Drain().
	void Post(std::function<void()> a_task);

	// Order preserved within one frame batch.
	void PostBatch(std::vector<std::function<void()>> a_tasks);

	bool IsDraining();  // current thread is executing the verified frame batch

	// Frame-hook owner only. Runs one finite batch without holding the queue lock. A task that
	// throws is reported and skipped; the rest of the batch still runs.
	void Drain();

	// Receives the exception text of a failed task (nullptr when it was not a std::exception).
	using FailureHandler = void (*)(const char* a_what) noexcept;
	void SetFailureHandler(FailureHandler a_handler);
}
