#include "Equipment/GearRegistry.h"
#include "Packs/PackReload.h"
#include "Packs/ReloadRequests.h"
#include "Profiling/Profile.h"

#include "API/Health.h"
#include "API/EngineServices.h"
#include "Scene/AlignmentStore.h"
#include "Registry/ContentRegistry.h"
#include "Registry/SoundRegistry.h"
#include "Serialization/AFImport.h"
#include "Serialization/GLTFImport.h"
#include "Util/NativeMainThreadQueue.h"
#include <condition_variable>
#include <deque>
#include <future>
#include <thread>

namespace OSF::Content
{
	namespace
	{
		ReloadRequests g_requests;
		std::atomic<std::uint64_t> g_world{1};

		// Process-lifetime worker. Only worker code waits for a requested frame.
		class ReloadWorker
		{
		public:
			void Post(std::function<void()> task)
			{
				std::lock_guard lock(mutex);
				tasks.push_back(std::move(task));
				wake.notify_one();
			}
		private:
			std::mutex mutex;
			std::condition_variable_any wake;
			std::deque<std::function<void()>> tasks;
			std::jthread worker{[this](std::stop_token stop) {
				for (;;) {
					std::function<void()> task;
					{
						std::unique_lock lock(mutex);
						if (!wake.wait(lock, stop, [&] { return !tasks.empty(); })) return;
						task = std::move(tasks.front());
						tasks.pop_front();
					}
					task();
				}
			}};
		};
		struct Canceled {};
		struct EndProfile { ~EndProfile() { OSF_PROFILE_RELOAD_END(); } };
		void CheckIntent(const ReloadRequests::Handle& job)
		{
			if (!g_requests.Current(job)) throw Canceled{};
		}
		void ClearClips()
		{
			Serialization::GLTFImport::ClearCache();
			Serialization::AFImport::ClearCache();
			REX::DEBUG("[Registry] content reload: clip caches cleared");
		}
		void Run(const ReloadRequests::Handle& job)
		{
			OSF_PROFILE_SCOPE("Registry.ReloadAll");
			std::int32_t count = -1;
			try {
				CheckIntent(job);
				auto gear = Equipment::Gear::PrepareReload();
				auto sound = Registry::SoundRegistry::GetSingleton().PrepareReload();
				auto alignment = Scene::Alignment::PrepareReload();
				auto clearGltf = Serialization::GLTFImport::PrepareCacheClear();
				auto clearAf = Serialization::AFImport::PrepareCacheClear();
				auto& registry = Registry::ContentRegistry::GetSingleton();
				const auto onFrame = [&](std::function<void()> operation) {
					CheckIntent(job);
					auto task = std::make_shared<std::packaged_task<void()>>([job, operation = std::move(operation)] {
						CheckIntent(job);
						operation();
					});
					auto finished = task->get_future();
					Util::NativeMainThreadQueue::Post([task] { (*task)(); });
					finished.get();
				};
				if (!registry.ReloadAsync(onFrame, [&] {
					clearGltf();
					clearAf();
					gear();
					sound();
					alignment();
					API::Health::ReportRegistryLoad();
					count = static_cast<std::int32_t>(registry.Size());
					g_requests.Published(job);
					API::EngineServices::ContentReloaded();
				})) count = -1;
			} catch (const Canceled&) {
				REX::DEBUG("[Registry] superseded pack reload discarded");
			} catch (const std::exception& e) {
				REX::ERROR("[Registry] pack reload failed: {}", e.what());
				count = -1;
			} catch (...) {
				REX::ERROR("[Registry] pack reload failed");
				count = -1;
			}
			Util::NativeMainThreadQueue::Post([job, count] {
				EndProfile endProfile;
				g_requests.Finish(job, count);
			});
		}
	}

	bool RequestReload(std::function<void(std::int32_t)> completion)
	{
		try {
			return g_requests.Admit(std::move(completion), [](auto job) {
				OSF_PROFILE_RELOAD_BEGIN();
				try {
					static auto* worker = new ReloadWorker;
					worker->Post([job = std::move(job)] { Run(job); });
				} catch (...) {
					OSF_PROFILE_RELOAD_END();
					throw;
				}
			});
		} catch (...) {
			REX::ERROR("[Registry] could not schedule a pack reload");
			return false;
		}
	}

	void ResetReloadWorld()
	{
		g_requests.Supersede();
		g_world.fetch_add(1, std::memory_order_acq_rel);
	}
	std::uint64_t ReloadWorld() { return g_world.load(std::memory_order_acquire); }

	std::int32_t ReloadAll()
	{
		g_requests.Supersede();
		OSF_PROFILE_RELOAD_BEGIN();
		EndProfile endProfile;
		OSF_PROFILE_SCOPE("Registry.ReloadAll");
		ClearClips();

		auto& registry = Registry::ContentRegistry::GetSingleton();
		registry.LoadAll();
		Equipment::Gear::LoadAll();
		Registry::SoundRegistry::GetSingleton().LoadAll();
		Scene::Alignment::Load();
		API::Health::ReportRegistryLoad();

		API::EngineServices::ContentReloaded();
		return static_cast<std::int32_t>(registry.Size());
	}
}
