#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace OSF::Content
{
	// Admission and completion are frame-owned. The loader may invalidate an
	// intent from another thread without waiting for file IO or a provider.
	class ReloadRequests
	{
	public:
		using Completion = std::function<void(std::int32_t)>;
		struct Job
		{
			std::uint64_t generation;
			std::vector<Completion> waiters;
		};
		using Handle = std::shared_ptr<Job>;

		bool Admit(Completion completion, const std::function<void(Handle)>& start)
		{
			if (!completion) return false;
			if (active && Current(active)) {
				active->waiters.push_back(std::move(completion));
				return true;
			}
			auto job = std::make_shared<Job>();
			job->generation = generation.load(std::memory_order_acquire);
			job->waiters.push_back(std::move(completion));
			start(job); // If dispatch fails the caller retains its callback context.
			active = std::move(job);
			return true;
		}
		void Supersede() { generation.fetch_add(1, std::memory_order_acq_rel); }
		bool Current(const Handle& job) const { return job->generation == generation.load(std::memory_order_acquire); }
		void Published(const Handle& job)
		{
			// A notification may synchronously request another reload. It must read
			// the next set of files even while the first worker retires old storage.
			if (active == job) active.reset();
		}
		void Finish(const Handle& job, std::int32_t count)
		{
			if (active == job) active.reset();
			if (!Current(job)) count = -1;
			auto waiters = std::move(job->waiters);
			for (auto& callback : waiters) {
				try { callback(count); } catch (...) {} // One consumer cannot strand another.
			}
		}
	private:
		std::atomic<std::uint64_t> generation{1};
		Handle active;
	};
}
