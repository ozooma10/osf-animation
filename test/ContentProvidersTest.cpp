#include "Check.h"
#include "Registry/ContentRegistry.h"
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <thread>

namespace
{
	using OSF::Registry::ContentRegistry;
	using OSF::Test::Check;
	enum class Outcome { Published, Superseded, Canceled };
	struct CanceledFrame {};

	// The real loader runs on a worker. Each frame dispatch blocks that worker until
	// this test thread chooses to execute or cancel its exact pending command.
	Outcome RunReload(ContentRegistry& registry, const std::function<bool()>& beforeFrame,
		const std::function<void()>& afterPublish)
	{
		std::mutex lock;
		std::condition_variable wake;
		std::packaged_task<void(bool)> pending;
		bool done{};
		Outcome outcome{};
		std::exception_ptr error;
		std::thread worker([&] {
			try {
				const auto dispatch = [&](std::function<void()> command) {
					std::packaged_task<void(bool)> task([command = std::move(command)](bool execute) {
						if (!execute) throw CanceledFrame{};
						command();
					});
					auto result = task.get_future();
					{
						std::lock_guard guard(lock);
						pending = std::move(task);
					}
					wake.notify_one();
					result.get();
				};
				outcome = registry.ReloadAsync(dispatch, afterPublish) ? Outcome::Published : Outcome::Superseded;
			} catch (const CanceledFrame&) { outcome = Outcome::Canceled; }
			catch (...) { error = std::current_exception(); }
			{
				std::lock_guard guard(lock);
				done = true;
			}
			wake.notify_one();
		});
		for (;;) {
			std::packaged_task<void(bool)> command;
			{
				std::unique_lock guard(lock);
				if (!wake.wait_for(guard, std::chrono::seconds(10), [&] { return done || pending.valid(); })) {
					Check(false, "async registry worker produced a frame command or completed within the deadline");
					std::exit(1);
				}
				if (done) break;
				command = std::move(pending);
			}
			command(beforeFrame());
		}
		worker.join();
		if (error) std::rethrow_exception(error);
		return outcome;
	}

	void CheckAsyncProviders(ContentRegistry& registry)
	{
		const auto owner = std::this_thread::get_id();
		const auto scene = [](std::string id, std::string name) {
			OSF::API::ClipScene entry;
			entry.id = std::move(id);
			entry.name = std::move(name);
			entry.source = "test.bare";
			return std::vector{std::move(entry)};
		};
		std::atomic<int> workerCalls{};
		int affineCalls = 0, commits = 0;
		const auto workerProvider = [&](const auto&) {
			const bool background = std::this_thread::get_id() != owner;
			if (background) ++workerCalls;
			return scene("async.worker", background ? "Worker revision" : "Frame revision");
		};
		Check(registry.RegisterClipProvider("a.worker", workerProvider, true), "worker-safe provider registers");
		auto liveContext = std::make_shared<int>(0);
		std::atomic<int> staleContextCalls{};
		Check(registry.RegisterClipProvider("b.affine", [&, weak = std::weak_ptr(liveContext)](const auto&) {
			Check(std::this_thread::get_id() == owner, "original provider executes only on its frame owner in an async reload");
			if (weak.expired()) ++staleContextCalls;
			++affineCalls;
			return scene("async.affine", "Frame callback");
		}), "thread-affine provider registers");
		const auto previous = registry.ReadSnapshot();
		const auto pinned = registry.Find("async.worker");
		affineCalls = 0;
		const auto published = RunReload(registry, [&] {
			Check(registry.ReadSnapshot() == previous, "in-progress worker and provider callbacks cannot publish partial data");
			return true;
		}, [&] {
			++commits;
			const auto current = registry.Find("async.worker");
			Check(std::this_thread::get_id() == owner && registry.ReadSnapshot() != previous &&
				current && current->name == "Worker revision", "frame completion observes the fully swapped provider snapshot");
		});
		Check(published == Outcome::Published && commits == 1 && workerCalls == 1 && affineCalls == 1 &&
			pinned && pinned->name == "Frame revision" && registry.BuildNodePlan(pinned, 1).has_value(),
			"both callback affinities are honored and pinned scenes retain the original playable definition");

		std::atomic<int> retiredWorkerCalls{};
		Check(registry.RegisterClipProvider("z.retired-worker", [&, weak = std::weak_ptr(liveContext)](const auto&) {
			if (std::this_thread::get_id() != owner) ++retiredWorkerCalls;
			if (weak.expired()) ++staleContextCalls;
			return scene("async.retired", "Old worker context");
		}, true), "later worker-safe provider registers before the roster is copied");
		workerCalls = 0;
		affineCalls = 0;
		bool changed = false;
		std::atomic<int> addedOnWorker{};
		const auto retried = RunReload(registry, [&] {
			// Sorted owner a.worker has completed. The frame command for b.affine
			// now holds a copy of its old registration, immediately before invocation.
			if (!changed && workerCalls.load() == 1) {
				changed = true;
				Check(registry.UnregisterClipProvider("b.affine"), "provider is removed while its old frame command is pending");
				Check(registry.UnregisterClipProvider("z.retired-worker"), "worker-safe provider is removed after roster capture and before invocation");
				liveContext.reset();
				Check(registry.RegisterClipProvider("c.added", [&](const auto&) {
					if (std::this_thread::get_id() != owner) ++addedOnWorker;
					return scene("async.added", "Latest roster");
				}, true), "new provider can register between preparation and commit");
			}
			return true;
		}, [&] { ++commits; });
		Check(changed && retried == Outcome::Published && commits == 2 && workerCalls == 2 && addedOnWorker == 1 &&
			affineCalls == 0 && retiredWorkerCalls == 0 && staleContextCalls == 0 &&
			!registry.Find("async.affine") && !registry.Find("async.retired") && registry.Find("async.added"),
			"removed queued callback never enters expired context; stale roster is rebuilt once and only latest membership publishes");
		Check(registry.UnregisterClipProvider("c.added"), "latest roster fixture unregisters");

		workerCalls = 0;
		decltype(registry.ReadSnapshot()) syncSnapshot;
		const auto superseded = RunReload(registry, [&] {
			if (workerCalls.load() && !syncSnapshot) {
				registry.LoadAll();
				syncSnapshot = registry.ReadSnapshot();
			}
			return true;
		}, [&] { ++commits; });
		const auto winner = registry.Find("async.worker");
		Check(superseded == Outcome::Superseded && commits == 2 && syncSnapshot && registry.ReadSnapshot() == syncSnapshot &&
			winner && winner->name == "Frame revision", "newer synchronous reload wins over an older async commit");

		workerCalls = 0;
		const auto canceled = RunReload(registry, [&] { return workerCalls.load() == 0; }, [&] { ++commits; });
		Check(canceled == Outcome::Canceled && commits == 2 && registry.ReadSnapshot() == syncSnapshot &&
			pinned && pinned->name == "Frame revision", "canceling the final frame commit retains public snapshot and skips notification");
		Check(registry.UnregisterClipProvider("a.worker"), "async worker fixture unregisters");
	}
}

void CheckContentProviders()
{
	using OSF::Test::Check;
	using namespace OSF;
	auto& registry = Registry::ContentRegistry::GetSingleton();
	registry.LoadAll();
	const auto count = registry.Size();
	int calls = 0;
	const auto provider = [&](const Registry::ContentRegistrySnapshot& source) {
		++calls;
		Check(!source.nodes.contains("provider.test"), "providers receive authored content, never their own previous output");
		API::ClipScene scene;
		scene.id = "provider.test"; scene.source = "test.bare"; scene.name = "Provided clip";
		scene.unlisted = scene.library = scene.followActor = scene.clearOffset = true;
		scene.playerInputLock = false;
		return std::vector{scene};
	};
	Check(registry.RegisterClipProvider("test.provider", provider), "provider registers after the base catalog loads");
	const auto first = registry.Find("provider.test");
	Check(first && first->provider == "test.provider" && first->unlisted && !first->playerInputLock &&
		first->worldPlacement == Animation::WorldPlacementMode::kFollowActor && registry.Size() == count,
		"provided clip scenes resolve by ID with caller-selected policy without inflating authored counts");
	if (first) {
		const auto plan = registry.BuildNodePlan(first, 1);
		Check(plan.has_value(), "provided scene builds through the ordinary runtime playback-plan path");
	}
	Check(!registry.RegisterClipProvider("test.provider", provider), "duplicate owner registration is refused");
	registry.LoadAll();
	Check(calls == 2 && registry.Find("provider.test") && first && first->name == "Provided clip",
		"reload rebuilds providers while existing scene references stay valid");
	Check(registry.RegisterClipProvider("invalid.provider", [](const auto&) {
		API::ClipScene good; good.id = "provider.partial"; good.source = "test.bare";
		auto bad = good; bad.id = "TEST.BARE";
		return std::vector{good, bad};
	}), "a provider may register even when its current output is rejected");
	Check(!registry.Find("provider.partial") && registry.Find("test.bare") && registry.Find("provider.test"),
		"a colliding provider batch is rejected atomically without removing authored or other-provider scenes");
	Check(registry.UnregisterClipProvider("invalid.provider") && registry.UnregisterClipProvider("test.provider"), "providers unregister");
	Check(!registry.Find("provider.test") && first && registry.BuildNodePlan(first, 1).has_value(),
		"removal retires future lookup while a running scene can still use its pinned definition");
	Check(!registry.UnregisterClipProvider("test.provider"), "unknown owner removal is refused");
	Check(registry.RegisterClipProvider("bad-reference", [](const auto&) {
		API::ClipScene entry; entry.id = "provider.invalid-index"; entry.source = "test.bare"; entry.clip = 99;
		return std::vector{entry};
	}) && !registry.Find("provider.invalid-index"), "invalid clip indexes are rejected without dereferencing outside source data");
	Check(registry.UnregisterClipProvider("bad-reference"), "invalid provider can be removed");
	CheckAsyncProviders(registry);

	// A complete publication may include destinations supplied after file parsing.
	struct RestoreDirectory {
		std::filesystem::path previous = std::filesystem::current_path();
		~RestoreDirectory() { std::filesystem::current_path(previous); }
	} restore;
	std::filesystem::current_path(restore.previous.parent_path() / "provider-routes");
	registry.LoadAll();
	Check(registry.Size() == 2 && registry.Find("route/generated") && !registry.Find("route/provider") &&
		registry.LoadErrors().size() == 2,
		"generated clip destinations resolve while absent provider routes and dependents are rejected");
	const auto absent = registry.LoadErrors();
	const auto routeProvider = [](const auto&) {
		API::ClipScene entry; entry.id = "provider/destination"; entry.source = "route/source";
		return std::vector{entry};
	};
	Check(registry.RegisterClipProvider("routes", routeProvider), "route provider registers");
	const auto pinned = registry.Find("route/dependent");
	const auto files = registry.FileStats();
	Check(pinned && registry.Find("route/provider", pinned) && registry.Find("provider/destination", pinned) &&
		registry.Size() == 4 && registry.LoadErrors().empty(),
		"provider publication restores global routes and their dependents without reload");
	Check(files.size() == 1 && files[0].nodes == 4 && files[0].rejectedNodes == 0 &&
		files[0].clipEntries == 1 && files[0].errors == 0 && files[0].problems.empty(),
		"publication statistics exclude generated/provider nodes and retire resolved route errors");
	Check(registry.UnregisterClipProvider("routes") && !registry.Find("route/dependent") &&
		registry.LoadErrors() == absent && registry.Size() == 2,
		"provider removal revalidates routes and reports deterministic diagnostics");
	Check(registry.Find("provider/destination", pinned) && registry.Find("route/provider", pinned),
		"an existing route retains its complete original publication after provider removal");
	const auto removed = registry.FileStats();
	Check(removed.size() == 1 && removed[0].nodes == 2 && removed[0].rejectedNodes == 2 &&
		removed[0].errors == 2 && removed[0].problems.size() == 2,
		"removal recomputes accepted/rejected counts without accumulating diagnostics");
	Check(registry.RegisterClipProvider("routes", routeProvider) && registry.Find("route/dependent") &&
		registry.LoadErrors().empty(), "provider re-registration restores previously rejected routes");
	Check(registry.UnregisterClipProvider("routes"), "route provider fixture releases its registration");
}
