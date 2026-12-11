#include <limits>
#include "Check.h"
#include "API/SceneQuery.h"
#include "Scene/SceneLauncher.h"
#include "Scene/AnchorResolve.h"
#include "Animation/GraphManager.h"
#include "UI/HudMessage.h"
#include "Util/Math.h"

using OSF::Test::Check;
using OSF::Scene::SceneRuntime;

namespace
{
	// The production launcher runs against recording runtime/anchor/matchmaking endpoints.
	// Actor/ref identities are opaque; this suite never dereferences game objects.
	int actorStorage[2], anchorStorage;
	auto* const actorA = reinterpret_cast<RE::Actor*>(&actorStorage[0]);
	auto* const actorB = reinterpret_cast<RE::Actor*>(&actorStorage[1]);
	auto* const furniture = reinterpret_cast<RE::TESObjectREFR*>(&anchorStorage);
	const std::vector<RE::Actor*> cast{ actorA, actorB };
	std::shared_ptr<OSF::Registry::ContentRegistrySnapshot> registry;
	struct Calls
	{
		std::vector<std::string> order;
		std::string id, path, anchorSceneId;
		std::int32_t stage{};
		std::vector<RE::Actor*> actors;
		std::vector<std::string> roles, hud;
		SceneRuntime::AnchorOverride anchor;
		SceneRuntime::StartOverrides overrides;
		RE::TESObjectREFR* anchorRef{};
		std::optional<float> heading;
		bool anchorHud{}, rejectAnchor{};
		std::int32_t handle = 42;
		RE::Actor* speedActor{};
		float speed{};
		std::optional<OSF::Matchmaking::Candidate> pick;
		OSF::Matchmaking::AnchorMode matchMode{};
		OSF::Matchmaking::TagQuery query;
		OSF::Matchmaking::RoleConstraints constraints;
	} calls;

	void Reset(bool a_twoStages = true, bool a_furniture = false)
	{
		calls = {};
		registry = std::make_shared<OSF::Registry::ContentRegistrySnapshot>();
		OSF::Registry::NodeDef def;
		def.id = "demo";
		def.stages.resize(a_twoStages ? 2 : 1);
		if (a_furniture) def.anchorBaseForms.push_back(123);
		registry->nodes.emplace(def.id, std::move(def));
	}

	std::int32_t Started(std::string_view a_path, std::string_view a_id,
		const std::vector<RE::Actor*>& a_actors, const SceneRuntime::AnchorOverride& a_anchor,
		const SceneRuntime::StartOverrides& a_over, std::int32_t a_stage)
	{
		calls.order.emplace_back("start");
		calls.path = a_path; calls.id = a_id; calls.actors = a_actors;
		calls.anchor = a_anchor; calls.overrides = a_over; calls.stage = a_stage;
		return calls.handle;
	}
}

namespace OSF::Registry
{
	ContentRegistry& ContentRegistry::GetSingleton() { static ContentRegistry instance; return instance; }
	NodeRef ContentRegistry::Find(std::string_view a_id, const NodeRef&) const
	{
		NodeRef ref;
		if (const auto it = registry->nodes.find(std::string(a_id)); it != registry->nodes.end()) {
			ref.owner = registry;
			ref.value = &it->second;
		}
		return ref;
	}
}

namespace OSF::Scene
{
	SceneRuntime& SceneRuntime::GetSingleton() { static SceneRuntime instance; return instance; }
	std::int32_t SceneRuntime::Start(const Registry::NodeRef& a_def, std::int32_t a_stage,
		const std::vector<RE::Actor*>& a_actors, const AnchorOverride& a_anchor,
		const StartOverrides& a_over, const std::vector<std::string>* a_roles)
	{
		if (a_roles) {
			calls.roles = *a_roles;
			return Started("roles", a_def ? a_def->id : "", a_actors, a_anchor, a_over, a_stage);
		}
		return Started(a_anchor.set ? "anchored" : "positional", a_def ? a_def->id : "", a_actors, a_anchor, a_over, a_stage);
	}
	std::int32_t SceneRuntime::StartFromPlan(const std::vector<RE::Actor*>& a_actors, Animation::PlaybackPlan,
		std::int32_t a_stage, const AnchorOverride& a_anchor, const StartOverrides& a_over)
	{
		return Started("plan", "$adhoc", a_actors, a_anchor, a_over, a_stage);
	}
	SceneRuntime::AnchorOverride MakeAnchorAt(RE::TESObjectREFR* ref, std::optional<float> heading)
	{
		return ref ? SceneRuntime::AnchorOverride{ true, { 1, 2, 3 }, heading.value_or(0.75f) } : SceneRuntime::AnchorOverride{};
	}
	std::optional<SceneRuntime::AnchorOverride> ResolveSceneAnchor(std::string_view a_sceneId, RE::TESObjectREFR* a_ref,
		std::optional<float> a_heading, bool a_hud)
	{
		calls.order.emplace_back("anchor");
		calls.anchorSceneId = a_sceneId; calls.anchorRef = a_ref; calls.heading = a_heading; calls.anchorHud = a_hud;
		if (!a_ref || calls.rejectAnchor) return std::nullopt;
		return SceneRuntime::AnchorOverride{ true, { 11.0f, 22.0f, 33.0f }, a_heading.value_or(0.75f) };
	}
}

namespace OSF::Animation
{
	GraphManager& GraphManager::GetSingleton() { static GraphManager instance; return instance; }
	bool GraphManager::SetSpeed(RE::Actor* a_actor, float a_speed)
	{
		calls.order.emplace_back("speed"); calls.speedActor = a_actor; calls.speed = a_speed;
		return true;
	}
}

namespace OSF::Matchmaking
{
	std::optional<Candidate> Pick(const std::vector<RE::Actor*>&, const TagQuery& a_query,
		RE::TESObjectREFR* a_anchor, AnchorMode a_mode, const RoleConstraints& a_roles)
	{
		calls.order.emplace_back("match"); calls.anchorRef = a_anchor; calls.matchMode = a_mode; calls.query = a_query;
		calls.constraints = a_roles;
		return calls.pick;
	}
}

namespace OSF::UI::HudMessage
{
	void Error(std::string_view a_text) { calls.hud.emplace_back(a_text); }
}

int main()
{
	using namespace OSF::Scene;
	constexpr auto tag = "[Scene] launch test";
	Reset();
	Check(LaunchDef("missing", cast, {}, tag) == 0 && calls.order.empty(), "missing scenes never start");
	Check(LaunchDef("demo", {}, {}, tag) == 0 && calls.order.empty(), "empty casts never start");
	Check(LaunchDef("demo", { actorA, nullptr }, {}, tag) == 0 && calls.order.empty(), "null actors never reach the runtime");

	for (const auto stage : { 0, 1 }) {
		Reset();
		DefLaunchOptions opts;
		opts.stage = stage;
		Check(LaunchDef("demo", cast, opts, tag) == 42 && calls.path == "positional" && calls.actors == cast,
			"positional launch preserves cast order and handle");
		Check(calls.stage == stage, "stage selection happens before start; zero selects the first timeline segment");
	}
	Reset();
	DefLaunchOptions opts;
	opts.stage = 2;
	Check(LaunchDef("demo", cast, opts, tag) == 0 && calls.order.empty() && calls.hud.size() == 1,
		"Papyrus out-of-range stage refuses playback and reports the error");
	Reset();
	opts.invalidStage = InvalidStagePolicy::kUseEntry;
	opts.emitHud = false;
	Check(LaunchDef("demo", cast, opts, tag) == 42 && calls.stage == 0 && calls.hud.empty(),
		"native out-of-range stage preserves entry fallback without a HUD popup");
	for (const auto policy : { InvalidStagePolicy::kReject, InvalidStagePolicy::kUseEntry }) {
		Reset(false);
		opts.invalidStage = policy;
		Check(LaunchDef("demo", cast, opts, tag) == (policy == InvalidStagePolicy::kUseEntry ? 42 : 0), "single-stage nodes use the same bounds policy as longer timelines");
	}

	Reset();
	opts = {};
	opts.worldAnchor = { true, { 1, 2, 3 }, 0.5f };
	Check(LaunchDef("demo", cast, opts, tag) == 42 && calls.path == "anchored" && calls.anchor.pos.x == 1 &&
		calls.anchor.heading == 0.5f && calls.order == std::vector<std::string>{ "start" }, "free scenes accept explicit world coordinates");
	Reset(true, true);
	Check(LaunchDef("demo", cast, opts, tag) == 0 && calls.order == std::vector<std::string>{ "anchor" },
		"world coordinates cannot bypass a scene's furniture requirement");
	Reset(true, true);
	opts.anchorRef = furniture;
	opts.headingRad = 1.25f;
	opts.emitHud = false;
	Check(LaunchDef("demo", cast, opts, tag) == 42 && calls.anchorRef == furniture && calls.heading == 1.25f &&
		!calls.anchorHud && calls.anchor.pos.x == 11 && calls.anchor.heading == 1.25f,
		"reference resolution wins over world coordinates and forwards heading and HUD policy");
	Check(calls.overrides.anchorRef == furniture && calls.overrides.anchorBase.pos.x == 1 &&
		calls.overrides.anchorBase.heading == 1.25f, "runtime retains the un-offset reference base for handoff");
	Reset(true, true);
	calls.rejectAnchor = true;
	opts.speed = 2.0f;
	Check(LaunchDef("demo", cast, opts, tag) == 0 && calls.order == std::vector<std::string>{ "anchor" },
		"rejected furniture never starts or changes playback speed");

	Reset();
	opts = {};
	opts.stage = 1;
	opts.speed = 1.5f;

	opts.overrides.camera = "none";
	const std::vector<std::string> roles{ "second", "first" };
	Check(LaunchDef("demo", cast, opts, tag, &roles) == 42 && calls.path == "roles" && calls.roles == roles &&
		calls.actors == cast && calls.stage == 1 && calls.overrides.camera == "none",
		"named launch forwards names, cast, stage and overrides to the runtime's role binder");
	Check(calls.order == std::vector<std::string>{ "start" } && calls.overrides.speed == 1.5f,
		"native speed seeds the scene before entry playback and callbacks");
	Reset();
	calls.handle = 0;
	Check(LaunchDef("demo", cast, opts, tag) == 0 && calls.order == std::vector<std::string>{ "start" },
		"runtime start failure does not change an actor's speed");
	Reset();
	opts.speed = 1.0f;
	const std::vector<std::string> emptyRoles;
	Check(LaunchDef("demo", cast, opts, tag, &emptyRoles) == 42 && calls.path == "roles" && calls.roles.empty() &&
		calls.order == std::vector<std::string>{ "start" }, "empty named casts still reach role validation; default speed leaves authored speed alone");

	Reset();
	LaunchOpts papyrus;
	papyrus.stage = 1; papyrus.speed = 2; papyrus.blendIn = 3; papyrus.anchor = furniture; papyrus.headingDeg = 90;
	papyrus.playerInputLockMode = 1; papyrus.sceneControlsMode = 0;
	papyrus.fadeMode = 1; papyrus.followActorMode = 1; papyrus.camera = "none"; papyrus.loopScale = 2;
	const auto launch = MakeDefLaunchOptions(papyrus);
	Check(LaunchDef("demo", cast, launch, tag) == 42 && calls.stage == 1 &&
		calls.order == std::vector<std::string>{ "anchor", "start" } && calls.overrides.speed == 2,
		"Papyrus registered starts honor speed and the requested stage");
	Check(calls.heading && std::abs(*calls.heading - 90 * OSF::Util::kDegToRadF) < 0.0001f && calls.anchorHud &&
		calls.overrides.playerInputLock == true && calls.overrides.sceneControls == false &&
		calls.overrides.fade == true && calls.overrides.worldPlacement == OSF::Animation::WorldPlacementMode::kFollowActor &&
		calls.overrides.camera == "none" && calls.overrides.loopScale == 2,
		"Papyrus options preserve units, tri-states, placement, camera and loop scaling");

	Reset();
	Check(LaunchMatched(cast, {}, papyrus, tag) == 0 && calls.order == std::vector<std::string>{ "match" },
		"no matchmaking result cannot start a scene");
	Reset();
	calls.pick = OSF::Matchmaking::Candidate{ "demo", 0, 1, { 1, 0 } };
	OSF::Matchmaking::TagQuery query{ { "all" }, { "any" }, { "none" } };
	Check(LaunchMatched(cast, query, papyrus, tag, OSF::Matchmaking::AnchorMode::kRequire) == 42 &&
		calls.actors == std::vector<RE::Actor*>{ actorB, actorA } && calls.stage == 0 &&
		calls.order == std::vector<std::string>{ "match", "anchor", "start" } && calls.overrides.speed == 2,
		"matchmade starts preserve picked cast order and authored entry and honor launch speed");
	Check(calls.matchMode == OSF::Matchmaking::AnchorMode::kRequire && calls.anchorRef == furniture &&
		calls.query.allOf == query.allOf && calls.query.anyOf == query.anyOf && calls.query.noneOf == query.noneOf,
		"matchmade starts preserve furniture and tag filters");
	Check(calls.constraints.empty(), "Papyrus tag starts stay unconstrained");

	Reset();
	calls.pick = OSF::Matchmaking::Candidate{ "demo", 0, 1, { 1, 0 } };
	DefLaunchOptions native;
	native.emitHud = false;
	native.stage = 1;
	native.anchorRef = furniture;
	const OSF::Matchmaking::RoleConstraints constraints{ "", "top" };
	Check(LaunchMatched(cast, query, constraints, native, tag) == 42 && calls.constraints == constraints &&
		calls.anchorRef == furniture && calls.matchMode == OSF::Matchmaking::AnchorMode::kAllow &&
		calls.actors == std::vector<RE::Actor*>{ actorB, actorA } && calls.stage == 0 && !calls.anchorHud,
		"query starts forward role constraints and the anchor, keep the authored entry and follow the HUD policy");
	Reset();
	Check(LaunchMatched(cast, query, constraints, native, tag) == 0 && calls.hud.empty(),
		"a native query start without a match stays silent");
	Reset();
	Check(LaunchMatched(cast, query, { "top" }, native, tag) == 0 && calls.order.empty(),
		"constraints that do not cover the cast are refused before matchmaking");

	{
		using namespace OSF::API;
		std::string error;
		const char* all[] = { "adult", "", nullptr, "mf" };
		const char* none[] = { "noncon" };
		const char* queryRoles[] = { nullptr, "top" };
		OSFSceneQuery q;
		q.allOf = all; q.allOfCount = 4; q.noneOf = none; q.noneOfCount = 1; q.roles = queryRoles; q.roleCount = 2;
		auto in = ReadSceneQuery(q, 2, error);
		Check(in && in->tags.allOf == std::vector<std::string>{ "adult", "mf" } && in->tags.anyOf.empty() &&
			in->tags.noneOf == std::vector<std::string>{ "noncon" } && in->roles == std::vector<std::string>{ "", "top" } &&
			in->mode == OSF::Matchmaking::AnchorMode::kAllow && !in->anchor,
			"native queries skip empty tags but keep empty role slots aligned with the cast");
		Check(!ReadSceneQuery(q, 3, error), "role constraints must cover the cast");
		auto bad = q; bad.anyOfCount = 1;
		Check(!ReadSceneQuery(bad, 2, error), "a count without an array is malformed");
		bad = q; bad.size = 8;
		Check(!ReadSceneQuery(bad, 2, error), "undersized queries are rejected");
		bad = q; bad.requireAnchor = 1;
		Check(!ReadSceneQuery(bad, 2, error), "requiring an anchor needs one");
		bad.anchor = furniture;
		in = ReadSceneQuery(bad, 2, error);
		Check(in && in->anchor == furniture && in->mode == OSF::Matchmaking::AnchorMode::kRequire, "requireAnchor selects the require mode");

		OSFSceneMatch out;
		out.roleIndex[5] = 9;
		Check(WriteSceneMatch({ "pack.scene", 0, 1, { 1, 0 } }, { "bottom", "top" }, out, error) &&
			out.size == sizeof(OSFSceneMatch) && out.actorCount == 2 && std::string(out.nodeId) == "pack.scene" &&
			out.roleIndex[0] == 1 && out.roleIndex[1] == 0 && std::string(out.roles[0]) == "top" &&
			std::string(out.roles[1]) == "bottom" && out.roleIndex[5] == 0,
			"matches report each caller actor's role index and name, clearing stale slots");
		Check(!WriteSceneMatch({ std::string(256, 'x'), 0, 1, { 0 } }, { "a" }, out, error) &&
			!WriteSceneMatch({ "s", 0, 1, { 0, 0 } }, { "a", "b" }, out, error) &&
			!WriteSceneMatch({ "s", 0, 1, { 0 } }, { std::string(64, 'r') }, out, error),
			"unrepresentable ids, bindings or role names fail instead of truncating");
	}
	Reset();
	DefLaunchOptions direct;
	direct.stage = -1;
	Check(!LaunchDef("demo", cast, direct, tag) && calls.order.empty(), "negative stage is rejected before dispatch");
	direct.stage = 1;
	Check(LaunchDef("demo", cast, direct, tag) == 42 && calls.stage == 1 && calls.id == "demo",
		"the global node address and local timeline segment are forwarded independently");
	calls.order.clear();
	Check(!LaunchDef("missing", cast, direct, tag) && calls.order.empty(), "unknown global node never falls back");
	Reset(false);
	auto& legacy = registry->nodes.at("demo");
	legacy.legacyScene = "demo";
	legacy.legacyStages = std::make_shared<const std::vector<std::string>>(std::initializer_list<std::string>{ "demo", "compat/second", "compat/third" });
	DefLaunchOptions old;
	old.stage = 2;
	Check(LaunchDef("demo", cast, old, tag) == 42 && calls.stage == 2, "legacy stage indices address the container map, not the one-segment entry");
	{
		OSF::Registry::NodeDef third;
		third.id = "compat/third";
		third.stages.resize(1);
		third.anchorBaseForms.push_back(456);
		registry->nodes.emplace(third.id, std::move(third));
		calls = {};
		Check(LaunchDef("demo", cast, old, tag) == 0 && calls.anchorSceneId == "compat/third",
			"direct launch at a later legacy stage checks that stage's anchor requirement instead of entry");
		calls = {};
		old.anchorRef = furniture;
		Check(LaunchDef("demo", cast, old, tag) == 42 && calls.anchorSceneId == "compat/third" && calls.stage == 2,
			"direct launch at a later legacy stage resolves furniture offset against the requested stage node");
		old.anchorRef = nullptr;
		registry->nodes.erase("compat/third");
	}
	old.stage = 3;
	Check(!LaunchDef("demo", cast, old, tag), "Papyrus legacy out-of-range positive stage fails");
	old.invalidStage = InvalidStagePolicy::kUseEntry;
	Check(LaunchDef("demo", cast, old, tag) == 42 && calls.stage == 0, "native legacy out-of-range stage falls back to authored entry");
	old.stage = -1;
	old.invalidStage = InvalidStagePolicy::kReject;
	Check(LaunchDef("demo", cast, old, tag) == 42 && calls.stage == 0, "legacy nonpositive stage retains published entry semantics");
	legacy.legacyStages.reset();
	old.stage = 99;
	Check(LaunchDef("demo", cast, old, tag) == 42 && calls.stage == 0, "legacy graphs without linearStages ignore the starting index");
	{
		LaunchOpts badHeading;
		badHeading.headingDeg = std::numeric_limits<float>::quiet_NaN();
		Check(!OptHeadingRad(badHeading).has_value(), "NaN headingDeg is rejected as unset");
		badHeading.headingDeg = std::numeric_limits<float>::infinity();
		Check(!OptHeadingRad(badHeading).has_value(), "Inf headingDeg is rejected as unset");
	}
	return OSF::Test::Finish("scene launcher");
}
