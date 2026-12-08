#include "Check.h"

#include "Animation/FrameClock.h"
#include "Animation/StallWatchdogSchedule.h"
#include "Util/ClipPath.h"
#include "Util/DiagnosticText.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/RegistryFiles.h"
#include "Input/SceneKeymap.h"
#include "Input/PlaybackSpeedStep.h"
#include "Packs/ReloadRequests.h"
#include "Papyrus/ReloadTickets.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>

using OSF::Test::Check;
using OSF::Test::Finish;

int main()
{
	{
		using Requests = OSF::Content::ReloadRequests;
		Requests requests;
		std::vector<Requests::Handle> started;
		const auto start = [&](Requests::Handle job) { started.push_back(std::move(job)); };
		std::vector<int> results;
		const auto receive = [&](int count) { results.push_back(count); };
		Check(requests.Admit(receive, start) && requests.Admit(receive, start) && started.size() == 1,
			"concurrent reload callers share one worker job and remain pending");
		requests.Supersede();
		Check(!requests.Current(started[0]) && requests.Admit(receive, start) && started.size() == 2,
			"world reset or synchronous legacy reload supersedes every uncommitted frame step");
		requests.Finish(started[0], 100);
		Check(results == std::vector<int>{-1, -1} && requests.Current(started[1]),
			"stale completion cancels both old clients without clearing the replacement job");
		Check(requests.Admit([&](int) { throw std::runtime_error("test consumer"); }, start) &&
			requests.Admit(receive, start) && started.size() == 2, "late callers join the replacement");
		requests.Published(started[1]);
		Check(requests.Admit(receive, start) && started.size() == 3,
			"a subscriber requesting reload after publication starts a fresh job before old cleanup completes");
		requests.Finish(started[1], 17);
		requests.Finish(started[1], 99);
		Check(results == std::vector<int>{-1, -1, 17, 17}, "every waiter receives the exact published count once despite consumer failure");
		requests.Finish(started[2], 18);
		Check(results.back() == 18, "the notification subscriber receives the next publication's count");
		Check(!requests.Admit({}, start), "empty completion is refused without callback ownership");
	}
	{
		using Tickets = OSF::Papyrus::ReloadTickets;
		Tickets first("first-process"), restarted("second-process");
		const auto old = first.Open(1);
		Check(first.Poll(1, old) == Tickets::pending, "Papyrus saves the ticket while its reload is in progress");
		const auto other = restarted.Open(1);
		Check(restarted.Poll(1, old) == Tickets::missing && restarted.Poll(1, other) == Tickets::pending,
			"a saved ticket cannot consume a different request after a full game restart");
		const auto fresh = first.Open(2);
		first.Finish(1, old, 90);
		Check(first.Poll(2, old) == Tickets::missing && first.Poll(2, fresh) == Tickets::pending,
			"world replacement discards old tickets and ignores late callbacks");
		first.Finish(2, fresh, 0);
		Check(first.Poll(2, fresh) == 0 && first.Poll(2, fresh) == Tickets::missing,
			"a valid empty registry is distinct from pending, failure and cancellation");
		const auto failed = first.Open(2);
		first.Finish(2, failed, -1);
		Check(first.Poll(2, failed) == -1, "failed reload reaches the original caller");
	}
	{
		using namespace OSF::Input;
		Grant old{ .handle = 42, .capabilities = kAllCapabilities, .revision = 1 };
		auto current = old;
		Check(GrantAllows(old, current, Verb::kEnd), "current grant accepts End");
		current.revision++;
		Check(!GrantAllows(old, current, Verb::kEnd), "handoff drops queued commands from the old grant");
		current.locked = true;
		Check(!GrantAllows(current, current, Verb::kEnd), "locked replacement cannot End");
		Check(GrantAllows(current, current, Verb::kAdvance), "lock keeps allowed navigation");
		current.capabilities &= ~CapabilityBit("align");
		Check(!GrantAllows(current, current, Verb::kAlignSave), "revoked capability remains inert");
		Check(!GrantAllows(old, {}, Verb::kAdvance), "disabled controls revoke queued Advance");
		Check(!GrantAllows({}, {}, Verb::kAdvance), "empty grants never authorize commands");
		SceneKeymap keys;
		Check(keys.Lookup(0x20) == Verb::kAdvance && keys.Lookup(0x6B) == Verb::kSpeedUp,
			"scene controls retain existing defaults");
		Check(keys.Lookup(0x65) == Verb::kAlignSelect && RequiredCapability(keys.Lookup(0x69)) == CapabilityBit("align"),
			"alignment keys require the revocable align capability");
		for (std::size_t i = 0; i < kSceneKeys.size(); ++i) {
			const auto& key = kSceneKeys[i];
			Check(keys.Lookup(key.key) == key.verb && CanUse(old, key.verb), "every binding has a distinct default and a live grant");
			auto revoked = old;
			revoked.capabilities &= ~RequiredCapability(key.verb);
			Check(!CanUse(revoked, key.verb) && !GrantAllows(old, revoked, key.verb), "revoking a capability disables every associated binding");
		}
		Check(keys.Lookup(0xBB) == Verb::kSpeedUp && keys.Lookup(0xBD) == Verb::kSpeedDown &&
			keys.Lookup(0x04) == Verb::kFreecam, "alternate speed and middle mouse keep their defaults");
		keys.Set(0, 0x41);
		Check(keys.Lookup(0x20) == Verb::kNone && keys.Lookup(0x41) == Verb::kAdvance, "rebind replaces original key");
		keys.Set(0, 0xFF);
		Check(keys.Lookup(0x41) == Verb::kNone && keys.Lookup(0xFF) == Verb::kNone, "unbound is inert");
	}
	{
		OSF::Input::PlaybackSpeedStep step;
		Check(step.Increase(1.0f) == 1.25f && step.Decrease(1.0f) == 0.75f, "default playback hotkey step");
		Check(step.Set("0.05") && step.Increase(1.0f) == 1.05f && step.Decrease(1.0f) == 0.95f,
			"fine speed step applies to both hotkeys");
		Check(step.Increase(0.0f) == 0.1f && step.Decrease(0.12f) == 0.1f && step.Increase(4.98f) == 5.0f,
			"fine speed adjustments respect the hotkey limits, including from pause");
		Check(step.Set("0.10") && step.Increase(1.0f) == 1.10f && step.Decrease(1.0f) == 0.90f,
			"changing the option takes effect on the next adjustment");
		Check(!step.Set("invalid") && step.Increase(1.0f) == 1.10f, "unknown option preserves the current step");
		Check(step.Set("0.25") && step.Increase(1.0f) == 1.25f && step.Decrease(6.0f) == 5.75f,
			"restoring the default keeps gradual slowdown from an authored speed above the hotkey range");
	}
	OSF::Animation::FrameClock clock;
	int ownerToken = 0;
	int survivorToken = 0;

	Check(clock.ShouldAdvance(&ownerToken, 1000), "first reporter becomes owner");
	Check(!clock.ShouldAdvance(&survivorToken, 1100), "owner is retained inside stale window");
	Check(clock.ShouldAdvance(&survivorToken, 1300), "live reporter replaces stale owner");
	Check(clock.owner == &survivorToken, "replacement owner is recorded");

	clock.time = 42.0f;
	clock.Reset();
	Check(clock.owner == nullptr, "reset clears owner");
	Check(clock.time == 0.0f, "reset clears time");
	Check(clock.lastAdvanceMs == 0, "reset clears owner heartbeat");

	OSF::Animation::StallWatchdogSchedule watchdog;
	Check(!watchdog.ShouldScan(1000), "watchdog first beat arms resume grace");
	for (std::int64_t now = 1200; now < 3000; now += 200) {
		Check(!watchdog.ShouldScan(now), "watchdog does not scan inside resume grace");
	}
	Check(!watchdog.ShouldScan(2999), "watchdog does not scan inside resume grace");
	Check(watchdog.ShouldScan(3000), "watchdog scans when resume grace expires");
	Check(!watchdog.ShouldScan(3100), "watchdog scan interval throttles frame beats");
	Check(watchdog.ShouldScan(3250), "watchdog scans again after its interval");
	watchdog.Pause();
	Check(!watchdog.ShouldScan(10000), "watchdog pause forces fresh resume grace");
	for (std::int64_t now = 10200; now < 12000; now += 200) {
		Check(!watchdog.ShouldScan(now), "watchdog keeps pause grace armed across frame beats");
	}
	Check(watchdog.ShouldScan(12000), "watchdog resumes scanning after pause grace");
	Check(!watchdog.ShouldScan(12600), "watchdog treats a long frame gap as another resume");

	{
		auto [path, animation] = OSF::Util::SplitRuntimeClipSpec("Data/OSF/test.glb:idle");
		Check(path == "Data/OSF/test.glb", "glTF selector keeps the path");
		Check(animation == "idle", "glTF selector extracts the animation id");
	}
	{
		auto [path, animation] = OSF::Util::SplitRuntimeClipSpec("C:\\clips\\test.af");
		Check(path == "C:\\clips\\test.af", "non-glTF colon remains part of the path");
		Check(animation.empty(), "non-glTF path has no selector");
	}

	{
		const auto data = (std::filesystem::current_path() / "Data").lexically_normal();
		const auto rel = OSF::Util::DataRelativePath(data / "..extras" / "clip.af");
		Check(rel && *rel == OSF::Util::NormalizeResourcePath("..extras/clip.af"),
			"Data child beginning with two dots is not traversal");
	}
	{
		const auto data = (std::filesystem::current_path() / "Data").lexically_normal();
		std::string differentlyCased = data.string();
		std::transform(differentlyCased.begin(), differentlyCased.end(), differentlyCased.begin(),
			[](unsigned char a_ch) { return static_cast<char>(std::tolower(a_ch)); });
		const auto rel = OSF::Util::DataRelativePath(
			std::filesystem::path{ differentlyCased } / "OSF" / "clip.af");
		Check(rel && *rel == OSF::Util::NormalizeResourcePath("OSF/clip.af"),
			"Data containment follows Windows case-insensitivity");
	}
	{
		const auto outside = std::filesystem::current_path() / "Elsewhere" / "clip.af";
		Check(!OSF::Util::DataRelativePath(outside), "path outside Data is not archive-relative");
	}
	{
		namespace fs = std::filesystem;
		using OSF::Util::ClipCandidate;
		const auto data = fs::current_path() / "Data";
		const auto inside = data / "OSF/../folder/pose.af";
		const auto outside = fs::current_path() / "Elsewhere/pose.af";
		const fs::path unc{R"(\\server\share\pose.af)"};
		struct Case { fs::path spec; std::string display; std::vector<ClipCandidate> expected; };
		const std::vector<Case> cases{
			{"Data/folder/pose.af", "folder\\pose.af", {
				{"folder\\pose.af", data / "folder\\pose.af", true},
				{"NAF\\folder\\pose.af", data / "NAF" / "folder\\pose.af", true},
				{"OSF\\Animations\\pose.af", data / "OSF/Animations/pose.af", true}}},
			{"nAf:folder/pose.glb", "NAF\\folder\\pose.glb", {
				{"NAF\\folder\\pose.glb", data / "NAF\\folder\\pose.glb", true}}},
			{inside, inside.string(), {{"folder\\pose.af", data / "folder\\pose.af", true}}},
			{outside, outside.string(), {{"", outside, false}}},
			{unc, unc.string(), {{"", unc, false}}},
			{"C:relative.af", "C:relative.af", {
				{"C:relative.af", data / "C:relative.af", true},
				{"NAF\\C:relative.af", data / "NAF" / "C:relative.af", true},
				{"OSF\\Animations\\relative.af", data / "OSF/Animations/relative.af", true}}},
			{"", "", {{"", data / "", true}, {"NAF\\", data / "NAF" / "", true},
				{"OSF\\Animations\\", data / "OSF/Animations" / "", true}}}
		};
		for (const auto& test : cases) {
			const auto resolved = OSF::Util::ResolveClipSpec(test.spec);
			Check(resolved.display == test.display && resolved.candidates.size() == test.expected.size(),
				"materialized clip resolution retains display spelling and candidate count");
			for (std::size_t i = 0; i < std::min(resolved.candidates.size(), test.expected.size()); ++i) {
				const auto& got = resolved.candidates[i]; const auto& expected = test.expected[i];
				Check(got.resource == expected.resource && got.resourcePath == expected.resourcePath &&
					got.filePath == expected.filePath, "playback retains exact resource and filesystem candidates");
			}
			for (std::size_t hit = 0; hit <= test.expected.size(); ++hit) {
				std::size_t calls = 0;
				const auto matched = OSF::Util::ProbeClipSpec(test.spec,
					[&](std::string_view resource) {
						Check(calls < test.expected.size() && test.expected[calls].resource &&
							test.expected[calls].resourcePath == resource, "lazy resource probe preserves candidate order");
						return calls++ == hit;
					},
					[&](const fs::path& file) {
						Check(calls < test.expected.size() && !test.expected[calls].resource &&
							test.expected[calls].filePath == file, "external file probe receives the original absolute path");
						return calls++ == hit;
					});
				Check(matched == (hit < test.expected.size()) && calls == std::min(hit + 1, test.expected.size()),
					"lazy probing stops exactly at success and visits every fallback on a miss");
			}
		}
	}
	{
		const std::filesystem::path root{ R"(C:\Game\Data\OSF)" };
		const auto label = OSF::Util::RegistryPathLabel(root, root / "Packs" / "test.osf.json");
		Check(label == "Packs/test.osf.json", "registry labels are root-relative");
	}
	{
		namespace fs = std::filesystem;
		const auto root = fs::temp_directory_path() / ("osf-registry-reader-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		if (Check(fs::create_directory(root), "created private registry input directory")) {
			const auto a = root / L"\u00c9.osf.json";
			const auto b = root / L"a.osf.json";
			const std::string binary("x\0y", 3);
			std::ofstream(a, std::ios::binary).write(binary.data(), binary.size());
			std::ofstream(b, std::ios::binary).close();

			const auto discovered = OSF::Util::DiscoverRegistryFiles(root, ".osf.json", 3);
			Check(discovered.files.size() == 2 && discovered.files[0].path == b &&
				discovered.files[0].bytes == 0 && discovered.files[1].path == a &&
				discovered.files[1].bytes == 3, "discovery keeps sorted paths and their own byte counts");
			std::uint64_t bytes = 0;
			Check(OSF::Util::ReadRegistryFile(a, 3, bytes) == binary && bytes == 3,
				"bounded read retains exact bytes from a Unicode path at the limit");
			Check(OSF::Util::ReadRegistryFile(b, 0, bytes) == "" && bytes == 0,
				"zero-byte registry input reaches the parser as empty");

			std::ofstream(a, std::ios::app | std::ios::binary).put('z');
			bool rejected = false;
			try { OSF::Util::ReadRegistryFile(a, 3, bytes); }
			catch (const std::runtime_error&) { rejected = true; }
			Check(rejected && bytes == 4, "opened-file bound rejects growth since discovery");
			std::ofstream(a, std::ios::binary) << "new";
			Check(OSF::Util::ReadRegistryFile(a, 3, bytes) == "new", "reload reads edited content at the same path");
			fs::remove(a);
			rejected = false;
			try { OSF::Util::ReadRegistryFile(a, 3, bytes); }
			catch (const std::runtime_error&) { rejected = true; }
			Check(rejected, "a removed registry file reports an error and releases its handle");
			fs::remove(b);

			const auto packs = root / "Data/OSF";
			fs::create_directories(packs);
			for (int i = 5; i >= 0; --i) std::ofstream(packs / (std::to_string(i) + ".osf.json")) << i;
			const auto previous = fs::current_path();
			const auto caller = std::this_thread::get_id();
			std::vector<std::string> published;
			fs::current_path(root);
			auto visit = OSF::Util::ForEachRegistryJson(".osf.json",
				[caller](std::string_view text) {
					if (text == "1") throw std::runtime_error("bad input");
					if (text == "555") Check(std::this_thread::get_id() == caller,
						"a grown file is parsed serially");
					return std::string(text);
				},
				[&](const auto& source, const std::string& text) {
					Check(std::this_thread::get_id() == caller && source.bytes == text.size(),
						"ordered registry publication runs on its caller with the opened byte count");
					published.push_back(text);
					// Discovery is complete. Neither later-batch file has been submitted.
					if (text == "0") {
						std::ofstream(packs / "4.osf.json") << "4444";
						std::ofstream(packs / "5.osf.json") << "555";
					}
				},
				[&](OSF::Util::RegistryJsonProblemKind kind, const OSF::Util::RegistryJsonSource* source,
					const std::string& why) {
					Check(std::this_thread::get_id() == caller && kind == OSF::Util::RegistryJsonProblemKind::kFile &&
						source && ((source->file.filename() == "1.osf.json" && why == "bad input") ||
							(source->file.filename() == "4.osf.json" && source->bytes == 4 &&
							 why.find("size limit") != std::string::npos)),
						"worker failures reach the caller with original file attribution and error");
					published.emplace_back("error");
				}, 3);
			fs::current_path(previous);
			Check(visit.discovered == 6 && published == std::vector<std::string>{ "0", "error", "2", "3", "error", "555" },
				"cross-batch merge preserves discovery order and continues after a parse failure");
			for (int i = 0; i < 6; ++i) fs::remove(packs / (std::to_string(i) + ".osf.json"));
			fs::remove(packs);
			fs::remove(root / "Data");
			fs::remove(root);
		}
	}
	{
		const auto safe = OSF::Util::SanitizeDiagnosticPaths(
			R"(cannot inspect 'C:\Users\Player\Game\Data\OSF\bad.osf.json': denied)");
		Check(safe.find("C:\\Users") == std::string::npos, "health context removes absolute paths");
		Check(safe.find("'bad.osf.json'") != std::string::npos, "health context keeps the filename");
	}


	{
		namespace Queue = OSF::Util::NativeMainThreadQueue;
		std::vector<int> events;
		Queue::PostBatch({
			[&] {
				Check(Queue::IsDraining(), "callback observes the verified drain boundary");
				events.push_back(1);  // final timed mark
				// A producer can publish during a callback without waiting on the drain's lock.
				std::thread producer([&] { Queue::Post([&] { events.push_back(3); }); });
				producer.join();
				Queue::Post([&] { events.push_back(4); });
				Queue::Drain();
				Check(events == std::vector<int>{ 1 } && Queue::IsDraining(), "recursive drain cannot run future work");
			},
			[&] { events.push_back(2); }  // auto-end follows final marks
		});
		Check(events.empty() && !Queue::IsDraining(), "frame commands never execute on the posting thread");
		Queue::Drain();
		Check(events == std::vector<int>{ 1, 2 }, "drain completes its captured batch before callback-enqueued work");
		Queue::Drain();
		Check(events == std::vector<int>{ 1, 2, 3, 4 }, "worker and nested posts wait for the next frame in FIFO order");
		Queue::Drain();
		Check(events.size() == 4 && !Queue::IsDraining(), "commands execute once and drain context ends");
	}
	{
		namespace Queue = OSF::Util::NativeMainThreadQueue;
		constexpr int producerCount = 4;
		constexpr int commandsPerProducer = 64;
		std::array<int, producerCount> next{};
		bool ordered = true;
		bool onOwnerThread = true;
		const auto owner = std::this_thread::get_id();
		std::vector<std::thread> producers;
		for (int producer = 0; producer < producerCount; ++producer) {
			producers.emplace_back([&, producer] {
				for (int command = 0; command < commandsPerProducer; ++command) {
					Queue::Post([&, producer, command] {
						onOwnerThread &= std::this_thread::get_id() == owner;
						ordered &= next[producer]++ == command;
					});
				}
			});
		}
		for (auto& producer : producers) producer.join();
		Queue::Drain();
		Check(onOwnerThread && ordered, "concurrent producers retain their order and execute on the drain owner");
		Check(std::ranges::all_of(next, [](int count) { return count == commandsPerProducer; }),
			"concurrent posts are neither lost nor duplicated");
	}

	{
		namespace Queue = OSF::Util::NativeMainThreadQueue;
		static int reported = 0;
		Queue::SetFailureHandler([](const char*) noexcept { ++reported; });
		std::vector<int> events;
		Queue::PostBatch({
			[&] { events.push_back(1); },
			[] { throw std::runtime_error("task"); },
			[] { throw 7; },
			[&] { events.push_back(2); }
		});
		Queue::Drain();
		Check(events == std::vector<int>{ 1, 2 } && reported == 2 && !Queue::IsDraining(),
			"a throwing task is reported and the rest of its batch still runs");
		Queue::SetFailureHandler(nullptr);
	}

	{
		// The after-batch step runs once per drain, after the batch and still inside the drain;
		// what it posts waits for the next frame.
		namespace Queue = OSF::Util::NativeMainThreadQueue;
		static std::vector<int> events;
		static bool             inside = false;
		events.clear();
		Queue::Post([] { events.push_back(1); });
		Queue::Drain([] {
			inside = Queue::IsDraining();
			events.push_back(2);
			Queue::Post([] { events.push_back(3); });
		});
		Check(events == std::vector<int>{ 1, 2 } && inside && !Queue::IsDraining(),
			"the after-batch step follows the batch inside the drain");
		Queue::Drain();
		Check(events == std::vector<int>{ 1, 2, 3 }, "work the step posts runs next frame");
	}

	return Finish("Core runtime");
}
