#include "Check.h"
#include "Registry/LegacyContent14.h"

#include "Registry/ContentRegistry.h"
#include "Registry/ContentRegistryClips.h"
#include "Registry/ContentTracks.h"
#include "Scene/SceneNavigation.h"

#include "Animation/Scene.h"
#include "Animation/PlaybackAdmission.h"
#include "Util/Math.h"
#include "Util/ClipPath.h"
#include "Util/FormRef.h"
#include "Scene/SceneFoundation.h"

#include <iostream>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <vector>
#include <spdlog/spdlog.h>

using OSF::Test::Check;
using OSF::Test::Finish;

void CheckCatalogBuilder();
void CheckContentProviders();
void CheckLoopGlobals();

namespace
{
	std::function<bool(std::string_view)> resourceProbe;
}

// Default to installed for the authored fixtures; availability tests supply a mounted-resource model.
namespace OSF::Animation
{
	bool ResourceExists(std::string_view a_path)
	{
		return resourceProbe ? resourceProbe(a_path) : true;
	}
}

namespace
{
	struct TempDir
	{
		std::filesystem::path previous = std::filesystem::current_path();
		std::filesystem::path root;

		explicit TempDir(std::string_view a_name) :
			root(previous.parent_path().parent_path() / "build" / a_name)
		{
			std::error_code ec;
			std::filesystem::remove_all(root, ec);
			std::filesystem::create_directories(root / "Data" / "OSF");
			std::filesystem::current_path(root);
		}

		~TempDir()
		{
			std::error_code ec;
			std::filesystem::current_path(previous, ec);
			std::filesystem::remove_all(root, ec);
		}
	};

	void CheckClipAvailability()
	{
		using namespace OSF::Registry;
		using namespace OSF::Registry::ContentRegistryClips;
		namespace fs = std::filesystem;
		struct RestoreProbe { ~RestoreProbe() { resourceProbe = {}; } } restore;
		const auto cwd = fs::current_path();
		const std::vector<fs::path> specs{
			"clips/pose.af", "Data/clips/pose.af", "NAF:folder/pose.glb", "naf:pose.af",
			"/clips/pose.af", "Data/Data/pose.af", "C:relative.af", "",
			cwd / "Data/OSF/../clips/pose.af", cwd / "Data/..extras/pose.af"
		};
		for (const auto& path : specs) {
			const auto resolved = OSF::Util::ResolveClipSpec(path);
			std::vector<std::string> expected;
			for (const auto& candidate : resolved.candidates) {
				Check(candidate.resource, "relative and Data-contained specs use mounted resources");
				expected.push_back(candidate.resourcePath);
			}
			for (std::size_t hit = 0; hit <= expected.size(); ++hit) {
				std::vector<std::string> visited;
				resourceProbe = [&](std::string_view value) {
					visited.emplace_back(value);
					return visited.size() == hit + 1;
				};
				Check(ClipSpecInstalled(path.string()) == (hit < expected.size()),
					"availability stops at the first installed candidate, or reports all candidates missing");
				Check(visited == std::vector<std::string>(expected.begin(),
					expected.begin() + std::min(hit + 1, expected.size())),
					"availability uses playback candidate order without probing later fallbacks");
			}
		}
		std::size_t externalResourceCalls = 0;
		resourceProbe = [&](std::string_view) { ++externalResourceCalls; return true; };
		Check(ClipSpecInstalled((cwd.parent_path() / "ContentRegistryTest.cpp").string()),
			"existing absolute files outside Data retain filesystem probing");
		Check(!ClipSpecInstalled((cwd.parent_path() / "missing-clip-availability-test.af").string()),
			"missing absolute files outside Data do not fall back into mounted resources");
		Check(externalResourceCalls == 0, "absolute external lookup never calls the resource backend");

		const auto source = cwd / "Data/OSF/availability-test.osf.json";
		NodeDef partial;
		partial.id = "partial"; partial.sourceFile = source;
		NodeDef missing; missing.id = "missing"; missing.stages.resize(1);
		missing.stages[0].clips = {StageClip{"clips/missing.af"}, StageClip{"clips/missing.af"}};
		NodeDef installed; installed.id = "installed"; installed.stages.resize(1);
		installed.stages[0].clips = {StageClip{"clips/installed.af"}, StageClip{"clips/installed.af"}};
		partial.stages = {missing.stages[0], installed.stages[0]};
		NodeDef complete;
		complete.id = "complete"; complete.sourceFile = source;
		complete.stages = installed.stages;
		std::unordered_map<std::string, NodeDef> scenes{{partial.id, partial}, {complete.id, complete}};
		std::vector<std::string> lines;
		std::vector<PendingImportProblem> records;
		ProblemSink problems{lines, records};
		ClipInstalledCache cache;
		std::vector<std::string> visited;
		resourceProbe = [&](std::string_view value) {
			visited.emplace_back(value);
			return value == "clips\\installed.af";
		};
		SweepClipAvailability(scenes, problems, cache);
		Check(!scenes.at("partial").clipsAvailable && scenes.at("complete").clipsAvailable,
			"a missing clip hides only the affected scene");
		Check(cache.size() == 2 && cache.at("clips/installed.af") && !cache.at("clips/missing.af"),
			"the sweep retains installed siblings and negative results under their exact authored specs");
		Check(visited.size() == 4, "each distinct spec probes once per load despite repeated scene references");
		Check(records.size() == 1 && records.front().owner == source &&
			records.front().code == "missing-clips" && records.front().clip == "clips/missing.af" &&
			lines.front().find("1 scene(s) hidden") != std::string::npos,
			"missing-clip diagnostics retain source ownership, counts and an authored example");
		std::vector<ContentFileStats> files(1);
		AccumulateFileStats(scenes, cache, files, {{source.string(), 0}});
		Check(files[0].nodes == 2 && files[0].hidden == 1 && files[0].clips == 6 &&
			files[0].distinctClips == 2 && files[0].missingClips == 1 &&
			files[0].missingClipExamples == std::vector<std::string>{"clips/missing.af"} && visited.size() == 4,
			"Imports file statistics reuse availability without reopening resources");
		ClipLibraryRegistration entry;
		entry.clip.file = "clips/installed.af"; entry.sourceFile = source;
		std::map<std::string, std::uint32_t> added;
		Check(AddRegisteredClipEntries(scenes, {entry}, problems, added, cache) == 1 && visited.size() == 4,
			"registered clip entries reuse the same load-local availability");

		resourceProbe = [](std::string_view) { return false; };
		ClipInstalledCache nextCache;
		std::unordered_map<std::string, NodeDef> nextScenes{{complete.id, complete}};
		SweepClipAvailability(nextScenes, problems, nextCache);
		Check(!nextScenes.at("complete").clipsAvailable && !nextCache.at("clips/installed.af") &&
			cache.at("clips/installed.af"), "a new load rechecks removed resources without altering the old snapshot");
		resourceProbe = [](std::string_view) { return true; };
		ClipInstalledCache restoredCache;
		std::unordered_map<std::string, NodeDef> restoredScenes{{partial.id, partial}};
		SweepClipAvailability(restoredScenes, problems, restoredCache);
		Check(restoredScenes.at("partial").clipsAvailable && restoredCache.at("clips/missing.af"),
			"a later load observes newly installed resources after a previous miss");
	}

	void CheckPlaybackAdmission()
	{
		using namespace OSF::Animation;
		Check(EvaluatePlaybackAdmission({}, 0, 10).accepted,
			"an empty actor admits a new staged owner");
		Check(EvaluatePlaybackAdmission({}, 99, 10).reason == PlaybackAdmissionReason::kExpectedMissing,
			"replacement requires the named playback to exist");
		Check(EvaluatePlaybackAdmission({ PlaybackOccupant::kStandalone, 0, 0 }, 0, 10).reason ==
			PlaybackAdmissionReason::kStandaloneOccupied,
			"a service-owned staged request cannot clobber standalone playback");
		Check(EvaluatePlaybackAdmission({ PlaybackOccupant::kStandalone, 0, 0 }, 0, 0).accepted,
			"the legacy sink may retain its explicit standalone replacement behavior");
		const PlaybackClaim fading{ PlaybackOccupant::kFadingOut, 0, 0 };
		const auto restart = EvaluatePlaybackAdmission(fading, 0, 10);
		Check(restart.accepted && !restart.replace,
			"a stopped scene's visual tail admits immediate new scene playback");
		Check(EvaluatePlaybackAdmission(fading, 42, 10).reason == PlaybackAdmissionReason::kExpectedMissing,
			"a fading tail cannot satisfy replacement of a playback that has ended");
		const PlaybackClaim staged{ PlaybackOccupant::kStaged, 42, 7 };
		Check(EvaluatePlaybackAdmission(staged, 0, 7).reason == PlaybackAdmissionReason::kPlaybackMismatch,
			"a staged playback is never replaced without its exact id");
		Check(EvaluatePlaybackAdmission(staged, 42, 8).reason == PlaybackAdmissionReason::kOwnerMismatch,
			"a playback id cannot be used by a different registered sink");
		const auto owned = EvaluatePlaybackAdmission(staged, 42, 7);
		Check(owned.accepted && owned.replace, "the exact playback and sink can replace their own graph");

	}

	// Passes if any load error contains the substring.
	void CheckError(const std::vector<std::string>& a_errors, const std::string& a_needle, const char* a_message)
	{
		for (const auto& e : a_errors) {
			if (e.find(a_needle) != std::string::npos) {
				return;
			}
		}
		const auto detail = std::string{ a_message } + " (missing error containing \"" + a_needle + "\")";
		Check(false, detail);
	}
	void CheckLegacy14()
	{
		using namespace OSF::Registry;
		using OSF::Scene::AdvanceTarget;
		using OSF::Scene::SelectAdvanceTarget;
		struct Restore
		{
			std::filesystem::path old = std::filesystem::current_path();
			~Restore() { std::filesystem::current_path(old); }
		} restore;
		std::filesystem::current_path(restore.old.parent_path() / "compat14");
		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();
		Check(reg.LoadErrors().empty(), "published schema-1 forms load through production registry");
		auto solo = reg.Find("old/solo"), linear = reg.Find("old/linear"), graph = reg.Find("old/graph");
		Check(solo && !solo->playerInputLock && solo->legacyNode == "#s0" && solo->worldPlacement == OSF::Animation::WorldPlacementMode::kFollowActor, "legacy fields and bare clip retain identity/policy");
		if (Check(linear && linear->legacyStages->size() == 2, "legacy linear stage map retained")) {
			auto tail = reg.Find((*linear->legacyStages)[1], linear);
			Check(linear->cues.size() == 1 && linear->loopCount == 2 && tail && tail->timerSec == 3 && tail->loopMode == LoopMode::kHold && tail->unlisted, "stage lanes and loop/timer progression preserved; interior nodes excluded from matching");
			reg.LoadAll();
			Check(reg.Find((*linear->legacyStages)[1], linear).get() == tail.get(), "legacy stage map pins old publication across reload");
		}
		if (Check(graph && graph->legacyNode == "start" && graph->legacyStages->empty(), "graph entry retains scene launch ID")) {
			const auto advance = SelectAdvanceTarget(graph.get(), 0, static_cast<std::int32_t>(graph->stages.size()), false);
			Check(graph->stages.size() == 2 && advance.kind == AdvanceTarget::DefaultEdge && advance.edge &&
				advance.edge->id == "next", "1.4 advance takes the default edge even with a second local segment remaining");
			const auto finish = advance.edge ? reg.Find(advance.edge->to, graph) : NodeRef{};
			Check(finish && finish->legacyNode == "finish" && finish->unlisted, "local graph targets translated without exposing internal matches");
			if (finish) {
				Check(SelectAdvanceTarget(finish.get(), 0, 1, false).kind == AdvanceTarget::None &&
					SelectAdvanceTarget(finish.get(), 0, 1, true).kind == AdvanceTarget::None,
					"advance on a 1.4 holding node without a default edge leaves the scene running");
			}
		}
		{
			NodeDef current;
			current.edges.push_back({ .to = "$end", .isDefault = true });
			Check(SelectAdvanceTarget(&current, 0, 2, false).kind == AdvanceTarget::NextSegment,
				"current scenes advance local segments before the default edge");
			const auto terminal = SelectAdvanceTarget(&current, 1, 2, false);
			Check(terminal.kind == AdvanceTarget::DefaultEdge && terminal.edge == &current.edges.front(),
				"the last current segment follows its explicit default edge to $end");
			current.edges.front().isDefault = false;
			Check(SelectAdvanceTarget(&current, 1, 2, false).kind == AdvanceTarget::None,
				"a nondefault edge stays a named choice");
			current.edges.clear();
			Check(SelectAdvanceTarget(&current, 0, 1, false).kind == AdvanceTarget::Finish &&
				SelectAdvanceTarget(nullptr, 0, 1, false).kind == AdvanceTarget::Finish,
				"current edgeless nodes and ad-hoc timelines still finish on advance");
			Check(SelectAdvanceTarget(&current, 0, 1, true).kind == AdvanceTarget::Stop,
				"advance on a current single-stage emote still stops it");
		}
		const auto published = reg.Find("test.tpl.mmf");
		Check(published && published->roles.size() == 3 && published->roles[0].name == "m" && published->roles[1].name == "m2", "unchanged published 1.4 fixtures preserve template expansion and automatic names");
		const auto reused = reg.Find("old/reuse"), shorthand = reg.Find("old/shorthand");
		Check(reused && solo && reused->stages.front().clips.front().file == solo->stages.front().clips.front().file && reused->roles[0].name == "actor" && reused->loopMode == LoopMode::kHold, "legacy use splices target playback while retaining owner cast and loop policy");
		if (Check(shorthand && shorthand->legacyStages->size() == 2, "legacy clip-array stage shorthand loads")) {
			const auto held = reg.Find((*shorthand->legacyStages)[1], shorthand);
			Check(held && held->loopMode == LoopMode::kHold, "explicit zero timer preserves the old indefinite hold");
			Check(shorthand->edges[0].id.empty() && shorthand->edges[0].label.empty(), "synthetic advance does not become an authored menu choice");
			const auto next = SelectAdvanceTarget(shorthand.get(), 0, 1, false);
			Check(held && next.kind == AdvanceTarget::DefaultEdge && next.edge && next.edge->to == held->id,
				"an unnamed default edge advances a translated linear scene with one local segment");
		}
		const auto once = reg.Find("old/once");
		Check(once && once->loopMode == LoopMode::kTimeline && once->stages.back().loops == 1 && once->timerSec == 0, "omitted legacy graph loops finishes once even if terminal stage holds");
		const auto cross = reg.Find("old/cross-use");
		Check(cross && cross->stages.front().clips.front().file == solo->stages.front().clips.front().file, "legacy use resolves across files independent of discovery order");
		bool rejected = false;
		try {
			Legacy14::Convert(nlohmann::json::parse(R"({"schema":1,"id":"bad","clip":"a.af","stripActors":false,"hideApparel":true})"));
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected, "ambiguous legacy/canonical overrides refuse conversion");
		const auto pack = Legacy14::Convert(nlohmann::json::parse(R"({
			"schema":1,"stripActors":true,"scenes":[{"id":"inherit","clip":"a.af"},
			{"id":"clothed","stripActors":false,"stages":[["a.af"],["b.af"]]}]})"));
		Check(pack.identities.at("inherit").stripActors && !pack.identities.at("clothed").stripActors &&
			!pack.identities.at(Legacy14::Address("clothed", "#s1")).stripActors &&
			!pack.document.contains("stripActors") && !pack.document.at("nodes")[1].contains("stripActors"),
			"legacy strip policy inherits from the file, applies to every local stage and stays private to schema 1");
		auto ordinary = nlohmann::json::parse(R"({"schema":1,"id":"ordinary","clip":"a.af"})");
		Check(Legacy14::Convert(ordinary).identities.at("ordinary").stripActors, "ordinary legacy scenes default to strip");
		ordinary["section"] = "Library";
		Check(!Legacy14::Convert(ordinary).identities.at("ordinary").stripActors, "legacy library scenes default to clothed");
		Check(solo && !solo->ShouldStripLegacyApparel(-1) && solo->ShouldStripLegacyApparel(1) &&
			!solo->ShouldStripLegacyApparel(0) && !NodeDef{}.ShouldStripLegacyApparel(1),
			"published caller overrides apply only to legacy scene definitions");
		for (const auto* broken : { R"({"schema":1,"id":"bad","nodes":[{"id":"a","stages":[["a.af"]],"edges":[{"to":"missing"}]}]})", R"({"schema":1,"id":"bad","nodes":[{"id":"a","stages":[["a.af"]]},{"id":"A","stages":[["a.af"]]}]})" }) {
			rejected = false;
			try {
				Legacy14::Convert(nlohmann::json::parse(broken));
			} catch (const std::exception&) {
				rejected = true;
			}
			Check(rejected, "malformed local routes and duplicate case-folded IDs cannot silently retarget");
		}
		std::filesystem::current_path(restore.old.parent_path() / "compat14-invalid");
		reg.LoadAll();
		Check(!reg.Find("bad/missing") && !reg.Find("bad/chain") && !reg.Find("bad/cast"), "missing, chained and mismatched legacy use targets are rejected before publication");
		Check(!reg.Find("bad/empty-stages") && reg.Find("good") && reg.LoadErrors().size() == 4,
			"empty graph stages reject the malformed file while unrelated content loads");
		CheckError(reg.LoadErrors(), "legacy node 'empty-entry' requires a nonempty stages array",
			"the empty-stage diagnostic identifies the bad node");
		reg.ForEachDef([&](const NodeDef& def) {
			for (const auto& stage : def.stages)
				for (const auto& clip : stage.clips) Check(clip.file.find("__compat_pending__") == std::string::npos, "unresolved legacy placeholder never publishes");
		});
	}

	void CheckContactAlignmentNodes()
	{
		using namespace OSF::Registry;
		struct RestoreDirectory {
			std::filesystem::path previous = std::filesystem::current_path();
			~RestoreDirectory() { std::filesystem::current_path(previous); }
		} restore;
		std::filesystem::current_path(restore.previous.parent_path() / "contact-alignment");
		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();
		const auto plan = reg.BuildNodePlan(reg.Find("contact/paired"), 2);
		if (Check(plan && plan->stages.size() == 3, "paired contact fixture builds an ordered plan")) {
			const auto& hands = plan->stages[0].handContacts;
			const auto* hand = hands.size() == 1 && !hands.front().clearanceOnly ? &hands.front() : nullptr;
			Check(hand && hand->handRole == 0 && hand->surfaceRole == 1 && hand->chain[2] == "Hand" && hand->surfaceBone == "Arm" && hand->normal.z == 1 && plan->stages[1].handContacts.empty(), "hand surface binding and unit normal reach only the authored playback stage");
			Check(hand && hand->digits.size() == 1 && hand->digits[0].chain[2] == "Thumb2" && std::abs(hand->digits[0].curl[0] - 0.5235988f) < 1e-6f && hand->digits[0].curl[2] == 0 && hand->digits[0].probes.size() == 1 && hand->digits[0].probes[0].y == 0.05f,
				"a closing digit keeps its joints, its flexion in radians and its skin probes");
			const auto& contact = plan->stages[0].contactAlignment;
			Check(contact && contact->reference.role == 0 && contact->moving.role == 1 &&
				contact->reference.bone == "Head" && contact->moving.offset.y == 2 &&
				contact->reference.midpointBones[0] == "Left" && contact->reference.midpointBones[1] == "Right" &&
				contact->moving.midpointBones[0].empty() && contact->start == 0.25f && contact->end == 0.75f &&
				contact->targetOffset.z == -0.5f && contact->maxDistance == 1.5f,
				"validated contact windows, role-local landmarks, and anchor-space target reach the production plan");
			Check(plan->stages[1].contactAlignment && plan->stages[1].contactAlignment->maxDistance == 0,
				"an explicitly authored zero limit preserves observation mode");
			if (contact) {
				Check(contact->plantedFeet.size() == 2 && contact->plantedFeet[0].thigh == "L_Thigh" &&
					contact->plantedFeet[0].calf == "L_Calf" && contact->plantedFeet[0].foot == "L_Foot" &&
					contact->plantedFeet[1].thigh == "R_Thigh" && contact->plantedFeet[1].foot == "R_Foot",
					"the moving participant's ordered foot chains reach the playback plan");
				const auto middle = contact->TargetAt(0.5f), between = contact->TargetAt(0.75f);
				Check(contact->targetSamples.size() == 3 && middle.x == 2 && middle.y == 4 && middle.z == 6 &&
					between.x == 4 && between.y == 2 && between.z == 4,
					"samples are interpolated linearly across the entire normalized stage");
				Check(contact->TargetAt(0).x == 0 && contact->TargetAt(-1).x == 0 &&
					contact->TargetAt(1).x == 6 && contact->TargetAt(2).x == 6,
					"phase endpoints and out-of-range phases select the nearest endpoint");
			}
			const auto& observed = plan->stages[1].contactAlignment;
			Check(observed && observed->TargetAt(0.5f).z == -0.5f && observed->plantedFeet.size() == 1,
				"an observation-only contact can also declare a single foot chain and a constant target");
			Check(!plan->stages[2].contactAlignment, "the following unannotated stage has no alignment correction");
		}
		const auto pair = reg.BuildNodePlan(reg.Find("contact/clearance"), 2);
		if (Check(pair && pair->stages[0].handContacts.size() == 2, "two independent clearance chains reach playback")) {
			const auto& hands = pair->stages[0].handContacts;
			Check(hands[0].clearanceOnly && hands[1].clearanceOnly && hands[0].chain[2] == "Left" &&
				hands[1].chain[2] == "Right" && hands[1].handProbes.size() == 1, "clearance keeps ordered wrist samples");
		}
		const auto source = reg.BuildNodePlan(reg.Find("contact/source"), 2);
		if (Check(source && source->stages[0].contactAlignment, "named source landmarks reach the playback plan")) {
			const auto& spec = *source->stages[0].contactAlignment;
			Check(spec.UsesClipTargets() && spec.reference.bone == "Hips" && spec.reference.offset.z == 0.3f &&
				spec.moving.landmark == "example.second" && spec.moving.bone == "Hand" && spec.targetSamples.empty(),
				"clip targets retain reusable source coordinates and live resolver IDs without a target table");
		}
		const auto axisPlan = reg.BuildNodePlan(reg.Find("contact/axis"), 2);
		if (Check(axisPlan && axisPlan->stages[0].contactAlignment, "moving segment loads from its authored node")) {
			const auto& axis = axisPlan->stages[0].contactAlignment->movingAxisBase;
			Check(axis && axis->role == 1 && axis->bone == "Hips" && axis->landmark == "example.first" &&
				axisPlan->stages[0].contactAlignment->movingSupportBones.size() == 2,
				"base resolves through file landmarks on the moving actor");
		}
		constexpr const char* invalid[]{ "source-axis-missing", "source-axis-same", "source-missing-reference", "source-with-table", "source-with-offset", "source-inline", "source-mode", "same-role", "past-cast", "fractional-role", "empty-bone", "duplicate-bones",
			"missing-offset", "vector-size", "bad-number", "window-order", "window-range", "negative-cap", "unknown-key", "one-sample", "many-samples", "invalid-sample-shape", "nonfinite-sample", "feet-not-array", "feet-empty", "feet-over-limit", "feet-missing-joint",
			"feet-bad-name", "hand-same-role", "arm-overlap", "extra-arm", "no-probes", "mixed-hands", "reversed-arm", "feet-duplicate", "feet-overlap", "feet-unknown-key" };
		for (const auto* name : invalid)
			Check(!reg.Find(std::string("invalid/") + name), std::string("bad contact data is refused: ") + name);
		Check(reg.LoadErrors().size() == std::size(invalid), "each malformed contact definition produces one diagnostic");
	}

	void CheckCanonicalNodes()
	{
		using namespace OSF::Registry;
		struct RestoreDirectory {
			std::filesystem::path previous = std::filesystem::current_path();
			~RestoreDirectory() { std::filesystem::current_path(previous); }
		} restore;
		std::filesystem::current_path(restore.previous.parent_path() / "node-registry");
		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();
		const auto head = reg.Find("PACK/HEAD");
		const auto tail = reg.Find("other/tail", head);
		Check(head && tail && reg.Size() == 3, "global case-insensitive IDs and cross-file cycles resolve without containers");
		if (head && tail) {
			Check(head->name == "Inherited label" && head->priority == 9 && head->weight == 6 &&
				head->unlisted && !head->playerInputLock && head->pack == "Source pack" && head->folder == "Defaults",
				"node metadata resolves file defaults and per-node overrides once at load");
			Check(head->tags == std::vector<std::string>{"Common", "file", "head"} && head->tagSet.size() == 3,
				"file and node tags form a stable case-insensitive union");
			Check(head->roles.size() == 1 && head->roles[0].name == "player" &&
				tail->roles.size() == 1 && tail->roles[0].name == "visitor" &&
				tail->name == "Destination" && tail->pack == "Node pack" && tail->folder == "Override" &&
				tail->weight == 2 && !tail->unlisted,
				"a destination owns its cast, grouping and matchmaking metadata");
			Check(head->edges.front().to == tail->id && !head->edges.front().covered && tail->edges.front().covered,
				"seamless and covered edges share global destinations across files");
			const auto plan = reg.BuildNodePlan(head, 1);
			Check(plan && plan->stages.size() == 2 && plan->stages[0].loops == 2 &&
				plan->stages[1].loops == 0 && plan->stages[1].timer == 3,
				"one node retains its complete ordered timeline and independent stage budgets");
			Check(!reg.Find("#s0") && !reg.Find("head") && !reg.BuildNodePlan(head, 2),
				"no synthetic or local node aliases exist and cast count must match");
		}
		for (const auto* id : { "pack/bad-target", "pack/dependent", "pack/old-use", "pack/old-entry", "pack/old-map", "pack/nested", "pack/stage-lane", "pack/frozen-count", "old/container" }) {
			Check(!reg.Find(id), std::string("invalid or retired node declaration is rejected: ") + id);
		}
		const auto errors = reg.LoadErrors();
		Check(errors.size() == 9, "each invalid node or file reports one diagnostic");
		CheckError(errors, "missing or rejected node 'missing/destination'", "a missing global target is diagnosed");
		CheckError(errors, "missing or rejected node 'pack/bad-target'", "dependent routes cannot silently retarget a rejected destination");
		reg.LoadAll();
		Check(reg.LoadErrors() == errors, "cross-file validation diagnostics have deterministic order");
		Check(reg.Find("other/tail", head).get() == tail.get() && reg.Find("other/tail").get() != tail.get(),
			"a route keeps its original destination publication after reload");
	}

	void CheckRoleSkeletons()
	{
		using namespace OSF::Registry;
		using OSF::Animation::SkeletonTarget;
		TempDir dir("role-skeleton-fixture");

		{
			std::ofstream out(dir.root / "Data" / "OSF" / "skeletons.osf.json", std::ios::binary | std::ios::trunc);
			out << R"({
				"schema": 2,
				"roles": {
					"fp": { "name": "player", "skeleton": "firstPerson", "mask": "arms" }
				},
				"nodes": [
					{
						"id": "skel.fp",
						"roles": ["fp"],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.case",
						"roles": [{ "name": "player", "skeleton": "FIRSTPERSON" }],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.override3p",
						"roles": [{ "id": "fp", "skeleton": "thirdPerson" }],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.resetnull",
						"roles": [{ "id": "fp", "skeleton": null }],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.default",
						"roles": [{ "name": "player" }],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.bad_value",
						"roles": [{ "name": "player", "skeleton": "secondPerson" }],
						"clip": "Fixture/fp.af"
					},
					{
						"id": "skel.bad_type",
						"roles": [{ "name": "player", "skeleton": 42 }],
						"clip": "Fixture/fp.af"
					}
				]
			})";
		}

		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();
		const auto fp = reg.Find("skel.fp");
		const auto upper = reg.Find("skel.case");
		const auto override3p = reg.Find("skel.override3p");
		const auto resetNull = reg.Find("skel.resetnull");
		const auto def = reg.Find("skel.default");
		Check(fp && fp->roles.size() == 1 && fp->roles[0].skeleton == SkeletonTarget::kFirstPerson &&
			fp->roles[0].mask == "arms", "role template inherits skeleton:firstPerson and mask");
		Check(upper && upper->roles.size() == 1 && upper->roles[0].skeleton == SkeletonTarget::kFirstPerson,
			"skeleton parsing is case-insensitive");
		Check(override3p && override3p->roles.size() == 1 && override3p->roles[0].skeleton == SkeletonTarget::kThirdPerson &&
			override3p->roles[0].mask == "arms", "role override replaces skeleton while keeping template mask");
		Check(resetNull && resetNull->roles.size() == 1 && resetNull->roles[0].skeleton == SkeletonTarget::kThirdPerson,
			"null merge-patch resets skeleton back to thirdPerson");
		Check(def && def->roles.size() == 1 && def->roles[0].skeleton == SkeletonTarget::kThirdPerson,
			"omitted skeleton defaults to thirdPerson");
		Check(!reg.Find("skel.bad_value") && !reg.Find("skel.bad_type"),
			"invalid skeleton string or non-string rejects the scene");
		Check(reg.LoadErrors().size() == 2, "invalid role skeleton values each emit one diagnostic");
		if (fp) {
			const auto plan = reg.BuildNodePlan(fp, 1);
			Check(plan && plan->skeletonTargets.size() == 1 &&
				plan->skeletonTargets[0] == SkeletonTarget::kFirstPerson,
				"BuildNodePlan propagates skeletonTargets from role definitions");
		}
		if (def) {
			const auto plan = reg.BuildNodePlan(def, 1);
			Check(plan && plan->skeletonTargets.size() == 1 &&
				plan->skeletonTargets[0] == SkeletonTarget::kThirdPerson,
				"BuildNodePlan emits thirdPerson skeletonTargets by default");
		}
	}

	void CheckEquippedArmorProps()
	{
		using namespace OSF::Registry;
		TempDir dir("equipped-armor-props-fixture");

		{
			std::ofstream out(dir.root / "Data" / "OSF" / "props_exclude.osf.json", std::ios::binary | std::ios::trunc);
			out << R"({
				"schema": 2,
				"props": {
					"helmet": {
						"source": {
							"equippedArmor": {
								"keyword": ["ArmorTypeSpacesuitHelmet", "ArmorTypeHelmet"],
								"excludeKeyword": ["ArmorTypeSpacesuitBody"]
							}
						},
						"attachmentNode": "R_AnimObject1"
					}
				},
				"nodes": [
					{
						"id": "prop.exclude.list",
						"roles": [{ "name": "player" }],
						"action": [{ "at": 0.1, "type": "osf.prop.attach", "prop": "helmet" }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "prop.exclude.single",
						"roles": [{ "name": "player" }],
						"action": [{
							"at": 0.1,
							"type": "osf.prop.attach",
							"prop": "inline",
							"source": {
								"equippedArmor": {
									"keyword": "ArmorTypeSpacesuitHelmet",
									"excludeKeyword": "ArmorTypeSpacesuitBody"
								}
							},
							"attachmentNode": "R_AnimObject1"
						}],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "prop.exclude.empty",
						"roles": [{ "name": "player" }],
						"action": [{
							"at": 0.1,
							"type": "osf.prop.attach",
							"prop": "bad_empty",
							"source": {
								"equippedArmor": {
									"keyword": "ArmorTypeSpacesuitHelmet",
									"excludeKeyword": []
								}
							},
							"attachmentNode": "R_AnimObject1"
						}],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "prop.exclude.bad_type",
						"roles": [{ "name": "player" }],
						"action": [{
							"at": 0.1,
							"type": "osf.prop.attach",
							"prop": "bad_type",
							"source": {
								"equippedArmor": {
									"keyword": "ArmorTypeSpacesuitHelmet",
									"excludeKeyword": 123
								}
							},
							"attachmentNode": "R_AnimObject1"
						}],
						"clip": "Fixture/x.glb"
					}
				]
			})";
		}

		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();
		const auto listNode = reg.Find("prop.exclude.list");
		const auto singleNode = reg.Find("prop.exclude.single");
		Check(listNode && listNode->actions.size() == 1 &&
			listNode->actions[0].propSource.excludeKeywords == std::vector<std::string>{ "ArmorTypeSpacesuitBody" },
			"prop template equippedArmor.excludeKeyword array parses");
		Check(singleNode && singleNode->actions.size() == 1 &&
			singleNode->actions[0].propSource.excludeKeywords == std::vector<std::string>{ "ArmorTypeSpacesuitBody" },
			"inline equippedArmor.excludeKeyword string parses");
		Check(!reg.Find("prop.exclude.empty") && !reg.Find("prop.exclude.bad_type"),
			"empty or non-string equippedArmor.excludeKeyword rejects the scene");
		Check(reg.LoadErrors().size() == 2, "invalid equippedArmor.excludeKeyword entries each emit one diagnostic");

		using OSF::Props::EquippedArmorCandidate;
		using OSF::Props::EquippedArmorCandidateRank;
		Check(EquippedArmorCandidateRank({ .matchesKeyword = false, .matchesExclude = false, .hasWorldModel = true, .hasWornModel = true }) == -1,
			"non-matching equipped armor candidate is ineligible");
		Check(EquippedArmorCandidateRank({ .matchesKeyword = true, .matchesExclude = true, .hasWorldModel = true, .hasWornModel = true }) == -1,
			"excluded equipped armor candidate (e.g. dual-keyword shield/integrated suit) is ineligible");
		Check(EquippedArmorCandidateRank({ .matchesKeyword = true, .matchesExclude = false, .hasWorldModel = true, .hasWornModel = true }) >
			EquippedArmorCandidateRank({ .matchesKeyword = true, .matchesExclude = false, .hasWorldModel = true, .hasWornModel = false }),
			"equipped armor with a third-person worn model outranks a first-person-only visor/overlay carrying a world model");
		Check(EquippedArmorCandidateRank({ .matchesKeyword = true, .matchesExclude = false, .hasWorldModel = true, .hasWornModel = false }) >
			EquippedArmorCandidateRank({ .matchesKeyword = true, .matchesExclude = false, .hasWorldModel = false, .hasWornModel = false }),
			"equipped armor candidate with a world model outranks an invisible overlay without one");
	}

	void CheckEquipFallbacksAndClipPreserveBones()
	{
		using namespace OSF::Registry;
		using RefList = std::vector<std::string>;

		TempDir dir("equip-preserve-fixture");

		{
			std::ofstream out(dir.root / "Data" / "OSF" / "equip_preserve.osf.json", std::ios::binary | std::ios::trunc);
			out << R"({
				"schema": 2,
				"roles": {
					"m": {
						"equip": {
							"male": ["Haters Body.esm|0x804", "Robert S Body Replacer.esm|0x804", "haters body.esm|0x804", "GergelEbanex.esm|0x823"],
							"female": "Dick.esm|0x81D",
							"optional": true
						},
						"preserveBones": ["L_Nipple", "R_Nipple"]
					},
					"x": {
						"equip": {
							"male": ["Haters Body.esm|0x804", "GergelEbanex.esm|0x823"],
							"optional": true
						},
						"preserveBones": ["C_GenitalsRoot", "L_Nipple"]
					}
				},
				"nodes": [
					{
						"id": "equip.fallback.candidates",
						"roles": ["m", "x"],
						"stages": [
							{ "clips": ["Fixture/a.glb", "Fixture/b.glb"] },
							{
								"clips": [
									"Fixture/a2.glb",
									{ "file": "Fixture/b2.glb", "preserveBones": ["L_Nipple", "l_nipple"] }
								]
							},
							{
								"clips": [
									"Fixture/a3.glb",
									{ "file": "Fixture/b3.glb", "preserveBones": [] }
								]
							}
						]
					},
					{
						"id": "equip.bare.array",
						"roles": [{ "name": "solo", "equip": ["First.esm|0x1", "BadNoPipe", "Second.esm|0x2"] }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "equip.template.merge",
						"roles": [{ "id": "m", "equip": { "female": ["Alt.esm|0x10", "Alt2.esm|0x20"] } }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "equip.template.clear",
						"roles": [{ "id": "m", "equip": null }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "equip.err.bad_optional",
						"roles": [{ "name": "a", "equip": { "male": "Haters Body.esm|0x804", "optional": "yes" } }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "equip.err.unknown_key",
						"roles": [{ "name": "a", "equip": { "male": "Haters Body.esm|0x804", "extra": true } }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "equip.err.empty_entry",
						"roles": [{ "name": "a", "equip": ["Haters Body.esm|0x804", ""] }],
						"clip": "Fixture/x.glb"
					},
					{
						"id": "preserve.err.clip_type",
						"roles": [{ "name": "a" }],
						"stages": [[{ "file": "Fixture/x.glb", "preserveBones": "C_GenitalsRoot" }]]
					},
					{
						"id": "preserve.err.clip_empty",
						"roles": [{ "name": "a" }],
						"stages": [[{ "file": "Fixture/x.glb", "preserveBones": [""] }]]
					}
				]
			})";
		}

		auto& reg = ContentRegistry::GetSingleton();
		reg.LoadAll();

		if (const auto s = reg.Find("equip.fallback.candidates")) {
			const RefList expectedMale{ "Haters Body.esm|0x804", "Robert S Body Replacer.esm|0x804", "GergelEbanex.esm|0x823" };
			Check(s->roles.size() == 2 && s->roles[0].equip.male == expectedMale &&
				s->roles[0].equip.female == RefList{ "Dick.esm|0x81D" } && s->roles[0].equip.optional,
				"equip object parses deduplicated candidate arrays and optional flag");

			// Ordered candidate resolution picks the first loaded plugin.
			const auto pick = [&](const std::string& loaded) {
				return s->roles[0].equip.ResolveForGender("male", [&](const std::string& ref) -> std::optional<std::string> {
					return ref == loaded ? std::optional<std::string>{ ref } : std::nullopt;
				});
			};
			Check(pick("Haters Body.esm|0x804") == "Haters Body.esm|0x804",
				"ResolveForGender picks the first loaded candidate");
			Check(pick("Robert S Body Replacer.esm|0x804") == "Robert S Body Replacer.esm|0x804",
				"ResolveForGender falls back to the second candidate when the first is unloaded");
			Check(pick("GergelEbanex.esm|0x823") == "GergelEbanex.esm|0x823",
				"ResolveForGender falls back to the third candidate when earlier plugins are unloaded");
			Check(!pick("Other.esm|0x999").has_value(),
				"ResolveForGender returns empty when no candidate is loaded");
			Check(s->roles[0].equip.ResolveForGender("female", [&](const std::string& ref) -> std::optional<std::string> {
				return ref == "Dick.esm|0x81D" ? std::optional<std::string>{ ref } : std::nullopt;
			}) == "Dick.esm|0x81D", "ResolveForGender uses the female candidate list for female actors");

			const auto plan = reg.BuildNodePlan(s, 2);
			if (Check(plan.has_value() && plan->stages.size() == 3, "clip preserveBones plan builds three stages")) {
				Check(plan->preserveBones[1] == RefList{ "C_GenitalsRoot", "L_Nipple" },
					"plan preserves role-level preserveBones defaults");
				Check(plan->stages[0].preserveBones[1] == RefList{ "C_GenitalsRoot", "L_Nipple" },
					"stage without clip preserveBones inherits the role's preserveBones");
				Check(plan->stages[1].preserveBones[1] == RefList{ "L_Nipple" },
					"clip preserveBones replaces the role list for that stage and deduplicates case-insensitively");
				Check(plan->stages[2].preserveBones[1].empty(),
					"empty clip preserveBones clears the role default for that stage");
				Check(OSF::Animation::HasValidRolePolicyShape(*plan, 2),
					"valid per-stage preserveBones passes role-policy validation");
				auto bad = *plan;
				bad.stages[1].preserveBones.pop_back();
				Check(!OSF::Animation::HasValidRolePolicyShape(bad, 2),
					"mismatched per-stage preserveBones actor count fails role-policy validation");
			}
		} else {
			Check(false, "equip.fallback.candidates loads");
		}

		if (const auto s = reg.Find("equip.bare.array")) {
			Check(s->roles.size() == 1 && !s->roles[0].equip.optional &&
				s->roles[0].equip.any == RefList{ "First.esm|0x1", "Second.esm|0x2" },
				"bare equip array parses into any, warns+drops malformed entries, and defaults optional=false");
		} else {
			Check(false, "equip.bare.array loads");
		}

		if (const auto s = reg.Find("equip.template.merge")) {
			Check(s->roles.size() == 1 && s->roles[0].equip.optional &&
				s->roles[0].equip.male.size() == 3 &&
				s->roles[0].equip.female == RefList{ "Alt.esm|0x10", "Alt2.esm|0x20" },
				"template merge replaces one gender's equip list while retaining the other and optional flag");
		} else {
			Check(false, "equip.template.merge loads");
		}

		if (const auto s = reg.Find("equip.template.clear")) {
			Check(s->roles.size() == 1 && s->roles[0].equip.Empty() && !s->roles[0].equip.optional,
				"null equip override clears candidate lists and optional flag");
		} else {
			Check(false, "equip.template.clear loads");
		}

		Check(!reg.Find("equip.err.bad_optional") && !reg.Find("equip.err.unknown_key") &&
			!reg.Find("equip.err.empty_entry") && !reg.Find("preserve.err.clip_type") &&
			!reg.Find("preserve.err.clip_empty"),
			"malformed equip options and clip preserveBones each reject their scene");
	}

	OSF::Registry::ContentRegistry::AnchorFormResolver MakeSyntheticAnchorResolver()
	{
		auto forms = std::make_shared<std::unordered_map<std::string, RE::TESFormID>>();
		auto nextId = std::make_shared<RE::TESFormID>(1);
		return [forms, nextId](const std::string& ref, bool) -> OSF::Util::FormRefResolution {
			const auto parsed = OSF::Util::ParseFormRef(ref);
			if (!parsed) {
				return { OSF::Util::FormRefStatus::kMalformed, 0 };
			}
			const std::uint32_t top = parsed->local >> 24;
			const std::uint32_t local = top == 0xFEu ? (parsed->local & 0x00000FFFu)
				: top == 0xFDu ? (parsed->local & 0x0000FFFFu)
				: (parsed->local & 0x00FFFFFFu);
			const std::string key = OSF::Util::ToLower(parsed->plugin) + "|" + std::to_string(local);
			auto [it, inserted] = forms->emplace(key, *nextId);
			if (inserted) {
				++(*nextId);
			}
			return { OSF::Util::FormRefStatus::kResolved, it->second };
		};
	}

	void CheckAnchorVariantsAndOptionalPlugins()
	{
		using namespace OSF::Registry;
		using Status = OSF::Util::FormRefStatus;
		using Result = OSF::Util::FormRefResolution;

		bool loadOptionalCreation = false;
		const auto resolver = [&](const std::string& ref, bool isKeyword) -> Result {
			const auto parsed = OSF::Util::ParseFormRef(ref);
			if (!parsed) {
				return { Status::kMalformed, 0 };
			}
			const auto plugin = OSF::Util::ToLower(parsed->plugin);
			if (plugin == "starfield.esm") {
				if (parsed->local == 0xDEADu) {
					return { Status::kNotFound, 0 };
				}
				if (isKeyword) {
					return parsed->local == 0x0EF961u
						? Result{ Status::kResolved, 0x000EF961u }
						: Result{ Status::kNotFound, 0 };
				}
				return { Status::kResolved, parsed->local & 0x00FFFFFFu };
			}
			if (plugin == "sfbgs019.esm") {
				if (!loadOptionalCreation) {
					return { Status::kPluginNotLoaded, 0 };
				}
				if (isKeyword) {
					return parsed->local == 0xAu
						? Result{ Status::kResolved, 0xFE01900Au }
						: Result{ Status::kNotFound, 0 };
				}
				return parsed->local == 0x5u
					? Result{ Status::kResolved, 0xFE019005u }
					: Result{ Status::kNotFound, 0 };
			}
			if (plugin == "sfbgs050.esm") {
				if (!loadOptionalCreation) {
					return { Status::kPluginNotLoaded, 0 };
				}
				return { Status::kResolved, 0xFE050000u | (parsed->local & 0x0FFFu) };
			}
			return { Status::kPluginNotLoaded, 0 };
		};

		TempDir temp("anchor-variants-optional");
		{
			std::ofstream(temp.root / "Data" / "OSF" / "bunkbed.osf.json") << R"({
				"schema": 2,
				"anchor": {
					"offset": { "y": 1.0 },
					"base": [
						"Starfield.esm|0x12A62B",
						{ "form": "Starfield.esm|0x174A8F", "offset": { "y": -2.0 } },
						{ "form": "Starfield.esm|0x174A91", "offset": { "y": 2.0, "heading": 180 } },
						{ "form": "Starfield.esm|0x174A93", "offset": { "x": -2.0, "heading": 90 } },
						{ "form": "Starfield.esm|0x174A95", "offset": { "x": 2.0, "heading": -90 } },
						{ "form": "Starfield.esm|0x12A62C", "offset": {} },
						{ "form": "SFBGS050.esm|0x08383B", "optional": true }
					]
				},
				"nodes": [
					{ "id": "anchor.bunk.main", "clip": "Fixture/x.glb" },
					{
						"id": "anchor.bunk.override",
						"anchor": {
							"keyword": "Starfield.esm|0x0EF961",
							"base": [
								"Starfield.esm|0x174A8F",
								{ "form": "Starfield.esm|0x174A8F", "offset": { "y": 0.5 } }
							],
							"offset": { "y": 0.5 }
						},
						"clip": "Fixture/x.glb"
					}
				]
			})";

			std::ofstream(temp.root / "Data" / "OSF" / "deimog_s2.osf.json") << R"({
				"schema": 2,
				"anchor": {
					"optional": true,
					"keyword": "SFBGS019.esm|0x00000A",
					"base": { "form": "SFBGS019.esm|0x000005", "offset": { "y": 2.6 } }
				},
				"nodes": [
					{ "id": "anchor.deimog.s2", "clip": "Fixture/x.glb" }
				]
			})";

			std::ofstream(temp.root / "Data" / "OSF" / "deimog_s1.osf.json") << R"({
				"schema": 1,
				"pack": "Optional Creation Pack",
				"anchor": {
					"optional": true,
					"base": ["SFBGS019.esm|0x000005"],
					"offset": { "y": 2.6 }
				},
				"scenes": [
					{
						"id": "anchor.deimog.s1",
						"stages": [
							{ "clips": ["Fixture/x.glb"] },
							{ "clips": ["Fixture/x.glb"] }
						]
					}
				]
			})";

			std::ofstream(temp.root / "Data" / "OSF" / "partial_s1.osf.json") << R"({
				"schema": 1,
				"scenes": [
					{
						"id": "anchor.partial.s1",
						"nodes": [
							{
								"id": "main",
								"stages": [{ "clips": ["Fixture/x.glb"] }],
								"edges": [{ "when": "advance", "id": "to.opt", "label": "Next", "to": "opt" }]
							},
							{
								"id": "opt",
								"anchor": { "optional": true, "base": "SFBGS019.esm|0x000005" },
								"stages": [{ "clips": ["Fixture/x.glb"] }]
							}
						]
					}
				]
			})";

			std::ofstream(temp.root / "Data" / "OSF" / "errors.osf.json") << R"({
				"schema": 2,
				"nodes": [
					{
						"id": "anchor.err.malformed_opt",
						"anchor": { "optional": true, "base": ["NotAFormRef"] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.missing_in_loaded_opt",
						"anchor": { "optional": true, "base": ["Starfield.esm|0xDEAD"] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.required_unloaded",
						"anchor": { "base": ["SFBGS019.esm|0x000005"] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.entry_opt_false",
						"anchor": { "optional": true, "base": [{ "form": "SFBGS019.esm|0x000005", "optional": false }] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.conflict_offset",
						"anchor": {
							"base": [
								{ "form": "Starfield.esm|0x174A8F", "offset": { "y": -2.0 } },
								{ "form": "Starfield.esm|0x174A8F", "offset": { "y": 2.0 } }
							]
						},
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.unknown_key",
						"anchor": { "base": [{ "form": "Starfield.esm|0x174A8F", "offsets": {} }] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.anchor_unknown_key",
						"anchor": { "bases": ["Starfield.esm|0x174A8F"] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.empty_opt",
						"anchor": { "optional": true, "base": [] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.follow_actor_opt",
						"placement": "followActor",
						"anchor": { "optional": true, "base": ["SFBGS019.esm|0x000005"] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.offset_overflow",
						"anchor": { "base": [{ "form": "Starfield.esm|0x174A8F", "offset": { "x": 1e100 } }] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.offset_unknown_key",
						"anchor": { "base": [{ "form": "Starfield.esm|0x174A8F", "offset": { "headng": 90 } }] },
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.err.offset_non_number",
						"anchor": { "base": "Starfield.esm|0x174A8F", "offset": { "y": "2" } },
						"clip": "Fixture/x.glb"
					}
				]
			})";
		}

		auto& reg = ContentRegistry::GetSingleton();
		// Pass 1: optional Creation plugins are NOT loaded.
		loadOptionalCreation = false;
		reg.LoadAll(resolver);

		const auto approx = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
		if (const auto s = reg.Find("anchor.bunk.main")) {
			Check(s->RequiresAnchor() && s->anchorBaseForms.size() == 6 && s->anchorBaseOffsets.size() == 5,
				"mixed per-base offsets load while unloaded optional entry is skipped cleanly");
			const auto inherited = s->AnchorOffsetFor(0x12A62Bu);
			Check(approx(inherited.y, 1.0f) && approx(inherited.x, 0.0f) && approx(inherited.heading, 0.0f),
				"bare string base inherits anchor.offset");
			const auto zeroed = s->AnchorOffsetFor(0x12A62Cu);
			Check(approx(zeroed.x, 0.0f) && approx(zeroed.y, 0.0f) && approx(zeroed.z, 0.0f) && approx(zeroed.heading, 0.0f),
				"explicit empty base offset overrides non-zero anchor.offset");
			const auto south = s->AnchorOffsetFor(0x174A91u);
			Check(approx(south.y, 2.0f) && approx(south.heading, 180.0f * OSF::Util::kDegToRadF),
				"per-base offset supplies distinct position and heading");
			const auto east = s->AnchorOffsetFor(0x174A93u);
			Check(approx(east.x, -2.0f) && approx(east.heading, 90.0f * OSF::Util::kDegToRadF),
				"per-base offset preserves signed X and heading");
			const auto composed = OSF::Scene::ComposeSceneAnchor({ true, { 10.0f, 20.0f, 5.0f }, 0.0f }, east);
			Check(approx(composed.pos.x, 8.0f) && approx(composed.pos.y, 20.0f) && approx(composed.heading, 90.0f * OSF::Util::kDegToRadF),
				"ComposeSceneAnchor applies the resolved per-base offset");
			const auto fallback = s->AnchorOffsetFor(0x999999u);
			Check(approx(fallback.y, 1.0f), "unknown base id falls back to anchor.offset");
		} else {
			Check(false, "anchor.bunk.main loads with per-base offsets");
		}

		if (const auto s = reg.Find("anchor.bunk.override")) {
			Check(s->anchorBaseForms.size() == 1 && s->anchorKeywords.size() == 1 &&
				approx(s->AnchorOffsetFor(0x174A8Fu).y, 0.5f),
				"duplicate base forms with matching effective offsets deduplicate cleanly");
		} else {
			Check(false, "anchor.bunk.override loads");
		}

		Check(!reg.Find("anchor.deimog.s2") && !reg.Find("anchor.deimog.s1"),
			"all-optional unloaded anchor scenes are omitted cleanly in both schema 2 and schema 1");

		const auto files = reg.FileStats();
		const auto findStats = [&](std::string_view a_name) -> const ContentFileStats* {
			for (const auto& stats : files) {
				if (stats.file == a_name) return &stats;
			}
			return nullptr;
		};
		for (const auto* name : { "deimog_s2.osf.json", "deimog_s1.osf.json" }) {
			const auto* stats = findStats(name);
			Check(stats && stats->declaredNodes == 1 && stats->skippedOptional == 1 &&
				stats->errors == 0 && stats->rejectedNodes == 0 && !stats->Rejected() && stats->nodes == 0,
				std::string("unloaded optional anchor file '") + name + "' keeps declaredNodes while reporting zero errors and zero rejected nodes");
		}
		if (const auto* bunk = findStats("bunkbed.osf.json")) {
			Check(bunk->declaredNodes == 2 && bunk->skippedOptional == 0 &&
				bunk->errors == 0 && bunk->rejectedNodes == 0 && bunk->nodes == 2,
				"mixed optional anchor file reports zero errors");
		} else {
			Check(false, "bunkbed.osf.json present in FileStats");
		}
		if (const auto* partialS1 = findStats("partial_s1.osf.json")) {
			Check(partialS1->declaredNodes == 1 && partialS1->skippedOptional == 0 &&
				partialS1->nodes == 0 && partialS1->rejectedNodes == 1 && partialS1->errors == 1,
				"partially skipped schema-1 graph scene keeps declaredNodes intact when a sibling node fails");
		} else {
			Check(false, "partial_s1.osf.json present in FileStats");
		}
		if (const auto* errs = findStats("errors.osf.json")) {
			Check(errs->errors == 12 && errs->rejectedNodes == 12 && errs->nodes == 0,
				"every invalid anchor scene rejects with an error rather than being silently omitted");
		} else {
			Check(false, "errors.osf.json present in FileStats");
		}

		const auto loadErrors = reg.LoadErrors();
		const auto hasError = [&](std::string_view a_needle) {
			for (const auto& err : loadErrors) {
				if (err.find(a_needle) != std::string::npos) return true;
			}
			return false;
		};
		Check(hasError("scene 'anchor.err.malformed_opt': anchor.base 'NotAFormRef' is malformed") &&
			hasError("scene 'anchor.err.missing_in_loaded_opt': anchor.base 'Starfield.esm|0xDEAD' did not resolve to a form") &&
			hasError("scene 'anchor.err.required_unloaded': anchor.base 'SFBGS019.esm|0x000005' names an unloaded plugin") &&
			hasError("scene 'anchor.err.anchor_unknown_key': anchor has unknown field 'bases'") &&
			hasError("scene 'anchor.err.follow_actor_opt': placement 'followActor' cannot be combined with an 'anchor' requirement") &&
			hasError("scene 'anchor.err.offset_overflow': anchor.base entry 'offset' field 'x' must be a finite number") &&
			hasError("scene 'anchor.err.offset_unknown_key': anchor.base entry 'offset' has unknown field 'headng'") &&
			hasError("scene 'anchor.err.offset_non_number': anchor.offset field 'y' must be a finite number"),
			"anchor rejections report accurate status-specific diagnostics including offset overflow, unknown offset fields, and followActor");

		// Pass 2: optional Creation plugins ARE loaded.
		loadOptionalCreation = true;
		reg.LoadAll(resolver);
		if (const auto s = reg.Find("anchor.bunk.main")) {
			Check(s->anchorBaseForms.size() == 7, "optional base activates once its plugin is loaded");
		}
		if (const auto s2 = reg.Find("anchor.deimog.s2")) {
			Check(s2->RequiresAnchor() && s2->anchorKeywords.size() == 1 && s2->anchorKeywords[0] == 0xFE01900Au &&
				s2->anchorBaseForms.size() == 1 && s2->anchorBaseForms[0] == 0xFE019005u &&
				approx(s2->AnchorOffsetFor(0xFE019005u).y, 2.6f),
				"schema-2 optional anchor scene with optional keyword and single-object base loads when its plugin is installed");
		} else {
			Check(false, "anchor.deimog.s2 loads when SFBGS019.esm is present");
		}
		if (const auto s1 = reg.Find("anchor.deimog.s1")) {
			Check(s1->RequiresAnchor() && s1->anchorBaseForms.size() == 1 &&
				s1->anchorBaseForms[0] == 0xFE019005u && approx(s1->AnchorOffsetFor(0xFE019005u).y, 2.6f),
				"schema-1 optional anchor scene loads when its plugin is installed");
		} else {
			Check(false, "anchor.deimog.s1 loads when SFBGS019.esm is present");
		}
		Check(static_cast<bool>(reg.Find("anchor.partial.s1")),
			"partially optional schema-1 graph scene loads cleanly once its optional plugin is installed");

		// Pass 3: offline synthetic resolver masks pasted load-order bytes so conflicting variants still collide.
		{
			std::ofstream(temp.root / "Data" / "OSF" / "inspect_conflict.osf.json") << R"({
				"schema": 2,
				"nodes": [
					{
						"id": "anchor.inspect.load_order_conflict",
						"anchor": {
							"base": [
								{ "form": "Starfield.esm|0x174A8F", "offset": { "y": -2.0 } },
								{ "form": "Starfield.esm|0x01174A8F", "offset": { "y": 2.0 } }
							]
						},
						"clip": "Fixture/x.glb"
					},
					{
						"id": "anchor.inspect.esl_conflict",
						"anchor": {
							"base": [
								{ "form": "SFBGS019.esm|0x000005", "offset": { "y": 1.0 } },
								{ "form": "SFBGS019.esm|0xFE019005", "offset": { "y": 2.0 } }
							]
						},
						"clip": "Fixture/x.glb"
					}
				]
			})";
			reg.LoadAll(MakeSyntheticAnchorResolver());
			Check(!reg.Find("anchor.inspect.load_order_conflict") && !reg.Find("anchor.inspect.esl_conflict"),
				"synthetic offline resolver masks pasted load-order bits to catch duplicate base offset conflicts");
		}
	}

}

int main(int argc, char** argv)
{
	// Inspect copied consumer JSON with the production parser, without loading the game.
	// ResourceExists and anchor form lookup remain synthetic: this mode validates definitions, not installed assets.
	if (argc == 3 && std::string_view(argv[1]) == "--inspect") {
		spdlog::set_level(spdlog::level::off);
		std::filesystem::current_path(argv[2]);
		auto& registry = OSF::Registry::ContentRegistry::GetSingleton();
		registry.LoadAll(MakeSyntheticAnchorResolver());
		const auto snapshot = registry.ReadSnapshot();
		nlohmann::json report = { { "assetAvailabilityVerified", false }, { "nodes", snapshot->nodes.size() },
			{ "problems", registry.LoadErrors() }, { "files", nlohmann::json::array() },
			{ "entries", nlohmann::json::object() } };
		for (const auto& [id, node] : snapshot->nodes) {
			nlohmann::json clips = nlohmann::json::array();
			for (const auto& stage : node.stages)
				for (const auto& clip : stage.clips) clips.push_back(clip.file);
			report["entries"][id] = { { "tags", node.tags }, { "roles", node.roles.size() },
				{ "unlisted", node.unlisted }, { "clips", clips } };
		}
		std::uint32_t errors = 0;
		for (const auto& file : snapshot->files) {
			errors += file.errors;
			report["files"].push_back({ { "path", file.path }, { "nodes", file.nodes },
				{ "errors", file.errors }, { "warnings", file.warnings }, { "sounds", file.sounds } });
		}
		std::cout << report.dump(2) << '\n';
		return errors ? 1 : 0;
	}
	if (argc != 1) {
		std::cerr << "Usage: osf-scene-registry-test [--inspect <root containing Data/OSF>]\n";
		return 2;
	}
	{
		using namespace OSF::Registry;
		NodeDef node;
		node.id = "test.performance";
		node.stages.resize(2);
		Detail::ParseCueTrack(nlohmann::json::parse(R"([
			{"request":"voice.effort","role":"climber","stage":0,"atFrame":43},
			{"request":"mod.glance","role":"observer","at":0.5,"delivery":"both"}
		])"), node);
		Check(node.cues.size() == 2 && node.cues[0].id == "osf.performance.voice.effort" &&
			node.cues[0].role == "climber" && node.cues[0].stage == 0 && node.cues[0].frame == 43 &&
			node.cues[0].nativeOnly && !node.cues[1].nativeOnly && node.cues[1].id == "osf.performance.mod.glance",
			"performance requests share cue timing and bind a role, with opt-in Papyrus delivery");
		for (const auto* invalid : {
			R"([{"id":"other","request":"voice.effort","role":"climber","atFrame":43}])",
			R"([{"request":"voice.effort","atFrame":43}])",
			R"([{"request":"","role":"climber","atFrame":43}])" }) {
			bool rejected = false;
			try { Detail::ParseCueTrack(nlohmann::json::parse(invalid), node); }
			catch (const std::exception&) { rejected = true; }
			Check(rejected, "ambiguous, unbound or unnamed performance request refused");
		}
	}
	CheckClipAvailability();
	CheckCatalogBuilder();
	CheckPlaybackAdmission();
	using OSF::Registry::ContentRegistry;
	using OSF::Registry::ActionKind;
	using OSF::Registry::LoopMode;
	using OSF::Registry::RoleGender;
	using OSF::Registry::SoundEmitter;
	using OSF::Registry::TrackPos;
	using OSF::Animation::PoseMode;

	// xmake runs this target with test/fixtures as cwd, so LoadAll sees Data/OSF.
	Check(OSF::Registry::ParseCameraState("Scene_Orbit") == OSF::Registry::CameraState::kSceneOrbit,
		"camera state parse is case-insensitive and typed");
	Check(OSF::Registry::CameraStateName(OSF::Registry::CameraState::kThirdPersonHold) == "thirdperson_hold",
		"camera state serializes to its canonical name");
	Check(!OSF::Registry::ParseCameraState("cinematic"),
		"unknown camera state is rejected");
	Check(OSF::Registry::ParseRoleGender("F") == RoleGender::kFemale,
		"gender parser accepts a case-insensitive shorthand");
	Check(OSF::Registry::CatalogSourceKindName(OSF::Registry::CatalogSourceKind::kAuthoredScene) == "authoredScene" &&
		OSF::Registry::CatalogSourceKindName(OSF::Registry::CatalogSourceKind::kCuratedAnimation) == "curatedAnimation" &&
		OSF::Registry::CatalogSourceKindName(OSF::Registry::CatalogSourceKind::kProvidedScene) == "providedScene" &&
		OSF::Registry::CatalogSourceKindName(OSF::Registry::CatalogSourceKind::kReferenceAnimation) == "referenceAnimation",
		"catalog source taxonomy uses the bridge's four canonical spellings");

	auto& reg = ContentRegistry::GetSingleton();
	reg.LoadAll();
	if (const auto authored = reg.Find("test.bare")) {
		Check(authored->sourceKind == OSF::Registry::CatalogSourceKind::kAuthoredScene,
			"ordinary scene definitions are classified as authored scenes");
	} else {
		Check(false, "authored source-kind fixture loads");
	}
	if (const auto reference = reg.Find("test.props.bare")) {
		Check(reference->sourceKind == OSF::Registry::CatalogSourceKind::kReferenceAnimation,
			"section:library scene definitions are classified as reference animations");
	} else {
		Check(false, "reference source-kind fixture loads");
	}
	// Authored scenes only; generated clip entries and clipLibrary registrations don't count.
	if (const auto first = reg.Find("test.boundaries/first")) {
		const auto second = reg.Find("test.boundaries/second", first);
		Check(first && first->edges.size() == 2 && !first->edges[0].covered && first->edges[1].covered,
			"cover is a per-boundary property and defaults to seamless");
		Check(second && second->edges.size() == 1 && second->edges[0].covered,
			"automatic boundaries carry the same cover requirement as manual ones");
	} else Check(false, "authored boundary fixture loads");
	Check(reg.Size() == 41, "authored scene count");

	std::int32_t curatedCount = 0;
	std::int32_t curatedFlagged = 0;
	std::int32_t harvestedFlagged = 0;  // harvested from scene stages
	bool friendlyFound = false;
	bool fallbackFound = false;
	bool animatedFound = false;
	bool clipOnlyFound = false;
	std::int32_t duplicateCount = 0;
	reg.ForEachDef([&](const OSF::Registry::NodeDef& d) {
		if (d.library && d.pack == "Test Clip Library") {
			++curatedCount;
			if (d.name == "Friendly Pose") {
				friendlyFound = d.folder == "Standing/Heroic" && d.unlisted &&
					d.worldPlacement == OSF::Animation::WorldPlacementMode::kFollowActor &&
					!d.playerInputLock &&
					d.tagSet.contains("scene.clip") && d.tagSet.contains("pose") && d.tagSet.contains("standing") &&
					d.stages.size() == 1 &&
					d.stages[0].name == "Friendly Pose" &&
					d.stages[0].clips.size() == 1 &&
					d.stages[0].clips[0].file == "clips/test/friendly.af";
			} else if (d.name == "fallback.af") {
				fallbackFound = d.folder == "Poses";
			} else if (d.name == "Looking Away") {
				animatedFound = d.folder == "Poses" &&
					d.stages.size() == 1 &&
					d.stages[0].clips.size() == 1 &&
					d.stages[0].clips[0].animId == "LookAway";
			}
		}
		if (d.library && d.pack == "Test Clip Only" && d.name == "Only Pose") {
			clipOnlyFound = true;
		}
		if (d.library && d.pack == "Test Clip Duplicate") {
			++duplicateCount;
		}
		if (d.library && d.tagSet.contains("scene.clip")) {
			Check(d.sourceKind == (d.curatedClip ? OSF::Registry::CatalogSourceKind::kCuratedAnimation :
				OSF::Registry::CatalogSourceKind::kProvidedScene),
				"generated animation entries carry the source kind matching their origin");
			(d.curatedClip ? curatedFlagged : harvestedFlagged) += 1;
		}
	});
	Check(curatedCount == 3, "registered clip de-duplicates against the same scene-referenced clip");
	Check(friendlyFound, "clipLibrary friendly name, folder override, tags, clipRoot, and safe playback posture");
	Check(fallbackFound, "bare clipLibrary entry falls back to filename and inherits file folder");
	Check(animatedFound, "clipLibrary object preserves GLB animation id");
	Check(clipOnlyFound, "clipLibrary-only file loads without a dummy scene");

	Check(duplicateCount == 1, "duplicate explicit clip registration keeps the first entry");
	// 3 in Test Clip Library, 1 Only, 1 Duplicate.
	Check(curatedFlagged == 5, "every clipLibrary registration is flagged curated");
	Check(harvestedFlagged == 0, "core never harvests inspection clips without a provider");
	if (const auto s = reg.Find("test.bare")) {
		if (Check(s->roles.size() == 1, "bare scene keeps one inline role")) {
			Check(s->roles[0].name == "solo", "bare scene keeps its inline role name");
			Check(s->roles[0].poseMode == PoseMode::kOverride && s->roles[0].poseWeight == 1.0f,
				"omitted pose policy defaults to override at full weight");
		}
	} else {
		Check(false, "test.bare loads");
	}

	if (const auto s = reg.Find("test.legacy.inherit")) {
		if (Check(s->roles.size() == 2, "legacy inherit: role count")) {
			Check(s->roles[0].name == "bottom", "legacy inherit: role 0 name");
			Check(s->roles[1].name == "top" && s->roles[1].equip.any == std::vector<std::string>{ "Any.esm|0x123" },
				"legacy inherit: role 1 name + equip");
		}
	} else {
		Check(false, "test.legacy.inherit loads");
	}
	if (const auto s = reg.Find("test.legacy.override")) {
		Check(s->roles.size() == 1 && s->roles[0].name == "only", "scene roles replace the file-level default");
	} else {
		Check(false, "test.legacy.override loads");
	}

	if (const auto s = reg.Find("test.reg.refs")) {
		if (Check(s->roles.size() == 2, "refs: role count")) {
			Check(s->roles[0].name == "m", "refs: explicit name overrides the registry id");
			Check(s->roles[0].equip.male == std::vector<std::string>{ "Robert S Body Replacer.esm|0x804" } &&
				s->roles[0].equip.female == std::vector<std::string>{ "Dick.esm|0x81D" }, "refs: equip expanded");
			Check(s->roles[1].name == "f", "refs: preserved role name");
			Check(s->roles[1].preserveBones.size() == 1 && s->roles[1].preserveBones[0] == "C_GenitalsRoot",
				"refs: preserveBones expanded");
		}
	} else {
		Check(false, "test.reg.refs loads");
	}
	if (const auto s = reg.Find("test.reg.mixed")) {
		if (Check(s->roles.size() == 3, "mixed: role count")) {
			Check(s->roles[0].name == "m", "mixed: ref role 0");
			Check(s->roles[1].name == "f" && s->roles[1].equip.Empty() && s->roles[1].preserveBones.empty(),
				"mixed: omitted name defaults to the registry id");
			Check(s->roles[2].name == "extra" && s->roles[2].offset.y == 1.0f,
				"mixed: inline object entry");
		}
	} else {
		Check(false, "test.reg.mixed loads");
	}
	if (const auto s = reg.Find("test.reg.infer")) {
		Check(s->roles.size() == 2 && s->roles[0].name.empty() && s->roles[1].name.empty(),
			"registry is not a default cast: omitted roles still infer anonymous slots");
	} else {
		Check(false, "test.reg.infer loads");
	}
	if (const auto s = reg.Find("test.reg.anonymous")) {
		Check(s->roles.size() == 1 && s->roles[0].name.empty(),
			"an explicit empty registry role name stays anonymous");
	} else {
		Check(false, "test.reg.anonymous loads");
	}
	if (const auto s = reg.Find("test.reg.props")) {
		Check(s->actions.size() == 3 && s->sounds.size() == 3,
			"prop scene keeps its actions and expanded sound marks");
		if (s->actions.size() == 3 && s->sounds.size() == 3) {
			const auto& attach = s->actions[0];
			const auto& destroy = s->actions[1];
			const auto& voice = s->actions[2];
			Check(attach.type == "osf.prop.attach" && attach.role == "player" &&
				attach.prop == "helmet", "prop attach identity and role parse");
			Check(attach.kind == OSF::Registry::ActionKind::kPropAttach, "prop attach parses to its action kind");
			Check(destroy.kind == OSF::Registry::ActionKind::kPropDestroy, "prop destroy parses to its action kind");
			Check(attach.propSource.kind == OSF::Props::SourceKind::kEquippedArmor &&
				attach.propSource.keywords.size() == 2 &&
				attach.propSource.keywords[0] == "ArmorTypeSpacesuitHelmet",
				"equipped-armor prop source parses its keyword fallbacks");
			Check(attach.propAttachment.targetNode == "R_Wrist" &&
				attach.propAttachment.position[0] == 1.0f &&
				attach.propAttachment.position[1] == 2.0f &&
				attach.propAttachment.position[2] == 3.0f &&
				attach.propAttachment.rotation[1] == -90.0f &&
				attach.propAttachment.scale == 0.75f,
				"prop node and local transform parse");
			Check(destroy.type == "osf.prop.destroy" && destroy.prop == "helmet",
				"prop destroy addresses the scene-local id");
			Check(voice.kind == ActionKind::kVoicePlay && voice.role == "player" &&
				voice.set == "Sound/OSF/test-voice.wem" && voice.emitter == SoundEmitter::kRole,
				"osf.voice.play parses its positioned role emitter");
			Check(s->sounds[0].spec == "Sound/OSF/test-flat.wem" &&
				s->sounds[0].emitter == SoundEmitter::kRole,
				"flat sound parses its positioned role emitter");
			Check(s->sounds[1].spec == "$test,voice" &&
				s->sounds[1].emitter == SoundEmitter::kRole &&
				s->sounds[2].emitter == SoundEmitter::kListener,
				"sound ladder inherits and per-mark overrides its emitter");
		}
	} else {
		Check(false, "test.reg.props loads");
	}
	if (const auto s = reg.Find("test.reg.props.defaults")) {
		if (s->actions.size() == 1) {
			const auto& attach = s->actions[0];
			Check(attach.propAttachment.position == std::array<float, 3>{ 0.0f, 0.0f, 0.0f } &&
				attach.propAttachment.rotation == std::array<float, 3>{ 0.0f, 0.0f, 0.0f } &&
				attach.propAttachment.scale == 1.0f,
				"omitted prop position/rotation/scale default to identity");
		} else {
			Check(false, "test.reg.props.defaults keeps its single attach action");
		}
	} else {
		Check(false, "test.reg.props.defaults loads");
	}

	// The props registry is a parse-time desugar into the same fields an inline attach produces.
	const auto firstAttach = [&](const char* a_scene) -> const OSF::Registry::ActionEntry* {
		const auto s = reg.Find(a_scene);
		if (!s || s->actions.empty()) {
			return nullptr;
		}
		return &s->actions[0];
	};

	if (const auto* attach = firstAttach("test.props.ref")) {
		Check(attach->prop == "helmet" && attach->kind == ActionKind::kPropAttach &&
			attach->propSource.kind == OSF::Props::SourceKind::kEquippedArmor &&
			attach->propSource.keywords.size() == 2 &&
			attach->propSource.keywords[0] == "ArmorTypeSpacesuitHelmet",
			"a bare 'prop' id resolves its file-level template's source");
		Check(attach->propAttachment.targetNode == "R_AnimObject1" &&
			attach->propAttachment.rotation[1] == -90.0f &&
			attach->propAttachment.scale == 0.75f,
			"a template supplies node and transform the action never authored");
		const auto s = reg.Find("test.props.ref");
		Check(s->actions.size() == 2 &&
			s->actions[1].kind == ActionKind::kPropDestroy &&
			s->actions[1].prop == "helmet",
			"destroy still addresses the scene-local id, untouched by the registry");
	} else {
		Check(false, "test.props.ref loads with its attach");
	}

	if (const auto* attach = firstAttach("test.props.use")) {
		// `prop` stays the runtime id; `use` only picks the definition to copy.
		Check(attach->prop == "helmet_l" && attach->propAttachment.targetNode == "L_AnimObject1",
			"an inline attachmentNode overrides its template");
		Check(attach->propSource.kind == OSF::Props::SourceKind::kEquippedArmor &&
			attach->propAttachment.scale == 0.75f,
			"a 'use' reference inherits every key it does not override");
	} else {
		Check(false, "test.props.use loads with its attach");
	}

	// Inline `source` replaces the template's whole selector; a deep merge sets both `form` and `equippedArmor` set.
	if (const auto* attach = firstAttach("test.props.source")) {
		Check(attach->propSource.kind == OSF::Props::SourceKind::kForm &&
			attach->propSource.form == "Fixture.esm|0x801" &&
			attach->propSource.keywords.empty(),
			"an inline source replaces the inherited selector whole");
		Check(attach->propAttachment.targetNode == "R_AnimObject1",
			"overriding source still inherits the template's other keys");
	} else {
		Check(false, "test.props.source loads with its attach");
	}

	if (const auto* attach = firstAttach("test.props.partial")) {
		Check(attach->propSource.kind == OSF::Props::SourceKind::kForm &&
			attach->propAttachment.targetNode == "R_Wrist" && attach->propAttachment.scale == 1.0f,
			"an inline attachmentNode overrides a partial template");
	} else {
		Check(false, "test.props.partial loads with its attach");
	}

	if (const auto* attach = firstAttach("test.props.inline")) {
		Check(attach->propSource.kind == OSF::Props::SourceKind::kEquippedArmor &&
			attach->propAttachment.targetNode == "R_Wrist",
			"a prop id matching no template is an ordinary inline attach");
	} else {
		Check(false, "test.props.inline loads with its attach");
	}

	if (const auto* attach = firstAttach("test.props.bare")) {
		Check(attach->propAttachment.targetNode == "R_AnimObject1" && attach->propAttachment.scale == 0.5f,
			"a bare single-scene file resolves its own top-level 'props'");
	} else {
		Check(false, "test.props.bare loads with its attach");
	}

	if (const auto s = reg.Find("test.reg.frames")) {
		if (s->stages.size() == 2) {
			const auto& node = *s;
			Check(node.cues.size() == 3 && !node.cues[0].stage && node.cues[1].stage == 0,
				"default timed cues use the last stage and explicit cues retain their stage");
			Check(node.sounds.size() == 3 && node.sounds[0].stage == 0 && node.sounds[1].stage == 1 && node.sounds[2].stage == 0,
				"sound ladder hits inherit or override the stage");
			Check(node.cues.size() == 3 && node.cues[1].role == "PLAYER" && node.cues[0].role.empty(),
				"a cue role is kept as authored and is optional");
			Check(node.cues.size() == 3 && !node.cues[0].nativeOnly && node.cues[1].nativeOnly && !node.cues[2].nativeOnly,
				"cue delivery defaults to both and accepts explicit native or both on frame/fraction marks");
			Check(node.cues.size() == 3 && node.cues[0].pos == TrackPos::kFraction &&
				node.cues[0].frame == 0.0f && node.cues[1].frame == 24.0f,
				"atFrame cues parse as frame-carrying fraction positions");
			Check(node.cues[2].frame < 0.0f && node.cues[2].fraction == 0.5f,
				"a fractional cue alongside them keeps frame unset");
			Check(OSF::Registry::TrackSeconds(node.cues[1]) == 24.0f / OSF::Registry::kFrameRate,
				"a frame resolves to clip-local seconds at the scene frame rate");
			Check(OSF::Registry::TrackSeconds(node.cues[2]) < 0.0f,
				"a fractional entry reports no absolute seconds");
			// 1.6 s = 48 frames.
			Check(OSF::Registry::TrackFraction(node.cues[1], 1.6f) == 0.5f,
				"a frame maps onto the fraction axis against the clip length");
			Check(OSF::Registry::TrackFraction(node.cues[1], 0.0f) == 1.0f &&
				OSF::Registry::TrackFraction(node.cues[0], 0.0f) == 0.0f,
				"with no clip length only frame 0 has a knowable place on the fraction axis");
			// Mirrors PlaybackSession::Advance's [prev, next) window: a frame at or past clip end never fires.
			Check(OSF::Registry::TrackFires(node.cues[1], 1.6f) &&
				!OSF::Registry::TrackFires(node.cues[1], 0.8f) &&
				!OSF::Registry::TrackFires(node.cues[1], 0.5f),
				"a frame fires only strictly inside the clip");
			Check(OSF::Registry::TrackFires(node.cues[1], 0.0f),
				"an unknown clip length is not judged unreachable");
			Check(OSF::Registry::TrackFires(node.cues[2], 0.4f),
				"fraction entries are never judged by TrackFires");
			Check(node.actions.size() == 1 && node.actions[0].frame == 15.0f,
				"atFrame parses on the action lane");
			Check(node.cameras.size() == 1 && node.cameras[0].frame == 9.0f,
				"atFrame parses on the camera lane");
			Check(node.sounds.size() == 3 && node.sounds[0].frame == 12.0f &&
				node.sounds[1].frame == 30.0f &&
				node.sounds[2].frame < 0.0f && node.sounds[2].fraction == 0.9f,
				"an atFrame sound ladder expands in frames, and a per-hit `at` opts back into fractions");
		} else {
			Check(false, "test.reg.frames has two stages");
		}
	} else {
		Check(false, "test.reg.frames loads");
	}

	if (const auto s = reg.Find("test.route.compiled.single")) {
		Check(s->unlisted && s->worldPlacement == OSF::Animation::WorldPlacementMode::kFollowActor,
			"compiled scene inherits unlisted and canonical followActor placement defaults");
		Check(!s->playerInputLock,
			"canonical playerInputLock file defaults propagate");
		Check(!s->sceneControls.enabled,
			"document-level sceneControls:false revokes OSF scene commands for an inheriting scene");
		Check(s->priority == 3 && s->weight == 7,
			"scene inherits the file-level matchmaking priority and weight");
		Check(s->tags.size() == 2 && s->tagSet.contains("route") && s->tagSet.contains("fixture"),
			"scene with no tags of its own inherits the file-level tags");
		Check(s->roles.size() == 1 && s->roles[0].name == "player" && s->roles[0].mask == "upperBody",
			"compiled route inherits the upperBody role mask");
		Check(s->stages.size() == 1 && s->id == "test.route.compiled.single",
			"single-stage shorthand is one globally addressed node");
		if (s->stages.size() == 1) {
			const auto& node = *s;
			const auto* stage = node.stages.size() == 1 ? &node.stages[0] : nullptr;
			Check(node.cameras.empty(), "camera:none suppresses the document camera default");
			Check(node.loopMode == LoopMode::kTimeline && node.stages[0].loops == 1,
				"compiled single stage keeps loops:1");
			Check(stage && stage->loops == 1 && stage->clips.size() == 1 &&
				stage->clips[0].file == "Fixture/Route/single.glb",
				"compiled single-stage clip and loop policy parse");
			Check(stage && node.cues.size() == 3,
				"compiled stage cue lane is owned by the node");
			if (node.cues.size() == 3) {
				Check(!node.cues[0].nativeOnly && node.cues[1].nativeOnly && !node.cues[2].nativeOnly,
					"node lanes retain per-cue native delivery");
				Check(node.cues[0].id == "route.start" && node.cues[0].pos == TrackPos::kFraction &&
					node.cues[0].fraction == 0.0f &&
					node.cues[1].id == "route.source.hidden" && node.cues[1].fraction == 0.375f &&
					node.cues[2].id == "route.end" && node.cues[2].pos == TrackPos::kEnd,
					"compiled numeric and named cue positions parse");
			}
			Check(stage && node.actions.size() == 2,
				"compiled stage action lane is owned by the node");
			if (node.actions.size() == 2) {
				const auto& attach = node.actions[0];
				const auto& destroy = node.actions[1];
				Check(attach.kind == ActionKind::kPropAttach && attach.pos == TrackPos::kFraction &&
					attach.fraction == 0.25f && attach.role == "player" && attach.prop == "helmet",
					"compiled prop attach identity and timing parse");
				Check(attach.propSource.kind == OSF::Props::SourceKind::kEquippedArmor &&
					attach.propSource.keywords.size() == 2 &&
					attach.propSource.keywords[0] == "ArmorTypeSpacesuitHelmet" &&
					attach.propSource.keywords[1] == "ArmorTypeHelmet",
					"compiled equipped-armor source parses");
				Check(attach.propAttachment.targetNode == "R_AnimObject1" &&
					attach.propAttachment.position[0] == 1.25f &&
					attach.propAttachment.position[1] == -2.5f &&
					attach.propAttachment.position[2] == 3.75f &&
					attach.propAttachment.rotation[0] == 10.0f &&
					attach.propAttachment.rotation[1] == -20.0f &&
					attach.propAttachment.rotation[2] == 30.0f &&
					attach.propAttachment.scale == 0.875f,
					"canonical attachmentNode, three-component transforms, and scale parse");
				Check(destroy.kind == ActionKind::kPropDestroy && destroy.pos == TrackPos::kFraction &&
					destroy.fraction == 0.75f && destroy.prop == "helmet",
					"compiled prop destroy identity and timing parse");
			}
			const auto plan = reg.BuildNodePlan(s, 1);
			Check(plan && !plan->anchored && plan->masks.size() == 1 && plan->masks[0] == "upperBody",
				"compiled route builds a follow-actor upperBody playback plan");
		}
	} else {
		Check(false, "test.route.compiled.single loads");
	}
	if (const auto s = reg.Find("test.route.compiled.two-stage")) {
		Check(s->unlisted && s->worldPlacement == OSF::Animation::WorldPlacementMode::kFollowActor &&
			s->roles.size() == 1 && s->roles[0].mask == "upperBody",
			"two-stage route inherits document policy and mask defaults");
		Check(s->sceneControls.enabled &&
			(s->sceneControls.capabilities & static_cast<std::uint32_t>(OSF::Input::Capability::kSpeed)) == 0 &&
			(s->sceneControls.capabilities & static_cast<std::uint32_t>(OSF::Input::Capability::kAdvance)) != 0,
			"sceneControls re-enables over the document default and narrows capabilities");
		// File tags first, scene tags appended; "Fixture" dedupes case-insensitively.
		Check(s->tags.size() == 3 && s->tags[0] == "route" && s->tags[1] == "fixture" &&
			s->tags[2] == "two-stage" && s->tagSet.size() == 3,
			"scene tags union with the file-level tags, de-duplicated case-insensitively");
		Check(s->priority == 9 && s->weight == 7,
			"scene priority overrides the file default while weight still inherits");
		const auto first = s;
		const auto second = reg.Find("test.route.compiled.two-stage/stage-1", first);
		Check(first && second && first->edges.front().to == second->id, "explicit route nodes use global edge destinations");
		if (first && second) {
			Check(first->stages[0].loops == 1 && second->stages[0].loops == 1,
				"both compiled route stages preserve loops:1");
			Check(first->stages.size() == 1 && first->stages[0].clips[0].file == "Fixture/Route/handoff.glb" &&
				second->stages.size() == 1 && second->stages[0].clips[0].file == "Fixture/Route/hold.glb",
				"two-stage route clip order parses");
			Check(!first->stages[0].clips[0].mask.has_value() && second->stages[0].clips[0].mask == "rightArm",
				"a clip-local mask applies only to its stage");
			Check(first->actions.size() == 1 && first->actions[0].kind == ActionKind::kPropAttach,
				"carry-forward stage omits a destroy before the next stage");
			Check(second->cues.size() == 1 &&
				second->cues[0].id == "route.station.entered" && second->cues[0].pos == TrackPos::kEnter,
				"stage-two enter cue is retained and forwarded");
			Check(second->actions.size() == 2 &&
				second->actions[0].kind == ActionKind::kPropAttach &&
				second->actions[0].pos == TrackPos::kFraction && second->actions[0].fraction == 0.0f,
				"stage-two numeric-zero prop reattach is retained and forwarded");
			const auto firstPlan = reg.BuildNodePlan(first, 1);
			const auto secondPlan = reg.BuildNodePlan(second, 1);
			Check(firstPlan && firstPlan->stages[0].masks[0] == "upperBody" &&
				secondPlan && secondPlan->stages[0].masks[0] == "rightArm",
				"a stage mask overrides and then falls back to the scene role mask");
		}
	} else {
		Check(false, "test.route.compiled.two-stage loads");
	}
	if (const auto s = reg.Find("test.route.compiled.canonical-vocabulary")) {
		Check(s->playerInputLock,
			"canonical input policy overrides document defaults");
		Check(s->worldPlacement == OSF::Animation::WorldPlacementMode::kAnchorAndPin,
			"canonical placement selects anchor-and-pin");
		Check(s->sceneControls.enabled &&
			(s->sceneControls.capabilities & static_cast<std::uint32_t>(OSF::Input::Capability::kSpeed)) == 0,
			"canonical scene controls apply capability overrides");
	} else {
		Check(false, "canonical vocabulary overrides load");
	}
	if (const auto s = reg.Find("test.hold.frame")) {
		const auto frozen = reg.Find("test.hold.frame/stage-1", s);
		Check(frozen && s->stages[0].hold < 0.0f && frozen->stages[0].hold == 1.0f,
			"hold true freezes the destination on its last frame and leaves its neighbor playing");
		Check(frozen && frozen->stages[0].loops == 0,
			"an untimed frozen stage holds until advanced instead of taking the play-once default");
		Check(frozen && frozen->cues.size() == 1, "a frozen node still carries its track lanes");
	} else {
		Check(false, "test.hold.frame loads");
	}
	if (const auto s = reg.Find("test.hold.timed")) {
		Check(s->stages[0].hold == 0.25f && s->stages[0].timer == 2.0f,
			"a fractional hold parks mid-clip and keeps its timer as the way out");
	} else {
		Check(false, "test.hold.timed loads");
	}
	Check(!reg.Find("test.reg.cue.badrole") && !reg.Find("test.reg.cue.rolenumber"),
		"a cue role must be a string naming a declared role");
	for (const auto id : { "unknown", "number", "null", "bool", "compiled" }) {
		Check(!reg.Find(std::string("test.delivery.bad.") + id), "invalid cue delivery rejects its scene");
	}
	if (const auto s = reg.Find("test.delivery.good/n")) {
		const auto& cues = s->cues;
		Check(cues.size() == 4 && cues[0].nativeOnly && cues[1].nativeOnly && cues[2].nativeOnly && !cues[3].nativeOnly,
			"graph enter/exit/end cues retain delivery and a valid neighbor survives rejected scenes");
	} else Check(false, "valid cue delivery graph loads");
	CheckError(reg.LoadErrors(), "cue 'delivery' must be 'both' or 'native'", "invalid delivery has an actionable diagnostic");
	{
		const auto errors = reg.LoadErrors();
		CheckError(errors, "cue 'c' references undeclared role 'ghost'", "an undeclared cue role names itself");
		CheckError(errors, "cue 'c' role must be a string", "a non-string cue role is explained");
	}
	Check(!reg.Find("test.hold.loops"), "'hold' with 'loops' is rejected â€” a frozen clip never loops");
	Check(!reg.Find("test.hold.range"), "a hold outside [0, 1] is rejected");
	{
		const auto errors = reg.LoadErrors();
		CheckError(errors, "cannot combine with 'loops'", "the hold/loops rejection explains itself");
		CheckError(errors, "clip position in [0, 1]", "an out-of-range hold rejection names the valid range");
	}

	{
		using OSF::Animation::PlaybackSession;
		using OSF::Animation::TimedMark;
		const auto mark = [](float a_fraction, const char* a_token) {
			TimedMark m;
			m.fraction = a_fraction;
			m.token = a_token;
			return m;
		};
		PlaybackSession scene;
		PlaybackSession::SegmentData frozen;
		frozen.hold = 1.0f;
		frozen.duration = 4.0f;
		frozen.timer = 1.0f;
		frozen.marks.push_back(mark(0.0f, "enter"));
		frozen.marks.push_back(mark(0.5f, "midway"));
		PlaybackSession::SegmentData after;
		after.duration = 4.0f;
		scene.stages = { frozen, after };
		Check(scene.SetSegment(0), "a frozen stage can be entered");

		const int token = 0;
		auto tick = scene.Advance(&token, 0.5f);
		Check(tick.stage == 0 && tick.time > 3.9f && tick.time < 4.0f,
			"a hold of 1.0 parks on the last representable pose, never frame zero");
		std::vector<OSF::Animation::FiredMark> fired;
		scene.DrainFiredMarks(fired);
		Check(fired.size() == 2, "marks at or before the hold pose fire once on entry");

		tick = scene.Advance(&token, 0.4f);
		scene.DrainFiredMarks(fired);
		Check(tick.stage == 0 && tick.time > 3.9f && tick.time < 4.0f && fired.empty(),
			"the frozen clock does not advance and does not re-fire its marks");

		tick = scene.Advance(&token, 0.2f);
		Check(tick.stage == 1 && tick.time == 0.0f, "only the timer leaves a frozen stage");
	}

	if (const auto s = reg.Find("test.err.ok")) {
		Check(s->roles.size() == 1 && s->roles[0].name == "f", "one bad scene does not reject its file's other scenes");
	} else {
		Check(false, "test.err.ok loads");
	}

	if (const auto s = reg.Find("test.tpl.mmf")) {
		Check(s->roles.size() == 3, "mmf: role count");
		Check(s->roles[0].name == "m" && s->roles[1].name == "m2" && s->roles[2].name == "f",
			"mmf: a repeated template auto-numbers (m, m2, f)");
		Check(s->roles[1].gender == RoleGender::kMale && s->roles[1].equip.male == std::vector<std::string>{ "Top.esm|0x111" },
			"mmf: the numbered copy keeps the template's fields");
		Check(s->roles[0].poseMode == PoseMode::kAdditive && s->roles[1].poseMode == PoseMode::kAdditive &&
			s->roles[0].poseWeight == 0.75f && s->roles[1].poseWeight == 0.75f &&
			s->roles[2].poseMode == PoseMode::kOverride && s->roles[2].poseWeight == 1.0f,
			"mmf: additive pose policy is inherited by template copies while omission stays override");
		Check(s->roles[0].mask == "upperBody" && s->roles[1].mask == "upperBody" && s->roles[2].mask.empty(),
			"mmf: an authored-lowercase mask canonicalizes and inherits; omission stays unmasked");
		const auto plan = reg.BuildNodePlan(s, 3);
		Check(plan.has_value(), "mmf: playback plan builds");
		if (plan) {
			Check(plan->poseModes.size() == 3 && plan->poseWeights.size() == 3 && plan->roleNames.size() == 3,
				"mmf: playback plan carries one pose policy and role name per actor");
			Check(plan->poseModes[0] == PoseMode::kAdditive && plan->poseModes[1] == PoseMode::kAdditive &&
				plan->poseModes[2] == PoseMode::kOverride && plan->poseWeights[0] == 0.75f &&
				plan->poseWeights[1] == 0.75f && plan->poseWeights[2] == 1.0f,
				"mmf: playback plan preserves resolved role pose values");
			Check(plan->masks.size() == 3 && plan->masks[0] == "upperBody" &&
				plan->masks[1] == "upperBody" && plan->masks[2].empty(),
				"mmf: playback plan carries one bone mask per actor");
			Check(OSF::Animation::HasValidRolePolicyShape(*plan, 3), "mmf: matching policy arrays validate");
			auto badModes = *plan;
			badModes.poseModes.pop_back();
			Check(!OSF::Animation::HasValidRolePolicyShape(badModes, 3),
				"playback-plan validation rejects a pose-mode/actor count mismatch");
			auto badWeights = *plan;
			badWeights.poseWeights.pop_back();
			Check(!OSF::Animation::HasValidRolePolicyShape(badWeights, 3),
				"playback-plan validation rejects a pose-weight/actor count mismatch");
			auto badMasks = *plan;
			badMasks.masks.pop_back();
			Check(!OSF::Animation::HasValidRolePolicyShape(badMasks, 3),
				"playback-plan validation rejects a mask/actor count mismatch");
			auto badMaskName = *plan;
			badMaskName.masks[0] = "torso";
			Check(!OSF::Animation::HasValidRolePolicyShape(badMaskName, 3),
				"playback-plan validation rejects an unknown mask name");
			auto validStagePolicy = *plan;
			validStagePolicy.stages[0].poseModes = { PoseMode::kOverride, PoseMode::kAdditive, PoseMode::kOverride };
			validStagePolicy.stages[0].poseWeights = { 1.0f, 0.5f, 0.25f };
			Check(OSF::Animation::HasValidRolePolicyShape(validStagePolicy, 3),
				"playback-plan validation accepts complete segment-local pose policies");
			validStagePolicy.stages[0].poseWeights.pop_back();
			Check(!OSF::Animation::HasValidRolePolicyShape(validStagePolicy, 3),
				"playback-plan validation rejects a segment-local pose-weight count mismatch");
		}
	} else {
		Check(false, "test.tpl.mmf loads");
	}
	if (const auto s = reg.Find("test.tpl.trio")) {
		Check(s->roles.size() == 3 && s->roles[0].name == "m" && s->roles[1].name == "m2" && s->roles[2].name == "m3",
			"trio: three repeats number m, m2, m3");
	} else {
		Check(false, "test.tpl.trio loads");
	}
	if (const auto s = reg.Find("test.tpl.named")) {
		Check(s->roles.size() == 2, "named: role count");
		Check(s->roles[0].name == "lead" && s->roles[0].gender == RoleGender::kMale,
			"named: an object override's explicit name is kept exactly (template fields inherited)");
		Check(s->roles[1].name == "m", "named: the plain ref's automatic name is unaffected");
	} else {
		Check(false, "test.tpl.named loads");
	}
	if (const auto s = reg.Find("test.tpl.collision")) {
		Check(s->roles.size() == 2 && s->roles[0].name == "m2" && s->roles[1].name == "m",
			"collision: the explicit name is reserved first, the automatic slot becomes m2");
	} else {
		Check(false, "test.tpl.collision loads");
	}
	if (const auto s = reg.Find("test.tpl.skip")) {
		Check(s->roles.size() == 3 && s->roles[0].name == "m" && s->roles[1].name == "m2" && s->roles[2].name == "m3",
			"skip: automatic names skip explicitly reserved names");
		Check(s->roles[1].equip.Empty() && s->roles[2].equip.male == std::vector<std::string>{ "Top.esm|0x111" },
			"skip: the middle slot is the inline role, the renumbered one carries the template");
	} else {
		Check(false, "test.tpl.skip loads");
	}

	if (const auto s = reg.Find("test.tpl.merge")) {
		Check(s->roles.size() == 1 && s->roles[0].name == "m", "merge: automatic name from the template");
		Check(s->roles[0].gender == RoleGender::kFemale, "merge: a scalar override replaces");
		Check(s->roles[0].offset.x == 1.0f && s->roles[0].offset.y == 9.0f,
			"merge: offset merges by key (y replaced, x retained)");
		Check(s->roles[0].offset.heading == static_cast<float>(90.0 * OSF::Util::kDegToRad),
			"merge: unspecified offset keys (heading) are retained");
		Check(s->roles[0].equip.male == std::vector<std::string>{ "Top.esm|0x111" } &&
			s->roles[0].equip.female == std::vector<std::string>{ "New.esm|0x999" },
			"merge: equip merges by key (female replaced, male retained)");
		Check(s->roles[0].preserveBones.size() == 1 && s->roles[0].preserveBones[0] == "C_GenitalsRoot",
			"merge: an unspecified array is retained");
		Check(s->roles[0].poseMode == PoseMode::kOverride && s->roles[0].poseWeight == 0.0f,
			"merge: pose scalars replace and a low poseWeight clamps to zero");
		Check(s->roles[0].mask == "arms", "merge: a mask override replaces the template's mask");
	} else {
		Check(false, "test.tpl.merge loads");
	}
	if (const auto s = reg.Find("test.tpl.alias1")) {
		Check(s->roles.size() == 1 && s->roles[0].gender == RoleGender::kMale && s->roles[0].name == "geared",
			"alias1: a top-level gender override drops the inherited filters.gender");
		Check(s->roles[0].equip.male == std::vector<std::string>{ "Suit.esm|0x333" } &&
			s->roles[0].equip.any == std::vector<std::string>{ "Suit.esm|0x444" },
			"alias1: unspecified fields are retained");
		Check(s->roles[0].poseMode == PoseMode::kOverride && s->roles[0].poseWeight == 1.0f,
			"alias1: a high poseWeight clamps to one without changing the default mode");
	} else {
		Check(false, "test.tpl.alias1 loads");
	}
	if (const auto s = reg.Find("test.tpl.alias2")) {
		Check(s->roles.size() == 1 && s->roles[0].gender == RoleGender::kFemale && s->roles[0].name == "m",
			"alias2: a filters.gender override drops the inherited top-level gender");
	} else {
		Check(false, "test.tpl.alias2 loads");
	}
	if (const auto s = reg.Find("test.tpl.bones")) {
		Check(s->roles.size() == 1 && s->roles[0].preserveBones.size() == 1 && s->roles[0].preserveBones[0] == "OnlyThis",
			"bones: an array override replaces the template's array wholesale");
		Check(s->roles[0].gender == RoleGender::kFemale && s->roles[0].name == "geared",
			"bones: unspecified nested fields (filters.gender) are retained");
	} else {
		Check(false, "test.tpl.bones loads");
	}
	if (const auto s = reg.Find("test.tpl.anon")) {
		Check(s->roles.size() == 1 && s->roles[0].name.empty() && s->roles[0].gender == RoleGender::kMale,
			"anon: an explicit name:\"\" stays anonymous (template fields inherited)");
	} else {
		Check(false, "test.tpl.anon loads");
	}
	if (const auto s = reg.Find("test.tpl.null")) {
		Check(s->roles.size() == 1 && s->roles[0].name == "m" && s->roles[0].gender == RoleGender::kMale,
			"null: scalars survive removing optional fields");
		Check(s->roles[0].equip.Empty() && s->roles[0].preserveBones.empty() && s->roles[0].mask.empty(),
			"null: null removes an inherited optional field");
	} else {
		Check(false, "test.tpl.null loads");
	}

	Check(!reg.Find("test.err.unknown"), "unknown reference rejects its scene");
	Check(!reg.Find("test.err.case"), "registry ids are case-sensitive");
	Check(!reg.Find("test.err.dup"), "duplicate explicit runtime role names reject their scene");
	Check(!reg.Find("test.err.pose-mode"), "unknown poseMode rejects its scene");
	Check(!reg.Find("test.err.pose-mode-type"), "wrong-type poseMode rejects its scene");
	Check(!reg.Find("test.err.pose-weight-type"), "wrong-type poseWeight rejects its scene");
	Check(!reg.Find("test.err.mask"), "unknown mask rejects its scene");
	Check(!reg.Find("test.err.mask-type"), "wrong-type mask rejects its scene");
	Check(!reg.Find("test.err.clear-held-type"), "wrong-type clearHeldItems rejects its scene");
	Check(!reg.Find("test.err.sound-emitter"), "unknown sound emitter rejects its scene");
	Check(!reg.Find("test.err.track-stage") && !reg.Find("test.err.track-stage-enter"),
		"unreachable stage indices and stage-specific node entry marks reject the scene");
	Check(!reg.Find("test.route.compiled.error.mask"), "compiled route rejects an unknown mask");
	Check(!reg.Find("test.route.compiled.error.scale"), "compiled route rejects a zero prop scale");
	Check(!reg.Find("test.route.compiled.error.source"), "compiled route rejects a malformed prop source");
	Check(!reg.Find("test.route.compiled.error.at"), "compiled route rejects an out-of-range cue position");
	Check(!reg.Find("test.route.compiled.error.vocabulary-policy"), "retired policy keys conflict");
	Check(!reg.Find("test.route.compiled.error.vocabulary-apparel"), "retired apparel keys conflict");
	Check(!reg.Find("test.route.compiled.error.vocabulary-controls"), "retired scene-control keys conflict");
	Check(!reg.Find("test.route.compiled.error.vocabulary-placement"), "retired placement keys conflict");
	Check(!reg.Find("test.bad.def"), "malformed registry definition rejects its file");
	Check(!reg.Find("test.bad.type"), "non-array/non-object file-level roles rejects its file");
	Check(!reg.Find("test.terr.unknown"), "an unknown object-override id rejects its scene");
	Check(!reg.Find("test.terr.empty"), "an empty id rejects its scene");
	Check(!reg.Find("test.terr.num"), "a non-string id rejects its scene");
	Check(!reg.Find("test.terr.dup"), "duplicate explicit names (override + inline) reject their scene");
	if (const auto s = reg.Find("test.terr.ok")) {
		Check(s->roles.size() == 1 && s->roles[0].name == "f",
			"template error cases reject only their own scene");
	} else {
		Check(false, "test.terr.ok loads");
	}
	Check(!reg.Find("test.props.err.use"), "a 'use' naming no prop template rejects its scene");
	Check(!reg.Find("test.props.err.use-type"), "a non-string 'use' rejects its scene, never silently ignored");
	Check(!reg.Find("test.props.err.typo"), "a prop id matching neither a template nor an inline source rejects its scene");
	Check(!reg.Find("test.props.err.use-elsewhere"), "'use' on a non-attach action rejects its scene");
	Check(!reg.Find("test.props.badtype.never"), "a non-object 'props' rejects its file");
	Check(!reg.Find("test.props.baddef.never"), "a malformed prop template rejects its file");
	if (const auto s = reg.Find("test.props.err.ok")) {
		Check(s->actions.size() == 1 &&
			s->actions[0].propAttachment.targetNode == "R_AnimObject1",
			"prop reference errors reject only their own scene");
	} else {
		Check(false, "test.props.err.ok loads");
	}
	const auto errors = reg.LoadErrors();
	for (const auto& e : errors) {
		std::cout << "  diag: " << e << '\n';
	}
	Check(errors.size() == 61, "all expected registry diagnostics");
	CheckError(errors, "node 'test.err.track-stage': 'stage' must index a stage", "out-of-range stage diagnostic");
	CheckError(errors, "node 'test.err.track-stage-enter': 'stage' applies only to timed marks", "stage on entry diagnostic");
	CheckError(errors, "'fixture_registry_errors.osf.json': scene 'test.err.unknown': role reference 'nope'",
		"unknown-reference diagnostic carries file + scene + role id");
	CheckError(errors, "scene 'test.err.case': role reference 'F'", "case-sensitive reference diagnostic");
	CheckError(errors, "scene 'test.err.dup': duplicate role name 'f'", "duplicate-name diagnostic");
	CheckError(errors, "scene 'test.err.pose-mode': role 'p': unknown 'poseMode' value 'multiply'",
		"unknown poseMode diagnostic names the scene, role, value, and field");
	CheckError(errors, "scene 'test.err.pose-mode-type': role 'p': 'poseMode' must be a string",
		"wrong-type poseMode diagnostic names the scene, role, and contract");
	CheckError(errors, "scene 'test.err.pose-weight-type': role 'p': 'poseWeight' must be a finite number",
		"wrong-type poseWeight diagnostic names the scene, role, and contract");
	CheckError(errors, "scene 'test.err.mask': role 'p': unknown 'mask' value 'torso'",
		"unknown mask diagnostic names the scene, role, and value");
	CheckError(errors, "scene 'test.err.mask-type': role 'p': 'mask' must be a string",
		"wrong-type mask diagnostic names the scene, role, and contract");
	CheckError(errors, "scene 'test.err.clear-held-type': retired automatic equipment policy",
		"wrong-type clearHeldItems diagnostic names the scene and contract");
	CheckError(errors, "sound 'Sound/OSF/test.wem' has unknown 'emitter' value 'actor'",
		"unknown sound emitter diagnostic names the scene, node, cue, and value");
	CheckError(errors, "scene 'test.route.compiled.error.mask': role 'player': unknown 'mask' value 'torso'",
		"compiled-route mask diagnostic names the scene, role, and value");
	CheckError(errors, "action 'osf.prop.attach' scale must be finite and in (0,10]",
		"compiled-route scale diagnostic states the accepted range");
	CheckError(errors, "action 'osf.prop.attach' source.equippedArmor requires 'keyword'",
		"compiled-route source diagnostic identifies the malformed selector");
	CheckError(errors, "cue 'route.out-of-range' numeric 'at' must be in [0,1)",
		"compiled-route cue diagnostic states the fraction range");
	CheckError(errors, "retired key 'lockPlayer'; use 'playerInputLock'",
		"retired player-input-lock keys cannot silently disagree");
	CheckError(errors, "retired automatic equipment policy",
		"retired apparel keys cannot silently disagree");
	CheckError(errors, "retired key 'playerControl'; use 'sceneControls'",
		"retired scene-control keys cannot silently disagree");
	CheckError(errors, "retired key 'inPlace'; use 'placement'",
		"retired world-placement keys cannot silently disagree");
	CheckError(errors, "retired key 'allowManualHold'; holding is caller navigation policy",
		"retired manual-hold grants cannot constrain caller navigation policy");
	CheckError(errors, "retired key 'node'; use 'attachmentNode'",
		"retired prop-attachment-node keys cannot silently disagree");
	CheckError(errors, "cue 'half.frame' 'atFrame' must be a whole frame number >= 0",
		"fractional atFrame diagnostic states the whole-frame contract");
	CheckError(errors, "cue 'two.clocks' sets both 'at' and 'atFrame'",
		"a lane entry cannot carry both position keys");
	CheckError(errors, "a sound ladder hit sets both 'at' and 'atFrame'",
		"a ladder per-hit object cannot carry both position keys either");
	// Util::JsonView composes these; the wording is a contract.
	CheckError(errors, "scene 'test.err.controls-enabled': 'sceneControls.enabled' must be a boolean",
		"sceneControls field names are built from the authored key spelling");
	CheckError(errors, "scene 'test.err.controls-disable': 'sceneControls.disable' must be an array of strings",
		"an array-only key does not quietly accept a bare string");

	CheckError(errors, "scene 'test.err.weight-type': 'weight' must be an integer",
		"a non-integer weight is reported as a type error");
	CheckError(errors, "scene 'test.err.weight-range': 'weight' must be in [1, 1000000]",
		"an out-of-range weight reports the bounds, composed from the checked values");
	CheckError(errors, "scene 'test.err.filter-shape': role 'p': filters.keyword must be a string or array of strings",
		"a wrong-shape role filter names the field and both accepted shapes");
	CheckError(errors, "scene 'test.err.filter-entry': role 'p': filters.race entries must be strings",
		"a wrong-typed filter array element is reported against the element, not the array");
	CheckError(errors, "scene 'test.err.filter-gender': role 'p': filters.gender must be a string",
		"the gender filter states its own type contract");
	CheckError(errors, "scene 'test.err.anchor-shape': anchor.keyword must be a string or array of strings",
		"anchor keywords accept the same string-or-array shape as role filters");
	CheckError(errors, "scene 'test.err.anchor-entry': anchor.base entries must be strings or { form, offset?, optional? } objects",
		"a wrong-typed anchor.base element is reported against the element");
	CheckError(errors, "node 'test.err.clip-file-type': clip 'file' must be a string",
		"an object-form clip states its own 'file' contract");
	CheckError(errors, "node 'test.err.clip-offset-type': clip 'offset' must be an { x, y, z, heading } object",
		"a non-object clip offset names the field and the expected shape");
	CheckError(errors, "scene 'test.err.role-offset-type': role 'p': 'offset' must be an { x, y, z, heading } object",
		"a non-object role offset names the scene, role, field, and expected shape");
	CheckError(errors, "'fixture_malformed_def.osf.json': roles registry entry 'bad'", "malformed-definition diagnostic");
	CheckError(errors, "'fixture_malformed_type.osf.json': file-level 'roles' must be an array", "registry type diagnostic");
	CheckError(errors, "'fixture_registry_template_errors.osf.json': scene 'test.terr.unknown': role reference 'nope'",
		"unknown object-override id diagnostic");
	CheckError(errors, "scene 'test.terr.empty': a role object's 'id' must be a non-empty string", "empty-id diagnostic");
	CheckError(errors, "scene 'test.terr.num': a role object's 'id' must be a non-empty string", "non-string-id diagnostic");
	CheckError(errors, "scene 'test.terr.dup': duplicate role name 'lead'", "duplicate explicit-name diagnostic");
	CheckError(errors, "action 'osf.prop.attach' prop template 'nope' is not defined in this file's top-level 'props' registry",
		"dangling prop-template diagnostic mirrors the roles-registry wording");
	CheckError(errors, "action 'osf.prop.attach' 'use' must be a non-empty string",
		"non-string 'use' diagnostic states the contract");
	CheckError(errors, "prop 'helmt' has no inline 'source' and no matching entry",
		"a typo'd prop id points at the registry instead of just 'requires source'");
	CheckError(errors, "'use' is only meaningful on 'osf.prop.attach'",
		"'use' outside an attach names the one action that accepts it");
	CheckError(errors, "'fixture_props_bad_type.osf.json': 'props' must be an object",
		"non-object props diagnostic rejects the file by name");
	CheckError(errors, "'fixture_props_bad_def.osf.json': props template 'helmet' has unknown key 'at'",
		"malformed-template diagnostic names the file, template, and offending key");
	CheckError(errors, "duplicate clipLibrary registration for",
		"duplicate clipLibrary diagnostic names the registered clip");
	CheckError(errors, "'folder' contains an empty segment",
		"invalid clipLibrary folder diagnostic names the path problem");
	Check(!OSF::Animation::NormalizePoseWeight(std::numeric_limits<double>::quiet_NaN()).has_value(),
		"non-finite poseWeight normalization rejects NaN");

	{
		OSF::Animation::PlaybackSession scene;
		OSF::Animation::PlaybackSession::SegmentData stage;
		stage.duration = 2.0f;
		stage.marks.push_back({ .fraction = 0.25f, .lane = 1, .token = "quarter" });
		scene.stages.push_back(std::move(stage));
		Check(scene.SetSegment(0), "scene transport fixture selects its stage");
		int owner = 0;
		(void)scene.Advance(&owner, 0.75f);
		std::vector<OSF::Animation::FiredMark> fired;
		scene.DrainFiredMarks(fired);
		Check(fired.size() == 1 && fired[0].token == "quarter", "scene fires a crossed mark before pausing");
		scene.speed.store(0.0f);
		(void)scene.Advance(&owner, 0.5f);
		const auto paused = scene.GetPlaybackSnapshot();
		Check(std::abs(paused.time - 0.75f) < 0.001f && paused.speed == 0.0f,
			"pause preserves the shared clock position");
		scene.DrainFiredMarks(fired);
		Check(fired.empty(), "paused playback does not fire marks");
		scene.speed.store(1.0f);
		(void)scene.Advance(&owner, 0.1f);
		scene.DrainFiredMarks(fired);
		Check(fired.empty() && std::abs(scene.GetPlaybackSnapshot().time - 0.85f) < 0.001f,
			"resumed playback advances without replaying consumed marks");
	}

	{
		// Frame mark (0.5 s = frame 15 @ 30 fps) holds its time; the fractional one scales with clip length.
		const auto firedTimes = [](float a_duration) {
			OSF::Animation::PlaybackSession scene;
			OSF::Animation::PlaybackSession::SegmentData stage;
			stage.duration = a_duration;
			stage.marks.push_back({ .seconds = 0.5f, .lane = 0, .token = "frame" });
			stage.marks.push_back({ .fraction = 0.5f, .lane = 1, .token = "half" });
			scene.stages.push_back(std::move(stage));
			(void)scene.SetSegment(0);
			int owner = 0;
			std::vector<std::pair<std::string, float>> hits;
			std::vector<OSF::Animation::FiredMark> fired;
			for (float t = 0.0f; t < a_duration; t += 0.05f) {
				(void)scene.Advance(&owner, 0.05f);
				scene.DrainFiredMarks(fired);
				for (const auto& f : fired) {
					hits.emplace_back(f.token, t + 0.05f);
				}
			}
			return hits;
		};
		const auto shortClip = firedTimes(1.0f);   // frame 15 = halfway
		const auto longClip = firedTimes(2.0f);    // frame 15 = a quarter in
		const auto at = [](const auto& a_hits, std::string_view a_token) {
			for (const auto& h : a_hits) {
				if (h.first == a_token) {
					return h.second;
				}
			}
			return -1.0f;
		};
		Check(std::abs(at(shortClip, "frame") - 0.5f) < 0.051f &&
			std::abs(at(longClip, "frame") - 0.5f) < 0.051f,
			"an absolute mark fires at its authored clip time whatever the clip's length");
		Check(std::abs(at(shortClip, "half") - 0.5f) < 0.051f &&
			std::abs(at(longClip, "half") - 1.0f) < 0.051f,
			"a fractional mark still scales with the clip's length");
	}

	{
		const auto files = reg.FileStats();
		Check(files.size() == 22, "one import record per discovered *.osf.json");

		const auto find = [&files](std::string_view a_name) -> const OSF::Registry::ContentFileStats* {
			for (const auto& f : files) {
				if (f.file == a_name) {
					return &f;
				}
			}
			return nullptr;
		};

		std::uint32_t accepted = 0;
		std::uint32_t owned = 0;
		bool sorted = true;
		bool pathsRelative = true;
		for (std::size_t i = 0; i < files.size(); ++i) {
			accepted += files[i].nodes;
			owned += static_cast<std::uint32_t>(files[i].problems.size());
			if (i && files[i - 1].path > files[i].path) {
				sorted = false;
			}
			if (files[i].path.find(':') != std::string::npos || files[i].path.find('\\') != std::string::npos) {
				pathsRelative = false;
			}
		}
		Check(accepted == 41, "per-file scene counts sum to the authored total");
		Check(owned == errors.size(), "every load problem is attributed to exactly one file");
		Check(sorted, "import records are sorted by path");
		Check(pathsRelative, "import record paths are Data/OSF-relative and forward-slashed");
		const auto* bare = find("fixture_bare.osf.json");
		Check(bare && bare->nodes == 1, "the bare single-scene fixture reports one scene");
		Check(bare && bare->schema == OSF::Registry::kSchemaVersion, "the declared schema is recorded");
		Check(bare && bare->bytes > 0, "the file size is recorded");
		Check(bare && bare->declaredNodes == 1 && bare->rejectedNodes == 0,
			"clean files report exact authored and rejected scene counts");
		Check(bare && bare->nodes > 0 && bare->stages > 0 && bare->clips > 0,
			"node/stage/clip totals are recorded");
		Check(bare && bare->distinctClips > 0 && bare->distinctClips <= bare->clips,
			"distinct clips are counted and never exceed the clip slots");
		Check(bare && bare->errors == 0 && bare->warnings == 0, "a clean file reports no problems");
		Check(bare && !bare->Rejected(), "a clean file is not flagged rejected");

		const auto* malformed = find("fixture_malformed_type.osf.json");
		Check(malformed && malformed->nodes == 0 && malformed->errors == 1,
			"a rejected file keeps a record carrying its reject line");
		Check(malformed && malformed->declaredNodes == 1 && malformed->rejectedNodes == 1,
			"whole-file rejection preserves its authored scene count");
		Check(malformed && !malformed->problems.empty() &&
			malformed->problems[0].code == "file-invalid" && !malformed->problems[0].hint.empty(),
			"rejected files carry structured repair guidance");
		Check(malformed && malformed->Rejected(), "a file that contributed nothing is flagged rejected");

		const auto* partial = find("fixture_registry_errors.osf.json");
		Check(partial && partial->nodes == 1 && partial->errors == 27,
			"a partially-loaded file reports both its scenes and its rejected ones");
		Check(partial && partial->declaredNodes == 28 && partial->rejectedNodes == 27,
			"partial files report exact authored and rejected scene counts");
		Check(partial && std::ranges::all_of(partial->problems, [](const auto& a_problem) {
			return !a_problem.code.empty() && !a_problem.hint.empty(); }), "scene diagnostics carry structured codes and repair hints");
		Check(partial && !partial->Rejected(), "a file that loaded something is not flagged rejected");

		const auto* route = find("fixture_route_compiled.osf.json");
		Check(route && route->nodes == 4 && route->declaredNodes == 4 && route->rejectedNodes == 0,
			"compiled route fixture reports canonical-vocabulary scenes");
		Check(route && route->unlisted == 4 && route->anchored == 0 && route->nodes == 4 && route->stages == 4,
			"compiled route fixture reports document policy and stage totals");
		Check(route && route->cues == 5 && route->actions == 5 && route->cameras == 0,
			"compiled route fixture reports its cue/action lanes and camera:none default");

		const auto* routeErrors = find("fixture_route_compiled_errors.osf.json");
		Check(routeErrors && routeErrors->nodes == 0 && routeErrors->declaredNodes == 11 &&
			routeErrors->rejectedNodes == 11 && routeErrors->errors == 11,
			"compiled route error fixture reports eleven independent scene rejections");
		Check(routeErrors && routeErrors->Rejected(),
			"compiled route error fixture is flagged rejected after contributing no scenes");

		const auto* clipLib = find("fixture_clip_library.osf.json");
		Check(clipLib && clipLib->clipEntries > 0, "generated clip entries are attributed to their file");
		Check(clipLib && clipLib->pack == "Test Clip Library", "the file-level pack label is recorded");

		const auto* clipOnly = find("fixture_clip_only.osf.json");
		Check(clipOnly && clipOnly->nodes == 0 && clipOnly->clipEntries > 0,
			"a clipLibrary-only file reports zero scenes and its generated entries");
		Check(clipOnly && !clipOnly->Rejected(), "a file contributing only clip entries is not rejected");
	}

	// Parse the live smoke-bench payload to catch authoring/parser drift without the game.
	{
		struct RestoreWorkingDirectory
		{
			std::filesystem::path previous = std::filesystem::current_path();
			~RestoreWorkingDirectory()
			{
				std::error_code error;
				std::filesystem::current_path(previous, error);
				Check(!error, "restore scene registry fixture working directory");
			}
		} restore;
		try {
			std::filesystem::current_path(restore.previous.parent_path() / "smoke");
			reg.LoadAll();
			const auto smokeErrors = reg.LoadErrors();
			Check(smokeErrors.empty(), "live smoke fixtures load without errors or warnings");
			for (const auto& error : smokeErrors) {
				std::cerr << "Live smoke fixture: " << error << '\n';
			}
			const auto linear = reg.Find("osf.smoke.linear");
			if (Check(static_cast<bool>(linear), "live linear smoke scene is registered")) {
				Check(linear->stages.size() == 2, "a two-stage shorthand retains one node with two timeline segments");
				Check(std::ranges::all_of(linear->stages, [](const auto& stage) {
					return stage.clips.size() == 1 &&
						stage.clips[0].file == "meshes/actors/human/animations/common/cower_idle.af";
				}), "smoke timeline stages use the authored one-player vanilla AF clip");
			}
			const auto graph = reg.Find("osf.smoke.graph/first");
			if (Check(static_cast<bool>(graph), "live graph smoke scene is registered")) {
				const auto first = graph;
				const auto middle = reg.Find("osf.smoke.graph/middle", graph);
				const auto timed = reg.Find("osf.smoke.graph/timed", graph);
				Check(first && middle && timed, "smoke route has three independently addressable nodes");
				Check(first && first->edges.size() == 1 && first->edges[0].id == "next" &&
					first->edges[0].to == "osf.smoke.graph/middle" && first->edges[0].when == OSF::Registry::EdgeWhen::kAdvance,
					"live graph named navigation leads from first to middle");
				Check(middle && middle->edges.size() == 1 && middle->edges[0].isDefault &&
					middle->edges[0].to == "osf.smoke.graph/timed" && middle->edges[0].when == OSF::Registry::EdgeWhen::kAdvance,
					"live graph default advance leads from middle to timed");
				Check(timed && timed->timerSec == 0.5f && timed->edges.size() == 1 &&
					timed->edges[0].to == "$end" && timed->edges[0].when == OSF::Registry::EdgeWhen::kTimer,
					"live graph timer ends the scene after half a second");
				Check(timed && timed->cues.size() == 1 && timed->cues[0].id == "smoke.tick" &&
					timed->cues[0].pos == TrackPos::kFraction && timed->cues[0].frame == 1.0f,
					"live graph schedules its exactly-once smoke cue at frame one");
			}
			for (const auto& scene : { linear, graph }) {
				Check(scene && scene->roles.size() == 1 && scene->roles[0].name == "player" &&
					!scene->playerInputLock &&
					!scene->fade && !scene->sceneControls.enabled && scene->unlisted,
					"live smoke scenes preserve the explicit minimal player policy");
			}
			const auto additive = reg.Find("osf.smoke.additive");
			Check(additive && additive->roles.size() == 1 && additive->roles[0].mask == "upperBody" &&
				additive->roles[0].poseMode == OSF::Animation::PoseMode::kAdditive && additive->roles[0].poseWeight == 0.25f,
				"live additive fixture preserves its actual mask, mode and weight");
			const auto mechanisms = reg.Find("osf.smoke.mechanisms");
			Check(mechanisms && mechanisms->actions.size() == 2,
				"live mechanism fixture retains both authored enter actions");
			const auto foundation = reg.Find("osf.smoke.foundation.start/held");
			Check(foundation && foundation->roles.size() == 2 && foundation->timerSec == 0.3f &&
				reg.Find("osf.smoke.foundation.start/other", foundation),
				"foundation regression fixture retains timers and roles without a content hold grant");
			const auto exampleRoot = restore.previous.parent_path().parent_path() / "build" / "author-example-fixture";
			std::filesystem::create_directories(exampleRoot / "Data" / "OSF");
			std::filesystem::copy_file(restore.previous.parent_path().parent_path() / "docs/examples/query-handoff/example.osf.json",
				exampleRoot / "Data/OSF/example.osf.json", std::filesystem::copy_options::overwrite_existing);
			std::filesystem::current_path(exampleRoot); reg.LoadAll();
			Check(reg.LoadErrors().empty(), "published author example parses without diagnostics");
			for (const auto* id : {"osf.example.handoff.start", "osf.example.handoff.target"}) {
				const auto example = reg.Find(id);
				Check(example && example->roles.size() == 2 && example->roles[0].name == "lead" && example->roles[1].name == "partner" && !example->playerInputLock && example->worldPlacement == OSF::Animation::WorldPlacementMode::kAnchorAndPin,
					"author example exposes the documented cast and explicit anchored opt-out policy");
			}
		} catch (const std::exception& error) {
			Check(false, std::string("live smoke fixture validation threw: ") + error.what());
		}
	}

	CheckContentProviders();
	CheckLoopGlobals();
	CheckContactAlignmentNodes();
	CheckCanonicalNodes();
	CheckRoleSkeletons();
	CheckEquippedArmorProps();
	CheckEquipFallbacksAndClipPreserveBones();
	CheckAnchorVariantsAndOptionalPlugins();
	CheckLegacy14();
	return Finish("Scene registry");
}
