#include "Check.h"

#include "API/NativeSceneEventRegistry.h"
#include "API/SceneEventPayload.h"
#include "Scene/FacePerformance.h"

#include <chrono>
#include <condition_variable>
#include <future>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using OSF::Test::Finish;

// Consumers of the old prefix must not mistake former tail padding for a new field.
static_assert(offsetof(OSF::API::OSFSceneEvent, result) == 80);
static_assert(offsetof(OSF::API::OSFSceneEvent, cause) == 88);
static_assert(offsetof(OSF::API::OSFSceneEvent, detectedNs) == 96);

namespace
{
	struct Recorder
	{
		std::vector<std::string> calls;
	};

	void Record(const OSF::API::OSFSceneEvent* a_event, void* a_context)
	{
		auto& recorder = *static_cast<Recorder*>(a_context);
		recorder.calls.emplace_back(a_event->cue);
		CHECK(a_event->size == sizeof(OSF::API::OSFSceneEvent));
	}

	struct SelfRemoving
	{
		OSF::API::NativeSceneEventRegistry* registry;
		std::uint64_t token = 0;
		int calls = 0;
	};

	void RemoveSelf(const OSF::API::OSFSceneEvent*, void* a_context)
	{
		auto& self = *static_cast<SelfRemoving*>(a_context);
		++self.calls;
		CHECK(self.registry->Unregister(self.token));
	}

	void Throw(const OSF::API::OSFSceneEvent*, void*)
	{
		throw std::runtime_error("consumer failure");
	}

	void Increment(const OSF::API::OSFSceneEvent*, void* a_context)
	{
		++*static_cast<int*>(a_context);
	}

	struct BlockingCallback
	{
		std::mutex lock;
		std::condition_variable cv;
		bool entered = false;
		bool release = false;
	};

	void Block(const OSF::API::OSFSceneEvent*, void* a_context)
	{
		auto& state = *static_cast<BlockingCallback*>(a_context);
		std::unique_lock lock{ state.lock };
		state.entered = true;
		state.cv.notify_all();
		state.cv.wait(lock, [&] { return state.release; });
	}

	struct SelfRemovingWithPeer
	{
		OSF::API::NativeSceneEventRegistry* registry = nullptr;
		std::uint64_t token = 0;
		std::mutex lock;
		std::condition_variable cv;
		int entered = 0;
		bool unregisterStarted = false;
		bool releasePeer = false;
		bool abort = false;
		bool unregisterReturned = false;
		bool unregisterResult = false;
	};

	void RemoveSelfWhilePeerRuns(const OSF::API::OSFSceneEvent*, void* a_context)
	{
		auto& state = *static_cast<SelfRemovingWithPeer*>(a_context);
		std::unique_lock lock{ state.lock };
		const int ordinal = ++state.entered;
		state.cv.notify_all();
		if (ordinal == 1) {
			state.cv.wait(lock, [&] { return state.entered == 2 || state.abort; });
			if (state.abort) return;
			state.unregisterStarted = true;
			state.cv.notify_all();
			lock.unlock();
			const bool result = state.registry->Unregister(state.token);
			lock.lock();
			state.unregisterResult = result;
			state.unregisterReturned = true;
			state.cv.notify_all();
		} else {
			state.cv.wait(lock, [&] { return state.releasePeer || state.abort; });
		}
	}

	void TestLoadBeginFaceRelease()
	{
		using namespace OSF::Scene::FacePerformance::detail;
		struct Track { int* controller; int previous, applied; bool yielded; };
		int owned = 1, superseded = 2, yielded = 1, unloaded = 1, replaced = 1, replacement = 1;
		std::map<int, Track> tracks{
			{ 1, { &owned, 0, 1, false } }, { 2, { &superseded, 0, 1, false } },
			{ 3, { &yielded, 0, 1, true } }, { 4, { &unloaded, 0, 1, false } },
			{ 5, { &replaced, 0, 1, false } }
		};
		std::map<int, int*> live{ { 1, &owned }, { 2, &superseded }, { 3, &yielded }, { 4, nullptr }, { 5, &replacement } };
		std::mutex mutex;
		int visited = 0, reads = 0, writes = 0;
		const auto restore = [&](int id, const Track& track) {
			CHECK(tracks.empty()); // discard ownership before any engine call is made
			++visited;
			auto* controller = live.at(id);
			if (Owns(track, controller, [&](int* value) { ++reads; return *value; })) {
				*controller = track.previous;
				++writes;
			}
		};
		ReleaseBeforeLoad(tracks, mutex, restore);
		CHECK(owned == 0 && superseded == 2 && yielded == 1 && replacement == 1);
		CHECK(tracks.empty() && visited == 5 && reads == 2 && writes == 1);
		ReleaseBeforeLoad(tracks, mutex, restore); // repeated notification or another attempt after refusal
		CHECK(visited == 5 && writes == 1);
	}

	void TestFacePerformanceChannels()
	{
		using namespace OSF::Scene::FacePerformance::detail;

		CHECK(NormalizeArchetype("AnimFaceArchetypePositive") == "AnimFaceArchetypePositive");
		CHECK(NormalizeArchetype("osf.face.AnimFaceArchetypeHappy") == "AnimFaceArchetypeHappy");
		CHECK(NormalizeArchetype("osf.face.Other").empty());
		CHECK(NormalizeArchetype("NotAFace").empty());
		CHECK(NormalizeArchetype("").empty());

		using Store = ChannelStore<int, int*, std::string*, std::string>;
		struct MockBackend
		{
			std::map<int, int*>         actors;
			std::map<int*, std::string> controllers;
			std::map<int*, std::string> vanillaRefresh;
			std::string                 rejectTarget;
			int                         applyWrites = 0;
			int                         restoreWrites = 0;
			int                         missingBaselines = 0;
			std::int32_t                lastRestoredScene = -1;

			static const std::string& ReadActive(const std::string* c) { return *c; }
			const std::string& (*readActive)(const std::string*) = &ReadActive;

			std::string* controllerFor(int* a)
			{
				const auto it = controllers.find(a);
				return it == controllers.end() ? nullptr : &it->second;
			}
			int* lookupActor(int id)
			{
				const auto it = actors.find(id);
				return it == actors.end() ? nullptr : it->second;
			}
			void refreshBaseline(int* a)
			{
				if (const auto it = vanillaRefresh.find(a); it != vanillaRefresh.end()) {
					controllers[a] = it->second;
				}
			}
			void onMissingBaseline(int) { ++missingBaselines; }
			void onResolvedBaseline(int, const std::string&) {}
			bool apply(int*, std::string* c, const std::string& target)
			{
				if (target == rejectTarget) return false;
				*c = target;
				++applyWrites;
				return true;
			}
			void restore(int id, const Store::ActorTrack& track)
			{
				lastRestoredScene = track.lastScene;
				auto* actor = lookupActor(id);
				auto* c = actor == track.identity ? controllerFor(actor) : nullptr;
				if (Owns(track, c, readActive)) {
					*c = track.previous;
					++restoreWrites;
				}
			}
		};

		int a1 = 1, a2 = 2;
		MockBackend b;
		b.actors = { { 1, &a1 }, { 2, &a2 } };
		b.controllers = { { &a1, "Neutral" }, { &a2, "" } };
		b.vanillaRefresh = { { &a2, "VanillaBase" } };

		Store store;

		// 1. Standalone channel lifecycle + uninitialized baseline refresh + clear/close.
		const auto ch1 = store.CreateChannel(0, 0);
		CHECK(ch1 != 0 && store.LiveChannelCount() == 1);
		CHECK(store.SetChannelArchetype(ch1, 1, &a1, "Positive", b));
		CHECK(b.controllers[&a1] == "Positive" && b.applyWrites == 1);
		CHECK(store.SetChannelArchetype(ch1, 2, &a2, "Happy", b));
		CHECK(b.controllers[&a2] == "Happy" && b.applyWrites == 2);
		// Empty desired clears just actor 1.
		CHECK(store.SetChannelArchetype(ch1, 1, &a1, "", b));
		CHECK(b.controllers[&a1] == "Neutral" && b.controllers[&a2] == "Happy" && b.restoreWrites == 1);
		// ClearChannel(ch, nullopt) clears all remaining actors without closing handle.
		CHECK(store.ClearChannel(ch1, std::nullopt, b));
		CHECK(b.controllers[&a2] == "VanillaBase" && b.restoreWrites == 2 && store.TrackedActorCount() == 0);
		CHECK(store.SetChannelArchetype(ch1, 1, &a1, "Positive", b));
		CHECK(store.CloseChannel(ch1, b) && !store.CloseChannel(ch1, b));
		CHECK(b.controllers[&a1] == "Neutral" && store.LiveChannelCount() == 0);
		CHECK(!store.SetChannelArchetype(ch1, 1, &a1, "Positive", b));

		// 2. Authored cue wins over programmatic channel and falls back cleanly on node exit.
		const auto chProg = store.CreateChannel(0, 5);
		CHECK(store.SetChannelArchetype(chProg, 1, &a1, "Positive", b));
		CHECK(b.controllers[&a1] == "Positive");
		std::string authoredPrev;
		CHECK(store.ApplyAuthored(10, "node.a", 1, &a1, "AuthoredHappy", b, &authoredPrev));
		CHECK(authoredPrev == "Neutral" && b.controllers[&a1] == "AuthoredHappy");
		const int writesBeforeSuppressed = b.applyWrites;
		CHECK(store.SetChannelArchetype(chProg, 1, &a1, "Excited", b));
		CHECK(b.controllers[&a1] == "AuthoredHappy" && b.applyWrites == writesBeforeSuppressed);
		store.OnNodeExit(10, "node.a", b);
		CHECK(b.controllers[&a1] == "Excited"); // seamless handback to live programmatic channel
		CHECK(store.CloseChannel(chProg, b));
		CHECK(b.controllers[&a1] == "Neutral" && b.lastRestoredScene == 0 && store.TrackedActorCount() == 0);

		// 3. Multi-channel priority & channel-ID tiebreak arbitration.
		const auto low = store.CreateChannel(0, 0);
		const auto highA = store.CreateChannel(0, 10);
		const auto highB = store.CreateChannel(0, 10);
		CHECK(store.SetChannelArchetype(low, 1, &a1, "Gentle", b));
		CHECK(b.controllers[&a1] == "Gentle");
		CHECK(store.SetChannelArchetype(highA, 1, &a1, "Excited", b));
		CHECK(b.controllers[&a1] == "Excited");
		CHECK(store.SetChannelArchetype(low, 1, &a1, "Tender", b));
		CHECK(b.controllers[&a1] == "Excited"); // lower priority suppressed
		CHECK(store.SetChannelArchetype(highB, 1, &a1, "Climax", b));
		CHECK(b.controllers[&a1] == "Climax"); // higher channel ID wins tie
		CHECK(store.ClearChannel(highB, 1, b) && b.controllers[&a1] == "Excited");
		CHECK(store.CloseChannel(highA, b) && b.controllers[&a1] == "Tender");
		CHECK(store.CloseChannel(low, b) && b.controllers[&a1] == "Neutral");
		CHECK(store.CloseChannel(highB, b));

		// 4. Scene-bound channel rejects dead/ending scenes and auto-closes live ones on OnSceneEnd in one restore.
		CHECK(store.CreateChannel(99, 0, [](std::int32_t) { return false; }) == 0);
		CHECK(store.LiveChannelCount() == 0);
		const auto sceneCh = store.CreateChannel(77, 0, [](std::int32_t s) { return s == 77; });
		const auto standaloneCh = store.CreateChannel(0, 0);
		CHECK(store.SetChannelArchetype(sceneCh, 1, &a1, "Positive", b));
		CHECK(store.ApplyAuthored(77, "node.s", 1, &a1, "AuthoredPeak", b));
		CHECK(store.SetChannelArchetype(standaloneCh, 2, &a2, "Calm", b));
		const int restoresBeforeEnd = b.restoreWrites;
		store.OnSceneEnd(77, b);
		CHECK(b.controllers[&a1] == "Neutral" && b.restoreWrites == restoresBeforeEnd + 1 && b.lastRestoredScene == 77);
		CHECK(!store.CloseChannel(sceneCh, b)); // already retired by scene end
		CHECK(b.controllers[&a2] == "Calm" && store.LiveChannelCount() == 1);

		// 5. External owner superseding yields without restoring over external state.
		b.controllers[&a2] = "ExternalDialogue";
		CHECK(!store.SetChannelArchetype(standaloneCh, 2, &a2, "Happy", b));
		CHECK(b.controllers[&a2] == "ExternalDialogue");
		CHECK(store.CloseChannel(standaloneCh, b));
		CHECK(b.controllers[&a2] == "ExternalDialogue" && store.TrackedActorCount() == 0);
		// Fresh channel after prior release captures new baseline cleanly.
		const auto afterYield = store.CreateChannel(0, 0);
		CHECK(store.SetChannelArchetype(afterYield, 2, &a2, "Positive", b) && b.controllers[&a2] == "Positive");

		// 6. Refused apply rolls back fresh track cleanly; ReleaseBeforeLoad restores outside lock; WorldReset revokes handles.
		b.rejectTarget = "Rejected";
		CHECK(!store.SetChannelArchetype(afterYield, 1, &a1, "Rejected", b));
		CHECK(b.controllers[&a1] == "Neutral" && store.TrackedActorCount() == 1);
		b.rejectTarget.clear();
		store.ReleaseBeforeLoad([&](int id, const Store::ActorTrack& track) {
			CHECK(store.TrackedActorCount() == 0);
			b.restore(id, track);
		});
		CHECK(b.controllers[&a2] == "ExternalDialogue" && store.LiveChannelCount() == 1);
		// Refused load left channel handle intact; WorldReset permanently revokes it and never recycles IDs.
		CHECK(store.SetChannelArchetype(afterYield, 1, &a1, "Positive", b) && b.controllers[&a1] == "Positive");
		store.WorldReset();
		CHECK(store.LiveChannelCount() == 0 && store.TrackedActorCount() == 0);
		CHECK(b.controllers[&a1] == "Positive"); // WorldReset never touches discarded actors
		CHECK(!store.SetChannelArchetype(afterYield, 1, &a1, "Happy", b));
		const auto postReset = store.CreateChannel(0, 0);
		CHECK(postReset > afterYield);
	}

	void TestFilterMaskAndUnregister()
	{
		using namespace OSF::API;
		NativeSceneEventRegistry registry;
		Recorder recorder;
		CHECK(registry.Register(nullptr, nullptr, 0, SceneEventType::kAll) == 0);

		const auto token = registry.Register(
			&Record, &recorder, 42, SceneEventType::kCue);
		if (!CHECK(token != 0)) return;

		OSFSceneEvent event;
		event.sceneHandle = 41;
		event.eventType = SceneEventType::kCue;
		event.cue = "wrong-scene";
		CHECK(registry.Dispatch(event) == 0);
		CHECK(recorder.calls.empty());

		event.sceneHandle = 42;
		event.eventType = SceneEventType::kAction;
		event.cue = "wrong-mask";
		CHECK(registry.Dispatch(event) == 0);
		CHECK(recorder.calls.empty());

		event.eventType = SceneEventType::kCue;
		event.cue = "suitprotocol.stow.suspend";
		CHECK(registry.Dispatch(event) == 0);
		CHECK(recorder.calls ==
		      std::vector<std::string>{ "suitprotocol.stow.suspend" });

		CHECK(registry.Unregister(token));
		CHECK(!registry.Unregister(token));
		CHECK(registry.Dispatch(event) == 0);
		CHECK(recorder.calls.size() == 1);
	}

	void TestSelfUnregisterAndGeneration()
	{
		using namespace OSF::API;
		NativeSceneEventRegistry registry;
		SelfRemoving self{ .registry = &registry };
		self.token = registry.Register(
			&RemoveSelf, &self, 0, SceneEventType::kCue);
		CHECK(self.token != 0);

		OSFSceneEvent event;
		event.eventType = SceneEventType::kCue;
		CHECK(registry.Dispatch(event) == 0);
		CHECK(self.calls == 1);
		CHECK(registry.Dispatch(event) == 0);
		CHECK(self.calls == 1);

		int replacementCalls = 0;
		const auto replacement = registry.Register(
			&Increment, &replacementCalls, 0, SceneEventType::kCue);
		CHECK(replacement != 0);
		CHECK(replacement != self.token);
		CHECK(!registry.Unregister(self.token));
		CHECK(registry.Dispatch(event) == 0);
		CHECK(replacementCalls == 1);
	}

	void TestZeroMaskAndExceptionIsolation()
	{
		using namespace OSF::API;
		NativeSceneEventRegistry registry;
		int calls = 0;
		CHECK(registry.Register(&Throw, nullptr, 0, 0) != 0);
		CHECK(registry.Register(&Increment, &calls, 0, 0) != 0);

		OSFSceneEvent event;
		event.eventType = SceneEventType::kSceneEnd;
		CHECK(registry.Dispatch(event) == 1);
		CHECK(calls == 1);
	}

	void TestConcurrentUnregisterWaitsForCallback()
	{
		using namespace OSF::API;
		using namespace std::chrono_literals;

		NativeSceneEventRegistry registry;
		BlockingCallback state;
		const auto token = registry.Register(
			&Block, &state, 0, SceneEventType::kCue);
		if (!CHECK(token != 0)) return;

		OSFSceneEvent event;
		event.eventType = SceneEventType::kCue;
		std::size_t dispatchFailures = 1;
		std::thread dispatchThread([&] {
			dispatchFailures = registry.Dispatch(event);
		});

		bool entered = false;
		{
			std::unique_lock lock{ state.lock };
			entered = state.cv.wait_for(lock, 2s, [&] { return state.entered; });
		}
		if (!CHECK(entered)) {
			{
				std::lock_guard lock{ state.lock };
				state.release = true;
			}
			state.cv.notify_all();
			dispatchThread.join();
			return;
		}

		std::promise<void> unregisterStarted;
		auto started = unregisterStarted.get_future();
		auto unregister = std::async(std::launch::async, [&] {
			unregisterStarted.set_value();
			return registry.Unregister(token);
		});
		if (!CHECK(started.wait_for(2s) == std::future_status::ready)) {
			{
				std::lock_guard lock{ state.lock };
				state.release = true;
			}
			state.cv.notify_all();
			dispatchThread.join();
			unregister.wait();
			return;
		}
		CHECK(unregister.wait_for(50ms) == std::future_status::timeout);

		{
			std::lock_guard lock{ state.lock };
			state.release = true;
		}
		state.cv.notify_all();
		dispatchThread.join();
		CHECK(dispatchFailures == 0);
		CHECK(unregister.get());
		CHECK(registry.Dispatch(event) == 0);
	}

	void TestSelfUnregisterWaitsForConcurrentPeer()
	{
		using namespace OSF::API;
		using namespace std::chrono_literals;

		NativeSceneEventRegistry registry;
		SelfRemovingWithPeer state{ .registry = &registry };
		state.token = registry.Register(
			&RemoveSelfWhilePeerRuns, &state, 0, SceneEventType::kCue);
		if (!CHECK(state.token != 0)) return;

		OSFSceneEvent event;
		event.eventType = SceneEventType::kCue;
		std::size_t firstFailures = 1;
		std::size_t secondFailures = 1;
		std::thread first([&] { firstFailures = registry.Dispatch(event); });
		bool firstEntered = false;
		{
			std::unique_lock lock{ state.lock };
			firstEntered = state.cv.wait_for(lock, 2s, [&] { return state.entered == 1; });
		}
		if (!CHECK(firstEntered)) {
			{
				std::lock_guard lock{ state.lock };
				state.abort = true;
			}
			state.cv.notify_all();
			first.join();
			return;
		}
		std::thread second([&] { secondFailures = registry.Dispatch(event); });

		bool unregisterStarted = false;
		{
			std::unique_lock lock{ state.lock };
			unregisterStarted = state.cv.wait_for(lock, 2s, [&] { return state.unregisterStarted; });
			if (unregisterStarted) {
				CHECK(!state.cv.wait_for(lock, 50ms, [&] { return state.unregisterReturned; }));
				state.releasePeer = true;
			} else {
				state.abort = true;
			}
		}
		state.cv.notify_all();
		first.join();
		second.join();
		if (!CHECK(unregisterStarted)) return;
		CHECK(firstFailures == 0);
		CHECK(secondFailures == 0);
		CHECK(state.unregisterReturned);
		CHECK(state.unregisterResult);
		CHECK(registry.Dispatch(event) == 0);
	}
}

int main()
{
	{
		using namespace OSF::API;
		NativeSceneEventRegistry registry;
		std::vector<std::string> received;
		const auto token = registry.Register([](const OSFSceneEvent* e, void* context) {
			static_cast<std::vector<std::string>*>(context)->push_back(std::format("{}:{}:{}:{}:{}",
				e->eventType, e->node, e->edge, e->anchor, e->cause));
		}, &received, 42, SceneEventType::kSceneEnd | SceneEventType::kNodeTransition | SceneEventType::kCoverBlack);
		CHECK(token != 0);
		OSF::Scene::SceneEvent event;
		event.detectedNs = 123456789;
		CHECK(NativeEventPayload(event).detectedNs == event.detectedNs);
		event.scene = 42; event.node = "old/entry"; event.event = OSF::Scene::Event::kSceneEnd;
		for (int cause : { 0, 1, 2 }) {
			event.cause = cause;
			CHECK(registry.Dispatch(NativeEventPayload(event)) == 0);
		}
		event.event = OSF::Scene::Event::kNodeTransition; event.node = "new/entry"; event.edge = "old/entry"; event.cause = -1;
		CHECK(registry.Dispatch(NativeEventPayload(event)) == 0);
		event.event = OSF::Scene::Event::kCoverBlack; event.node = "new/entry"; event.edge = "old/entry"; event.trackPosition = "black"; event.cause = -1;
		CHECK(registry.Dispatch(NativeEventPayload(event)) == 0);
		CHECK(received == std::vector<std::string>({
			"16:old/entry:::0", "16:old/entry:::1", "16:old/entry:::2",
			"64:new/entry:old/entry::-1", "128:new/entry:old/entry:black:-1"
		}));
	}
	TestLoadBeginFaceRelease();
	TestFacePerformanceChannels();
	TestFilterMaskAndUnregister();
	TestSelfUnregisterAndGeneration();
	TestZeroMaskAndExceptionIsolation();
	TestConcurrentUnregisterWaitsForCallback();
	TestSelfUnregisterWaitsForConcurrentPeer();
	return Finish("Native scene-event");
}
