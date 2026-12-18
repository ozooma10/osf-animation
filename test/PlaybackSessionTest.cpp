// Exercise the production shared-clock transport without actors, hooks or a running game.
#include "API/ContactLandmarkResolver.h"
#include "Animation/AnimationHooks.h"
#include "Animation/ClipContact.h"
#include "Animation/FootPlant.h"
#include "Animation/HandDigit.h"
#include "Animation/Scene.h"
#include "Animation/SegmentAim.h"
#include "Animation/WornSurface.h"
#include "Check.h"
#include "Scene/AlignmentState.h"
#include "Scene/ContactAlignment.h"
#include "Scene/ContactSegment.h"
#include "Scene/SceneFoundation.h"
#include "Util/PrimaryVtable.h"
#include "Util/OptionalRelocation.h"

extern "C" bool __cdecl OSF_RegisterContactLandmarkResolverV1(OSF::API::ContactLandmarkResolverV1);
#include "Animation/ClipPoseFilter.h"

extern "C" bool __cdecl OSF_RegisterClipPoseV1(const char*, const char* const*, std::uint32_t, OSF::API::ClipPoseCallbackV1);
#include "Matchmaking/RoleBinding.h"
#include "Preparation/Coordinator.h"

#include "ozz/animation/offline/animation_builder.h"
#include "ozz/animation/offline/raw_animation.h"
#include "ozz/animation/offline/raw_skeleton.h"
#include "ozz/animation/offline/skeleton_builder.h"

#include <array>
#include <cmath>
#include <functional>
#include <latch>
#include <limits>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

namespace
{
	using namespace OSF::Animation;
	using OSF::Test::Check;
	using Stage = PlaybackSession::SegmentData;
	using Hits = std::vector<std::pair<std::uint8_t, std::string>>;

	PlaybackSession::ParticipantSlot DecodedClip(float duration)
	{
		ozz::animation::offline::RawSkeleton rawSkeleton;
		rawSkeleton.roots.resize(1);
		rawSkeleton.roots.front().name = "root";
		auto skeleton = std::make_shared<OzzSkeleton>();
		skeleton->data = ozz::animation::offline::SkeletonBuilder{}(rawSkeleton);
		ozz::animation::offline::RawAnimation rawAnimation;
		rawAnimation.duration = duration;
		rawAnimation.tracks.resize(1);
		auto animation = std::make_shared<OzzAnimation>();
		animation->data = ozz::animation::offline::AnimationBuilder{}(rawAnimation);
		return { std::move(skeleton), std::move(animation), {} };
	}

	Stage Segment(float a_duration, int a_loops = 0, float a_timer = 0)
	{
		Stage stage;
		stage.duration = a_duration;
		stage.loops = a_loops;
		stage.timer = a_timer;
		return stage;
	}
	Hits Drain(PlaybackSession& a_session)
	{
		std::vector<FiredMark> fired;
		a_session.DrainFiredMarks(fired);
		Hits hits;
		for (const auto& mark : fired) hits.emplace_back(mark.lane, mark.token);
		return hits;
	}
	void Near(float a_value, float a_expected, std::string_view a_label)
	{
		Check(std::isfinite(a_value) && std::abs(a_value - a_expected) < 0.0001f, a_label);
	}
	void Run(std::string_view a_name, const std::function<void()>& a_test)
	{
		std::cout << "playback session: " << a_name << '\n';
		try {
			a_test();
		} catch (const std::exception& error) {
			Check(false, std::string(a_name) + " threw: " + error.what());
		}
	}
}

int main()
{
	{
		const std::array<std::uint32_t, 4> dense{ 0, 0x10, 0, 0x30 };
		const std::array<REL::IDDB::MAPPING, 2> sorted{{ { 1, 0x10 }, { 3, 0x30 } }};
		Check(OSF::Util::FindMappedOffset(3, dense, {}) == 0x30 && OSF::Util::FindMappedOffset(3, {}, sorted) == 0x30,
			"optional relocation accepts an exact ID in each supported table format");
		for (auto missing : { 0u, 2u, 4u, UINT32_MAX }) {
			Check(!OSF::Util::FindMappedOffset(missing, dense, {}) && !OSF::Util::FindMappedOffset(missing, {}, sorted),
				"missing optional relocation neither aliases a neighbor nor reads past the table");
		}
	}
	Run("foot planting retains ankle position, limb lengths and foot orientation under a scaled, rotated parent", [] {
		namespace F = OSF::Animation::FootPlant;
		using F::Float3;
		using F::Quaternion;
		F::Transform actor{Quaternion::FromAxisAngle(Float3::z_axis(), 1.08f), {19, 42, 3}, 1.05f};
		F::Transform thigh{Quaternion::FromAxisAngle(Float3::x_axis(), 0.16f), {0.2f, 0.1f, 0.9f}, 1.02f};
		F::Transform calf{Quaternion::FromAxisAngle(Float3::x_axis(), -0.36f), {0, 0, -0.48f}, 0.98f};
		F::Transform foot{Quaternion::FromAxisAngle(Float3::y_axis(), 0.25f), {0, 0, -0.43f}, 1};
		const auto beforeKnee = F::Compose(thigh, calf);
		const auto beforeAnkle = F::Compose(beforeKnee, foot);
		const Float3 shift{0.04f, 0.06f, -0.16f};
		const auto planted = F::Solve(thigh, calf, foot, actor.InverseDirection(-shift), Float3::y_axis());
		Check(planted.has_value(), "bent limb solves");
		if (!planted) return;
		const auto checkLengthsAndOrientation = [&](const F::Transform& knee, const F::Transform& ankle) {
			Near(Length(knee.position - thigh.position), Length(beforeKnee.position - thigh.position), "upper leg length unchanged");
			Near(Length(ankle.position - knee.position), Length(beforeAnkle.position - beforeKnee.position), "lower leg length unchanged");
			Near(Length(TransformVector(ankle.rotation, Float3::x_axis()) -
				TransformVector(beforeAnkle.rotation, Float3::x_axis())), 0, "ankle X orientation preserved");
			Near(Length(TransformVector(ankle.rotation, Float3::z_axis()) -
				TransformVector(beforeAnkle.rotation, Float3::z_axis())), 0, "ankle Z orientation preserved");
		};
		const auto apply = [&](const F::Result& result) {
			auto solvedThigh = thigh, solvedCalf = calf, solvedFoot = foot;
			solvedThigh.rotation = result.rotations[0];
			solvedCalf.rotation = result.rotations[1];
			solvedFoot.rotation = result.rotations[2];
			const auto knee = F::Compose(solvedThigh, solvedCalf);
			const auto ankle = F::Compose(knee, solvedFoot);
			checkLengthsAndOrientation(knee, ankle);
			return ankle;
		};
		const auto afterAnkle = apply(*planted);
		Near(Length(actor.Point(afterAnkle.position) + shift - actor.Point(beforeAnkle.position)), 0,
			"world-space planted foot retains its authored target after actor translation in three axes");
		const auto far = F::Solve(thigh, calf, foot, {0, 0, -4}, Float3::y_axis());
		Check(far.has_value(), "unreachable ankle still has bounded result");
		if (far) Near(Length(apply(*far).position - thigh.position),
			Length(beforeKnee.position - thigh.position) + Length(beforeAnkle.position - beforeKnee.position),
			"unreachable leg extends only to sum of original links");
		Check(!F::Solve(thigh, calf, foot, Float3::zero(), Float3::y_axis()), "zero correction writes no foot pose");
		foot.position = Float3::zero();
		Check(!F::Solve(thigh, calf, foot, shift, Float3::y_axis()), "zero-length calf leaves existing pose intact");
	});

	Run("foot planting rejects invalid actor transforms and uses a forward bending pole for straight legs", [] {
		namespace F = OSF::Animation::FootPlant;
		RE::NiTransform slot;
		slot.MakeIdentity();
		Check(F::Read(slot).has_value(), "identity rig slot is accepted");
		slot.rotate.entry[0].x = -1;
		Check(!F::Read(slot), "reflected base is rejected");
		slot.MakeIdentity();
		slot.scale = std::numeric_limits<float>::quiet_NaN();
		Check(!F::Read(slot), "invalid scale cannot reach IK");
		const F::Transform thigh{}, calf{F::Quaternion::identity(), {0, 0, -0.5f}, 1};
		const auto solved = F::Solve(thigh, calf, calf, {0, 0, 0.15f}, F::Float3::y_axis());
		Check(solved.has_value(), "straightened legs can bend at a specified forward pole");
		Check(!F::Solve(thigh, calf, calf, {0, 1, 1}, F::Float3::y_axis()),
			"collinear target and sole available pole conservatively preserve the authored chain");
		if (solved) Check(TransformVector(solved->rotations[0], calf.position).y > 0.2f,
			"knee bends forward from the singular source pose");
	});
	Run("resource preparation precedes effects and survives pending readiness without reloading", [] {
		using namespace OSF::Preparation;
		for (bool missing : { false, true }) {
			PlaybackPlan plan;
			plan.stages.resize(2);
			plan.stages[0].files = { "first.glb" };
			plan.stages[0].animIds = { "clip-a" };
			plan.stages[0].loops = 1;
			plan.stages[1].files = { "last.glb" };
			plan.stages[1].hold = 1.0f;
			auto first = DecodedClip(1.0f), last = DecodedClip(2.0f);
			const auto* expectedFirst = first.anim.get();
			const auto* expectedLast = last.anim.get();
			const std::weak_ptr<const OzzAnimation> firstLifetime = first.anim;
			int loads = 0, effects = 0, guards = 0, commits = 0, readyCalls = 0;
			Outcome outcome = Outcome::Failed;
			PlaybackSession session;
			Coordinator coordinator{ [] { return 0; } };
			coordinator.Register({ 0, 100,
				[&](const Context&, Phase phase) {
					if (phase == Phase::Ready && ++readyCalls == 1) return Decision::Pending;
					return Decision::Approve;
				}, [](const Context&, Outcome) {},
				[&](const Context&) { CHECK(loads == 2 && effects == 1); ++guards; return true; },
				[&](const Context&) { --guards; } });
			Context context; context.scene = 1; context.actors = { 14 };
			coordinator.Begin(context, { [] { return true; }, [&] {
				auto stages = PreparePlaybackStages(plan, 1, [&](const AnimationClipSpec& spec)
					-> std::optional<PlaybackSession::ParticipantSlot> {
					CHECK(!effects && !guards && !commits);
					++loads;
					if (spec.resourcePath == "first.glb") {
						CHECK(spec.animationId == "clip-a");
						return first;
					}
					CHECK(spec.resourcePath == "last.glb" && spec.animationId.empty());
					return missing ? std::nullopt : std::optional{ last };
				});
				if (!stages) return false;
				session.stages = std::move(*stages);
				return true;
			}, [&] { ++effects; return true; }, [] { return Decision::Approve; }, [&] {
				CHECK(guards == 1 && loads == 2 && effects == 1);
				++commits;
				return session.SetSegment(0);
			}, [&](Outcome result, bool applied) { outcome = result; CHECK(applied == !missing); } });
			coordinator.Tick();
			// Loading has finished before any pending provider Ready callback. The session
			// owns the decoded assets even if the loader drops its references meanwhile.
			first = {}; last = {};
			if (missing) {
				CHECK(outcome == Outcome::Vetoed && !effects && !commits && !coordinator.PendingCount());
				CHECK(session.stages.empty());
				CHECK(firstLifetime.expired()); // partial preparation released its loaded resources
			} else {
				CHECK(coordinator.PendingCount() == 1 && !commits && !guards);
				coordinator.Tick();
				CHECK(outcome == Outcome::Committed && commits == 1 && !guards && loads == 2);
				CHECK(!firstLifetime.expired());
				CHECK(session.stages[0].participants[0].anim.get() == expectedFirst);
				CHECK(session.stages[1].participants[0].anim.get() == expectedLast);
				CHECK(session.stages[0].participants[0].file == "first.glb");
				CHECK(session.Advance(&session, 1.0f).stage == 1);
				Near(session.GetPlaybackSnapshot().time, 2.0f, "prepared second stage retains authored hold and duration");
				CHECK(loads == 2); // no loader participates in publication or later stage switches
			}
		}
	});
	Run("resource preparation refuses incomplete decoded assets", [] {
		PlaybackPlan plan; plan.stages.resize(1); plan.stages[0].files = { "broken.glb" };
		CHECK(!PreparePlaybackStages(plan, 1, [](const AnimationClipSpec&) {
			return std::optional{ PlaybackSession::ParticipantSlot{} };
		}));
	});
	Run("resource preparation shares exact clip requests only within one attempt", [] {
		PlaybackPlan plan; plan.stages.resize(3);
		for (auto& stage : plan.stages) stage.files = { "shared.glb" };
		plan.stages[0].animIds = plan.stages[1].animIds = { "first" };
		plan.stages[2].animIds = { "second" };
		int loads = 0;
		const auto loader = [&](const AnimationClipSpec& spec) -> std::optional<PlaybackSession::ParticipantSlot> {
			++loads;
			CHECK(spec.resourcePath == "shared.glb");
			return DecodedClip(spec.animationId == "first" ? 1.0f : 2.0f);
		};
		auto stages = PreparePlaybackStages(plan, 1, loader);
		CHECK(stages && loads == 2);
		if (!stages) return;
		CHECK((*stages)[0].participants[0].anim == (*stages)[1].participants[0].anim);
		CHECK((*stages)[0].participants[0].skeleton == (*stages)[1].participants[0].skeleton);
		CHECK((*stages)[0].participants[0].anim != (*stages)[2].participants[0].anim);
		Near((*stages)[2].duration, 2.0f, "different animation ID preserves its own decoded clip");
		const auto nextAttempt = PreparePlaybackStages(plan, 1, loader);
		CHECK(nextAttempt && loads == 4);
		if (nextAttempt)
			CHECK((*nextAttempt)[0].participants[0].anim != (*stages)[0].participants[0].anim);
	});
	Run("manual progression keeps looping and preserves cue identity", [] {
		PlaybackSession s;
		auto st = Segment(1.0f, 2, 2.0f);
		st.marks = {{.fraction = 0.25f, .everyLoop = true, .token = "repeat"},
			{.fraction = 0.5f, .token = "once"}};
		s.stages = {st};
		s.SetSegment(0);
		Check(s.SetAutoAdvance(false), "manual mode accepted");
		s.Advance(&s, 5.75f);
		Check(!s.ended && !s.GetPlaybackSnapshot().stage, "manual ignores both timer and loop budget");
		Near(s.GetPlaybackSnapshot().time, 0.75f, "manual keeps sampling rather than freezing");
		const auto marks = Drain(s);
		Check(marks.size() == 7, "six repeating cues and one one-shot cue during manual loops");
		Check(s.SetAutoAdvance(true), "auto resumes");
		s.Advance(&s, 0.5f);
		Check(!s.ended, "time spent in manual does not immediately complete auto");
		const auto resumed = Drain(s);
		Check(std::ranges::none_of(resumed, [](const auto& h) { return h.second == "once"; }), "resuming never replays one-shot cues");
		s.Advance(&s, 1.0f);
		Check(s.ended && !s.SetAutoAdvance(false), "auto completes and late manual commands cannot revive playback");
	});
	Run("manual can be enabled again without changing clip phase", [] {
		PlaybackSession s;
		s.stages = {Segment(1.0f, 1)};
		s.SetSegment(0);
		s.Advance(&s, 0.5f);
		s.SetAutoAdvance(false);
		s.Advance(&s, 2.0f);
		Near(s.GetPlaybackSnapshot().time, 0.5f, "Auto to Manual preserves phase");
		Check(!s.ended, "Auto to Manual prevents completion");
		s.speed.store(0.0f);
		s.Advance(&s, 10.0f);
		Near(s.GetPlaybackSnapshot().time, 0.5f, "pause remains distinct from manual");
	});
	Run("handoff role permutations and eligibility", [] {
		int a = 1, b = 2;
		const std::vector<std::string> names{ "first", "second" };
		std::vector<int*> result;
		std::string error;
		const auto accepts = [](std::size_t, int*) { return true; };
		const auto bind = [&](std::vector<int*> cast, std::vector<std::string> roles) {
			return OSF::Matchmaking::BindRoleNames(names, cast, roles, result, error, accepts);
		};
		Check(bind({ &a, &b }, {}) && result == std::vector<int*>{ &a, &b }, "unnamed binding preserves roster order");
		Check(bind({ &a, &b }, { "SECOND", "first" }) && result == std::vector<int*>{ &b, &a }, "named handoff permutes the same cast");
		Check(!bind({ &a, &b }, { "first", "first" }), "duplicate roles refused");
		Check(!bind({ &a, &b }, { "first", "missing" }), "unknown roles refused");
		Check(!bind({ &a }, {}) && !bind({ &a, &b }, { "first" }), "incomplete cast or roles refused");
		Check(!bind({ &a, &a }, {}) && !bind({ &a, nullptr }, {}), "duplicate or null actors refused");
		Check(!OSF::Matchmaking::BindRoleNames(names, std::vector<int*>{ &a, &b }, {}, result, error,
			[](std::size_t role, int*) { return role == 0; }), "new role filters are enforced before handoff");
	});
	Run("matchmaking role constraints and binding inversion", [] {
		using namespace OSF::Matchmaking;
		Check(RoleNameMatches("", "top") && RoleNameMatches("", "") && RoleNameMatches("TOP", "top") &&
			!RoleNameMatches("top", "bottom") && !RoleNameMatches("top", ""), "empty constraints accept any role; names compare case-insensitively");
		Check(RoleConstraintsFit({}, 2) && RoleConstraintsFit({ "", "top" }, 2) && !RoleConstraintsFit({ "top" }, 2),
			"constraints are absent or one per actor");
		const std::vector<std::string> declared{ "bottom", "top" };
		const auto order = [&](const RoleConstraints& a_roles, auto a_filter) {
			return FindRoleOrder(declared.size(), [&](std::size_t role, std::size_t actor) {
				return (a_roles.empty() || RoleNameMatches(a_roles[actor], declared[role])) && a_filter(role, actor);
			});
		};
		const auto any = [](std::size_t, std::size_t) { return true; };
		Check(order({}, any) == std::vector<std::size_t>{ 0, 1 }, "unconstrained binding keeps cast order");
		Check(order({ "top", "" }, any) == std::vector<std::size_t>{ 1, 0 }, "a constrained actor moves to its named role");
		Check(!order({ "top", "top" }, any) && !order({ "missing", "" }, any), "conflicting or unknown constraints never fit");
		Check(!order({ "top", "" }, [](std::size_t role, std::size_t actor) { return role == actor; }),
			"constraints never override role filters");
		Check(RoleOfActor({ 1, 0, 2 }, 3) == std::vector<std::size_t>{ 1, 0, 2 } && RoleOfActor({ 2, 0, 1 }, 3) == std::vector<std::size_t>{ 1, 2, 0 },
			"binding inversion maps each actor to its role");
		Check(RoleOfActor({ 0, 0 }, 2).empty() && RoleOfActor({ 0, 2 }, 2).empty() && RoleOfActor({ 0 }, 2).empty(),
			"inversion rejects anything but a permutation");
		Check(RoleNamesUnique({ "top", "bottom", "" }) && !RoleNamesUnique({ "", "" }) && !RoleNamesUnique({ "Top", "top" }),
			"one anonymous role binds by name; repeated names are ambiguous");
	});
	Run("role matching preserves cast order without factorial searches", [] {
		using OSF::Matchmaking::FindRoleOrder;
		for (unsigned mask = 0; mask < (1u << 9); ++mask) {
			const auto compatible = [mask](std::size_t role, std::size_t actor) {
				return (mask & (1u << (role * 3 + actor))) != 0;
			};
			std::vector<std::size_t> order{ 0, 1, 2 };
			std::optional<std::vector<std::size_t>> expected;
			do {
				if (compatible(0, order[0]) && compatible(1, order[1]) && compatible(2, order[2])) {
					expected = order;
					break;
				}
			} while (std::next_permutation(order.begin(), order.end()));
			Check(FindRoleOrder(3, compatible) == expected, "all three-role matrices match the permutation oracle");
		}
		std::size_t probes = 0;
		const auto impossible = FindRoleOrder(8, [&](std::size_t role, std::size_t actor) {
			++probes;
			return role < 6 || actor == 7;  // Both final roles require the same actor.
		});
		Check(!impossible && probes <= 8 * 8 * 8 + 8, "conflicting eight-role cast is rejected within cubic work");
	});
	Run("handoff anchor offsets compose from the original base", [] {
		const OSF::Scene::WorldAnchor base{ true, { 100, 200, 300 }, 0 };
		const auto first = OSF::Scene::ComposeSceneAnchor(base, { 50, 0, 0, 0.5f });
		const auto second = OSF::Scene::ComposeSceneAnchor(base, { 10, 0, 0, 0.25f });
		Near(first.pos.x, 150, "old scene offset");
		Near(second.pos.x, 110, "new scene offset does not accumulate old placement");
		Near(second.heading, 0.25f, "new heading does not accumulate old heading");
	});
	Run("furniture offsets follow Starfield's native yaw basis", [] {
		// Live rig composition maps model +Y to world +X at +90 degrees. In particular,
		// the GE ShipLadder root correction is +1 local Y, not +1 world Y.
		struct Case { float degrees, x, y; };
		constexpr std::array cases{
			Case{ 0, 100, 201 }, Case{ 90, 101, 200 }, Case{ 180, 100, 199 },
			Case{ 270, 99, 200 }, Case{ -90, 99, 200 }
		};
		for (const auto& expected : cases) {
			const OSF::Scene::WorldAnchor base{ true, { 100, 200, 300 }, expected.degrees * OSF::Util::kDegToRadF };
			const auto anchor = OSF::Scene::ComposeSceneAnchor(base, { 0, 1, 0, 0 });
			Near(anchor.pos.x, expected.x, "ladder offset rotates with furniture X");
			Near(anchor.pos.y, expected.y, "ladder offset rotates with furniture Y");
			Near(anchor.pos.z, 300, "ladder correction keeps furniture height");
			Near(anchor.heading, base.heading, "ladder correction keeps furniture heading");
		}
		const OSF::Scene::WorldAnchor quarterTurn{ true, { 100, 200, 300 }, 90 * OSF::Util::kDegToRadF };
		const auto anchor = OSF::Scene::ComposeSceneAnchor(quarterTurn, { 2, 3, 4, 90 * OSF::Util::kDegToRadF });
		Near(anchor.pos.x, 103, "offset uses original furniture heading before heading correction");
		Near(anchor.pos.y, 198, "local X uses the same native basis as local Y");
		Near(anchor.pos.z, 304, "local Z remains world up");
		Near(anchor.heading, 180 * OSF::Util::kDegToRadF, "relative facing is applied once");
		const auto participant = PlacementToWorld(anchor.pos, anchor.heading, { 0, 0.5f, 0, 0 });
		Near(participant.x, 103, "participant offset composes from corrected anchor X");
		Near(participant.y, 197.5f, "participant offset follows corrected heading");
	});
	Run("placement agrees with captured in-game rig composition", [] {
		// Starfield 1.16.244, Key frame 614, yaw 2.400000095. Values captured through
		// read-only process access: actor pin, COM local slot, and composed COM world slot.
		// An independent engine result catches a sign error that cardinal tests alone
		// can accidentally encode as the expected convention.
		const RE::NiPoint3 anchor{ -474.822814941f, 2142.642578125f, 7.446841717f };
		const auto actual = PlacementToWorld(anchor, 2.400000095f,
			{ -0.113525391f, 0.077636719f, 1.063476563f, 0 });
		Check(std::abs(actual.x - -474.686584473f) < 0.0005f &&
			std::abs(actual.y - 2142.662109375f) < 0.0005f &&
			std::abs(actual.z - 8.510310173f) < 0.0005f,
			"local placement follows the rendered COM within one millimeter");
	});
	Run("prepared contact windows follow annotated anchored stages", [] {
		PlaybackPlan plan;
		plan.stages.resize(2);
		for (auto& stage : plan.stages) stage.files = { "a.glb", "b.glb" };
		auto& spec = plan.stages[0].contactAlignment.emplace();
		spec.reference.bone = "Head";
		spec.moving.role = 1;
		spec.moving.bone = "Head";
		spec.start = 0.25f;
		spec.maxDistance = 1.5f;
		const auto clip = DecodedClip(1);
		const auto loader = [&](const AnimationClipSpec&) { return std::optional{ clip }; };
		auto stages = PreparePlaybackStages(plan, 2, loader);
		Check(stages && stages->size() == 2 && (*stages)[0].contactAlignment &&
			(*stages)[0].contactAlignment->moving.role == 1 && (*stages)[0].contactAlignment->start == 0.25f &&
			(*stages)[0].contactAlignment->maxDistance == 1.5f && !(*stages)[1].contactAlignment,
			"prepared playback retains stage-local settings and clears them on an unannotated stage");
		plan.SetWorldPlacementMode(WorldPlacementMode::kFollowActor);
		stages = PreparePlaybackStages(plan, 2, loader);
		Check(stages && !(*stages)[0].contactAlignment, "follow-actor placement leaves live actors in control of their positions");
	});
	Run("prepared playback inherits plan preserveBones and honors per-stage overrides", [] {
		PlaybackPlan plan;
		plan.preserveBones = { { "L_Nipple" }, { "C_GenitalsRoot", "L_Nipple" } };
		plan.stages.resize(3);
		for (auto& stage : plan.stages) stage.files = { "a.glb", "b.glb" };
		plan.stages[1].preserveBones = { { "L_Nipple" }, { "L_Nipple" } };
		plan.stages[2].preserveBones = { {}, {} };
		const auto clip = DecodedClip(1);
		const auto stages = PreparePlaybackStages(plan, 2, [&](const AnimationClipSpec&) { return std::optional{ clip }; });
		Check(stages && stages->size() == 3 &&
			(*stages)[0].preserveBones == plan.preserveBones &&
			(*stages)[1].preserveBones[1] == std::vector<std::string>{ "L_Nipple" } &&
			(*stages)[2].preserveBones[0].empty() && (*stages)[2].preserveBones[1].empty(),
			"stages inherit plan preserveBones when unset and replace them (including clearing) when overridden");
	});
	Run("paired clip points use source parents, motion and authored clockwise placement", [] {
		using namespace ozz::math;
		std::array local{
			Float4x4::Translation(simd_float4::Load(4, 1, 2, 1)),
			Float4x4::Translation(simd_float4::Load(0, 3, 0, 1)) * Float4x4::Scaling(simd_float4::Load(2, 2, 2, 1))};
		std::array<std::int16_t, 2> parents{-1, 0};
		const ParticipantPlacement placement{10, 20, 1, 90 * OSF::Util::kDegToRadF};
		const auto point = ClipContactPoint(local, parents, 1, {2, 0, 0}, placement);
		if (Check(point.has_value(), "source joint resolved")) {
			Near(point->x, 14, "source point rotates into anchor x");
			Near(point->y, 12, "source point includes parent position and scale");
			Near(point->z, 3, "authored vertical placement is included");
		}
		local[0] = Float4x4::Translation(simd_float4::Load(4, 1.25f, 2, 1));
		const auto next = ClipContactPoint(local, parents, 1, {2, 0, 0}, placement);
		if (point && Check(next.has_value(), "next source pose sampled")) Near(next->x - point->x, 0.25f, "authored relative motion survives the solve");
		Check(!ClipContactPoint(local, parents, -1, {}, {}), "absent canonical bone refuses target");
		parents[1] = 1;
		Check(!ClipContactPoint(local, parents, 1, {}, {}), "invalid source ancestry refuses target");
	});

	Run("hand pads find the outermost garment triangle", [] {
		SurfacePatch patch;
		patch.triangles = { { 0, 1, 2 }, { 3, 5, 4 }, { 0, 0, 1 } };
		const std::array<RE::NiPoint3, 6> points{ { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, .2f }, { 1, 0, .3f }, { 0, 1, .4f } } };
		const auto                        depth = patch.OuterDepth(points, .25f, .25f);
		Check(depth.has_value(), "a hand pad can rest on a folded garment");
		if (depth)
			Near(*depth, .275f, "outermost sloping triangle sets pad clearance in either winding");
		Check(!patch.OuterDepth(points, .9f, .9f), "an off-sleeve pad has no contact");
		// A digit beside the sleeve measures to its nearest edge, not to whatever lies below.
		const auto beside = patch.Distance(points, { -.03f, .5f, .01f }, .05f);
		if (Check(beside.has_value(), "a pad beside the sleeve still finds it"))
			Near(*beside, std::hypot(.03f, .01f), "distance runs to the nearest edge");
		const auto above = patch.Distance(points, { .2f, .2f, .29f }, .05f);
		if (Check(above.has_value(), "a pad over the outer fold finds it"))
			Check(*above > .029f && *above < .03f, "the perpendicular distance is shorter than the height above a slope");
		const auto sunk = patch.Distance(points, { .2f, .2f, .1f }, .05f);
		Check(sunk && *sunk < 0, "a pad beneath the outer fold is inside");
		Check(!patch.Distance(points, { -.2f, .5f, .01f }, .05f), "a pad far from the sleeve has no contact");
	});

	Run("a digit closes towards the palm side until its pad meets the surface", [] {
		using namespace FootPlant;
		// A straight thumb along X under a wrist-space base. The palm faces -Z.
		const Transform                base{ Quaternion::FromAxisAngle(Float3::z_axis(), 0.3f), { 0.02f, 0.01f, 0 }, 1 };
		const Transform                link{ Quaternion::identity(), { 0.03f, 0, 0 }, 1 };
		const std::array               local{ link, link, link };
		const std::array<float, 3>     curl{ 0.5f, 0.2f, 0.1f };
		const Float3                   palmNormal{ 0, 0, -1 };
		const auto                     open = HandDigit::Curl(base, local, palmNormal, curl, 0);
		const auto                     authored = Compose(Compose(Compose(base, link), link), link);
		Near(Length(open[2].position - authored.position), 0, "an open digit keeps the authored pose");
		const auto half = HandDigit::Curl(base, local, palmNormal, curl, 0.5f);
		Near(Length(half[1].position - half[0].position), 0.03f, "flexion preserves bone length");
		Check(half[2].position.z < half[1].position.z && half[1].position.z < open[1].position.z, "each joint moves to the palm side");
		const auto first = Normalize(Conjugate(base.rotation) * half[0].rotation);
		Near(std::acos(std::clamp(std::abs(first.w), 0.f, 1.f)) * 2, 0.25f, "the knuckle's local rotation carries half its curl");
		// The pad rides on the tip joint. The surface lies 12 mm to the palm side.
		const auto pad = open[2].InverseDirection(Float3{ 0.01f, 0, 0 });
		const auto gap = [&](float closure) -> std::optional<float> {
			const auto tip = HandDigit::Curl(base, local, palmNormal, curl, closure)[2];
			return tip.Point(pad).z + 0.012f;
		};
		float closure = 0;
		for (int frame = 0; frame < 12; ++frame) {
			const float next = HandDigit::Advance(closure, gap);
			Check(std::abs(next - closure) <= 0.1f + 1e-6f, "one frame moves the digit by a bounded step");
			closure = next;
		}
		Near(*gap(closure), 0, "the pad settles on the surface");
		Check(closure > 0.1f && closure < 0.9f, "contact is reached part way through the curl");
		Near(HandDigit::Advance(0, [](float c) -> std::optional<float> { return -0.004f - 0.02f * c; }), 0, "a pad already inside the surface stays open");
		Near(HandDigit::Advance(1, [](float c) -> std::optional<float> { return 0.05f - 0.02f * c; }), 1, "an unreachable surface leaves the digit at full closure");
		Near(HandDigit::Advance(0.4f, [](float) -> std::optional<float> { return {}; }), 0.4f, "a pad off the surface holds its closure");
	});

	Run("temporary pivot releases the same rig input across stop, replacement, withdrawal and manual changes", [] {
		using namespace FootPlant;
		std::array<RE::NiTransform, 3> locals{};
		for (auto& slot : locals) slot.MakeIdentity();
		auto& joint = locals[1];
		WriteRotation(joint, Quaternion::FromAxisAngle(Float3::z_axis(), 0.41f));
		const auto authored = joint.rotate;
		const auto same = [](const RE::NiMatrix3& a, const RE::NiMatrix3& b) {
			return std::memcmp(&a, &b, sizeof(a)) == 0;
		};
		const auto rotation = Quaternion::FromAxisAngle(Float3::x_axis(), 0.65f);
		SegmentRotationEdit edit;
		edit.Apply(locals.data(), 1, rotation);
		const auto rendered = joint.rotate;  // Native compose copies this to a separate world buffer.
		Check(!same(authored, rendered), "compose sees the edited local rotation");
		joint.translate = {2, 3, 4};
		joint.scale = 1.08f;
		// A stop/replacement can discard the Graph. Restore uses only this compose's write.
		edit.Restore(locals.data(), 3);
		Check(same(joint.rotate, authored) && !same(rendered, authored), "next graph reads original local input");
		Check(joint.translate.y == 3 && joint.scale == 1.08f, "preserves intervening position and scale");
		SegmentRotationEdit noWrite;  // An unannotated stage, withdrawal or manual override.
		noWrite.Restore(locals.data(), 3);
		Check(same(joint.rotate, authored), "skipped correction leaves the authored joint available");
		for (int i = 0; i < 3; ++i) {
			SegmentRotationEdit next;
			next.Apply(locals.data(), 1, rotation);
			Check(same(joint.rotate, rendered), "a new passage through the same rig does not accumulate aim");
			next.Restore(locals.data(), 3);
		}
		edit.Apply(locals.data(), 1, rotation);
		WriteRotation(joint, Quaternion::FromAxisAngle(Float3::y_axis(), 0.31f));
		const auto newer = joint.rotate;
		edit.Restore(locals.data(), 3);
		Check(same(joint.rotate, newer), "intervening manual or graph rotation wins");
		std::array<RE::NiTransform, 3> replacement = locals;
		edit.Apply(locals.data(), 1, rotation);
		replacement[1].rotate = joint.rotate;  // Same bytes in a different allocation.
		edit.Restore(replacement.data(), 3);
		edit.Restore(locals.data(), 1);
		edit.Restore(nullptr, 0);
		Check(same(replacement[1].rotate, rendered) && same(joint.rotate, rendered),
			"rebuilt, shortened and absent buffers are never written");
		edit.Restore(locals.data(), 3);
		Check(same(joint.rotate, newer), "restores the exact newly authored matrix");
	});

	Run("a fixed segment pivot preserves base and length and respects angle, chord, reach and withdrawal", [] {
		using namespace FootPlant;
		const Float3 original{0.2f,0,0}, target{0.05f,0.05f,0};
		const auto aim = AimSegment(original,target,1,0.2f);
		Near(aim.degrees,45.0f,"reachable point requires a 45-degree pivot");
		const auto tip = TransformVector(aim.swing,original);
		Near(Length(tip),0.2f,"rigid pivot preserves actual segment length");
		const auto depth = Length(tip)-Length(target);
		Near(aim.reachableDepth,depth,"reported achievable depth tracks the physical length");
		Near(Length(Cross(tip,target)),0,"achieved segment centers the occupied reference point");
		const auto clamped = AimSegment(original,{0,0.1f,0},1,0.3f);
		Near(clamped.degrees,72.0f,"angular cap preserves anatomical bound");
		const auto limited = AimSegment(original,target,1,0.01f);
		Near(Length(TransformVector(limited.swing,original)-original),0.01f,"tip displacement respects the stage cap");
		Near(AimSegment(original,target,0,0.2f).degrees,0,"withdrawal leaves the source shape");
		Near(AimSegment(original,target,1,0).degrees,0,"zero control leaves joints alone");
		const auto unreachable = AimSegment(original,{0.2f,0.1f,0},1,0.2f);
		Check(std::string_view(unreachable.status)=="out-of-reach" && unreachable.degrees==0,"unreachable point preserves authored pose with a diagnostic");
	});
	Run("finite contact centers an engaged moving segment and preserves signed source travel", [] {
		using OSF::Scene::ContactSegmentTarget;
		const RE::NiPoint3 ref{0.04f, 0.15f, 0}, base{}, tip{0, 0.20f, 0};
		const float heading = 90 * OSF::Util::kDegToRadF;
		const auto hit = ContactSegmentTarget(ref, base, tip, {0.09f, -0.03f, 0}, {}, {0.15f, 0, 0}, heading);
		if (Check(hit.has_value(), "valid source and live segments")) {
			Near(hit->sourceDepth, 0.05f, "canonical insertion distance survives a shorter live body");
			Near(hit->liveDepth, 0.06f, "observed depth uses the actual oriented live segment");
			Near(hit->lateral, 0.03f, "perpendicular miss is measured independently");
			Near(hit->segmentMiss, 0.03f, "inside the segment projects to its interior");
			Near(hit->target.x, 0, "live world direction is transformed into anchor basis");
			Near(hit->target.y, 0.05f, "corrected target is on live segment at authored metric depth");
			Near(hit->weight, 1, "interior contact centers fully");
		}
		const auto withdraw = ContactSegmentTarget({0.04f, 0.22f, 0}, base, tip, {0.18f, 0.04f, 0}, {}, {0.15f, 0, 0}, 0);
		if (Check(withdraw.has_value(), "withdrawal has measurable signed depth")) {
			Near(withdraw->weight, 0, "withdrawal preserves the ordinary source target");
			Near(withdraw->target.x, -0.04f, "withdrawal keeps intentional lateral offset");
			Near(withdraw->segmentMiss, 0.05f, "outside the segment measures distance to nearest endpoint");
		}
		const auto edge = ContactSegmentTarget({0.04f, 0.1975f, 0}, base, tip, ref, base, tip, 0);
		if (Check(edge.has_value(), "boundary is measurable")) Near(edge->weight, 0.5f, "entry blends continuously across five millimeters");
		const auto beyond = ContactSegmentTarget({0, 0.01f, 0}, base, tip, ref, base, {0, 0.1f, 0}, 0);
		if (Check(beyond.has_value(), "shorter participant can observe an unreachable source depth")) Near(beyond->weight, 0, "no forced projection past the live base");
		Check(!ContactSegmentTarget(ref, base, base, ref, base, tip, 0) && !ContactSegmentTarget(ref, base, tip, ref, base, base, 0),
			"degenerate source and live segments disable solve");
	});

	Run("live point provider is optional, process-owned and validates copied data", [] {
		using namespace OSF::API;
		int token{};
		auto* actor = reinterpret_cast<RE::Actor*>(&token);
		ContactMarker marker{1, "Canonical", {3, 2, 1}, {}, "known"};
		Check(!ResolveContactLandmark(actor, marker), "missing provider preserves authored placement");
		const auto resolver = +[](RE::Actor*, const char* id, OSFContactLandmarkV1* out) {
			if (strcmp(id, "miss") == 0 || strcmp(id, "secondary") == 0 || out->size != 144) return false;
			strcpy_s(out->bone, "Measured");
			out->offset[2] = 0.02f;
			if (strcmp(id, "bad") == 0) out->offset[0] = std::numeric_limits<float>::quiet_NaN();
			if (strcmp(id, "unterminated") == 0) std::fill_n(out->bone, 128, 'x');
			return true;
		};
		Check(!OSF_RegisterContactLandmarkResolverV1(nullptr), "null landmark resolver is rejected");
		Check(OSF_RegisterContactLandmarkResolverV1(resolver) && OSF_RegisterContactLandmarkResolverV1(resolver),
			"process-lifetime registration is idempotent for its owner");
		const auto secondary = +[](RE::Actor*, const char* id, OSFContactLandmarkV1* out) {
			if (strcmp(id, "known") == 0) {
				strcpy_s(out->bone, "Displaced");
				return true;
			}
			if (strcmp(id, "secondary") == 0) {
				strcpy_s(out->bone, "SecondaryBone");
				out->offset[1] = -0.05f;
				return true;
			}
			return false;
		};
		Check(OSF_RegisterContactLandmarkResolverV1(secondary) && OSF_RegisterContactLandmarkResolverV1(secondary),
			"a second resolver can register alongside existing owners idempotently");
		const auto live = ResolveContactLandmark(actor, marker);
		Check(live && live->bone == "Measured" && live->role == 1 && live->offset.z == 0.02f && marker.bone == "Canonical",
			"first resolver keeps precedence over later resolvers without changing the source landmark");
		marker.landmark = "secondary";
		const auto fallback = ResolveContactLandmark(actor, marker);
		Check(fallback && fallback->bone == "SecondaryBone" && fallback->offset.y == -0.05f,
			"later resolvers handle landmarks declined by earlier resolvers");
		for (const char* invalid : {"miss", "bad", "unterminated"}) {
			marker.landmark = invalid;
			Check(!ResolveContactLandmark(actor, marker), "missing and invalid provider facts preserve authored placement");
		}
	});
	Run("clip pose callback binds by clip spec and loses its binding on non-finite output", [] {
		const std::unordered_map<std::string, std::uint16_t> joints{{"root", 0}, {"c_spine", 2}};
		std::array<float, 48> pose{};
		OSF::Animation::ClipPoseFilter filter;
		filter.Bind("OSF/Animations/pose.af", joints);
		Check(!filter.Bound(), "a clip without a registration stays unbound");
		static bool poison = false;
		const auto callback = +[](std::uint32_t actor, float seconds, float* const* locals, std::uint32_t count) noexcept {
			if (actor != 0x14 || seconds != 1.5f || count != 2 || locals[1]) return;
			locals[0][12] = poison ? std::numeric_limits<float>::quiet_NaN() : 7.0f;
		};
		const char* names[]{"C_Spine", "Missing"};
		Check(OSF_RegisterClipPoseV1("Data\\OSF\\Animations\\Pose.af", names, 2, callback) &&
			OSF_RegisterClipPoseV1("osf/animations/pose.af", names, 2, callback),
			"registration is idempotent for its owner across spellings of one clip");
		Check(!OSF_RegisterClipPoseV1("osf/animations/pose.af", names, 1, callback) &&
			!OSF_RegisterClipPoseV1("other.af", names, OSF::API::kClipPoseMaxJoints + 1, callback),
			"a different registration cannot displace the owner, and the joint limit holds");
		filter.Bind("osf\\animations\\POSE.af", joints);
		Check(filter.Bound() && filter.Apply(0x14, 1.5f, pose.data()) && pose[2 * 16 + 12] == 7.0f,
			"the callback edits the requested joint in place and sees a null slot for a missing joint");
		poison = true;
		Check(!filter.Apply(0x14, 1.5f, pose.data()) && !filter.Bound(), "non-finite output drops the binding");
	});

	Run("contact alignment targets the authored separation in the scene anchor basis", [] {
		using OSF::Scene::SolveContactAlignment;
		const RE::NiPoint3 fixed{ 143, -90, 8 };
		const RE::NiPoint3 moving{ 140, -95, 2 };
		const RE::NiPoint3 gap{ -0.25f, 0.5f, 1 };
		const float heading = 90 * OSF::Util::kDegToRadF;
		const auto correction = SolveContactAlignment(fixed, moving, gap, heading, 20);
		Check(correction.has_value(), "finite markers produce a correction");
		if (!correction) return;
		const auto corrected = PlacementToWorld(moving, heading, { correction->x, correction->y, correction->z });
		Near(corrected.x, fixed.x + 0.5f, "anchor-local positive Y gap is kept along world X");
		Near(corrected.y, fixed.y + 0.25f, "anchor-local negative X gap is kept along world Y");
		Near(corrected.z, fixed.z + 1, "requested vertical separation survives correction");
		const auto repeat = SolveContactAlignment(fixed, corrected, gap, heading, 20, *correction);
		Check(repeat.has_value(), "already corrected markers can be resampled");
		if (!repeat) return;
		Near(repeat->x, correction->x, "resampling returns the absolute X correction");
		Near(repeat->y, correction->y, "resampling returns the absolute Y correction");
		Near(repeat->z, correction->z, "resampling returns the absolute Z correction");
	});
	Run("contact correction is bounded across all axes and repeated samples", [] {
		using OSF::Scene::SolveContactAlignment;
		const RE::NiPoint3 fixed{ 6, 8, 0 };
		const auto first = SolveContactAlignment(fixed, {}, {}, 0, 5);
		Check(first.has_value(), "large corrections are bounded");
		if (!first) return;
		Near(first->x, 3, "clamp preserves direction along X");
		Near(first->y, 4, "clamp preserves direction along Y");
		const auto again = SolveContactAlignment(fixed, *first, {}, 0, 5, *first);
		Check(again.has_value(), "clamped correction can be measured again");
		if (!again) return;
		Near(again->x, 3, "repeated solve cannot walk past the distance limit on X");
		Near(again->y, 4, "repeated solve cannot walk past the distance limit on Y");
		const auto disabled = SolveContactAlignment(fixed, {}, {}, 0, 0);
		Check(disabled && disabled->x == 0 && disabled->y == 0 && disabled->z == 0, "zero limit keeps authored placement");
		const auto coincident = SolveContactAlignment(fixed, fixed, {}, 0, 0);
		Check(coincident && coincident->x == 0, "zero error and zero limit do not divide by zero");
	});
	Run("invalid contact data falls back to authored placement", [] {
		using OSF::Scene::SolveContactAlignment;
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();
		Check(!SolveContactAlignment({ nan, 0, 0 }, {}, {}, 0, 1), "invalid fixed marker rejected");
		Check(!SolveContactAlignment({}, { 0, inf, 0 }, {}, 0, 1), "invalid moving marker rejected");
		Check(!SolveContactAlignment({}, {}, { 0, 0, nan }, 0, 1), "invalid target separation rejected");
		Check(!SolveContactAlignment({}, {}, {}, nan, 1), "invalid anchor heading rejected");
		Check(!SolveContactAlignment({}, {}, {}, 0, -1) && !SolveContactAlignment({}, {}, {}, 0, inf), "invalid bounds rejected");
		Check(!SolveContactAlignment({}, {}, {}, 0, 1, { 0, nan, 0 }), "invalid prior correction rejected");
	});
	Run("alignment persistence and working-copy ownership", [] {
		using namespace OSF::Scene::Alignment;
		auto table = Parse(nlohmann::json::parse(R"({"formatVersion":2,"nodes":{"demo/two":{"partner":{"y":5,"heading":90},"lead":{}}}})"));
		Check(table.has_value(), "valid delta table parses");
		if (!table) return;
		Check(!table->at("demo/two").contains("lead"), "zero rows are pruned");
		Near(Find(*table, "demo/two", "partner").heading, 90 * OSF::Util::kDegToRadF, "file degrees convert to runtime radians");
		Near(Find(*table, "demo/one", "partner").y, 0, "no cross-node fallback");
		WorkingCopy work;
		work.Enter("demo/two", { Find(*table, "demo/two", "partner") })[0].y += 1;
		work.Enter("demo/one", { {} });
		Near(work.Enter("demo/two", { {} })[0].y, 6, "revisit retains unsaved delta instead of reseeding");
		Put(*table, "demo/two", "partner", work.nodes.at("demo/two")[0]);
		const auto roundtrip = Parse(Serialize(*table));
		Check(roundtrip.has_value(), "saved table parses");
		Near(Find(*roundtrip, "demo/two", "partner").y, 6, "save replaces delta instead of adding twice");
		const ParticipantPlacement authored{ 10, 20, 30, 0 };
		Near(AddPlacement(authored, work.nodes.at("demo/two")[0]).y, 26, "one delta layer over authored offset");
		Near(AddPlacement({ 10, 40, 30, 0 }, work.nodes.at("demo/two")[0]).y, 46, "segment switch uses new authored offset plus the same delta");
		work.nodes.at("demo/two")[0] = {};
		Near(Find(*table, "demo/two", "partner").y, 6, "reset changes only the working copy until save");
		Put(*table, "demo/two", "partner", {});
		Check(table->empty(), "saving reset prunes empty node");
		Check(!Parse(nlohmann::json{ { "formatVersion", 1 }, { "scenes", nlohmann::json::object() } }), "unknown version refused");
	});
	Run("alignment role identity survives selection and storage", [] {
		using namespace OSF::Scene::Alignment;
		const auto keys = RoleKeys({ "", "", "Lead", "#0", "##0" });
		Check(keys[0] == "###0" && keys[1] == "#1", "anonymous keys use cast indices without colliding with authored names");
		Check(RoleKeys(keys) == keys, "runtime keys and raw-name storage paths agree");
		Check(FindRole(keys, keys[1]) == keys.begin() + 1, "selecting the second anonymous participant resolves its own slot");
		Check(FindRole(keys, "lEaD") == keys.begin() + 2, "role API lookup ignores case");
		Check(FindRole(keys, "missing") == keys.end(), "unknown roles stay invalid");
		Table table;
		Put(table, "scene/node", keys[0], { 1, 0, 0, 0 });
		Put(table, "scene/node", keys[1], { 2, 0, 0, 0 });
		Put(table, "scene/node", "Lead", { 3, 0, 0, 0 });
		Put(table, "scene/node", "LEAD", { 4, 0, 0, 0 });
		std::size_t skipped = 0;
		const auto loaded = Parse(Serialize(table), &skipped);
		Check(loaded && skipped == 0, "anonymous roles save and reload without invalid empty keys");
		if (!loaded) return;
		Near(Find(*loaded, "scene/node", keys[0]).x, 1, "first anonymous role keeps its own delta");
		Near(Find(*loaded, "scene/node", keys[1]).x, 2, "second anonymous role keeps its own delta");
		Near(Find(*loaded, "scene/node", "lEaD").x, 4, "case changes replace the same saved row");
		Near(Find(*loaded, "SCENE/Node", "lead").x, 4, "global node lookup ignores case like the registry");
		Check(loaded->at("scene/node").size() == 3, "case variants do not create duplicate rows");
		Put(table, "scene/node", "LEAD", {});
		Near(Find(table, "scene/node", "lead").x, 0, "reset removes a row regardless of role casing");
	});
	Run("alignment recovery preserves valid siblings through the next save", [] {
		using namespace OSF::Scene::Alignment;
		auto document = nlohmann::json::parse(R"({"formatVersion":2,"nodes":{
			"badNode":[],"":{},"demo/n":{
				"":{"x":99},"badNumber":{"x":"bad"},"badShape":[],
				"Lead":{"x":1},"partner":{"y":2}},"other/n":{"role":{"z":3}}}})");
		document["nodes"]["demo/n"]["overflow"] = { { "x", 1e100 } };
		document["nodes"]["demo/n"]["nonfinite"] = { { "heading", std::numeric_limits<double>::infinity() } };
		document["nodes"]["demo/n"][std::string(4097, 'x')] = { { "x", 1 } };
		std::size_t skipped = 0;
		auto loaded = Parse(document, &skipped);
		Check(loaded && skipped == 8, "bad branches, empty keys, types and nonfinite rows are skipped and reported");
		if (!loaded) return;
		Near(Find(*loaded, "demo/n", "LEAD").x, 1, "existing mixed-case names remain readable");
		Put(*loaded, "demo/n", "lead", { 4, 0, 0, 0 });
		const auto saved = Parse(Serialize(*loaded), &skipped);
		Check(saved && skipped == 0, "recovered table saves without invalid rows");
		if (!saved) return;
		Near(Find(*saved, "demo/n", "lead").x, 4, "edited row persists");
		Near(Find(*saved, "demo/n", "partner").y, 2, "valid sibling survives the next save");
		Near(Find(*saved, "other/n", "role").z, 3, "unrelated node survives the next save");
		Check(!Parse(nlohmann::json::parse("{", nullptr, false)), "syntactically malformed files remain rejected");
		Check(!Parse(nlohmann::json{ { "formatVersion", 2 }, { "nodes", nullptr } }), "invalid document envelopes remain rejected");
		Table bounded;
		for (int i = 0; i < 8192; ++i) Put(bounded, "s/n", std::to_string(i), { 1, 0, 0, 0 });
		Check(Parse(Serialize(bounded)).has_value(), "row limit accepts its boundary");
		Put(bounded, "s/n", "overflow", { 1, 0, 0, 0 });
		Check(!Parse(Serialize(bounded)), "row limit remains a document-level failure");
	});
	Run("scene speed survives rebuilds and pause is per scene", [] {
		OSF::Scene::SceneSpeed a, b;
		a.Set(0.5f);
		PlaybackPlan plan;
		for (int node = 0; node < 5; ++node) {
			a.Apply(plan);
			Near(plan.speed, 0.5f, "plan receives persistent speed on every entry");
		}
		a.Set(a.ToggleValue());
		b.Set(2); b.Set(b.ToggleValue());
		a.Apply(plan); Near(plan.speed, 0, "paused scene remains paused across nodes");
		a.Set(a.ToggleValue()); b.Set(b.ToggleValue());
		Near(a.value, 0.5f, "scene A resumes its own speed");
		Near(b.value, 2, "scene B resumes its own speed");
		Check(!a.Set(std::numeric_limits<float>::quiet_NaN()) && a.value == 0.5f, "non-finite speed cannot corrupt state");
		a.Set(200); Near(a.value, 100, "API speed upper bound");
	});
	Run("frozen placement and actor-owned restore baseline", [] {
		auto* a = reinterpret_cast<RE::Actor*>(1);
		auto* b = reinterpret_cast<RE::Actor*>(2);
		OSF::Scene::ActorBaseline baseline{ { a, { { 10, 0, 0 }, 1.0f } }, { b, { { 20, 0, 0 }, 2.0f } } };
		PlaybackPlan plan;
		const OSF::Scene::WorldAnchor frozen{ true, { 100, 200, 300 }, 0.5f };
		for (int node = 0; node < 5; ++node) {
			OSF::Scene::ApplyScenePlacement(plan, {}, frozen, baseline, { a, b });
			Check(plan.anchorResolved && !plan.restoreTransformsOnEnd && plan.anchorPos.x == 100,
				"frozen anchor survives node rebuilds without enabling restoration");
		}
		OSF::Scene::ApplyScenePlacement(plan, frozen, {}, baseline, { b, a });
		Check(plan.restoreTransformsOnEnd && plan.baselineTransforms[0].first.x == 20 &&
			plan.baselineTransforms[1].first.x == 10, "role swap restores each actor to its own original transform");
	});
	Run("one-shot completion parks on final pose and retains final marks", [] {
		PlaybackSession session;
		auto stage = Segment(2, 1);
		stage.marks = { { .fraction = 0, .lane = 0, .token = "enter" },
			{ .fraction = 0.5f, .lane = 2, .token = "middle" },
			{ .atEnd = true, .lane = 3, .token = "exit" } };
		session.stages = { stage };
		Check(session.SetSegment(0), "initial segment selected");
		int owner = 0;
		const auto tick = session.Advance(&owner, 10);
		Check(session.ended && tick.holdEnd && tick.stage == 0 && tick.time == 2,
			"oversized delta completes one loop and parks at clip end");
		Check(session.endReason == PlaybackEndReason::kLoopComplete, "one-shot reports loop completion");
		Near(tick.SampleTime(1.99f), 1.99f, "one-shot completion clamps a shorter participant to its last frame");
		Check(Drain(session) == Hits{ { 0, "enter" }, { 2, "middle" }, { 3, "exit" } },
			"all crossed marks including final mark are available before teardown");
		const auto stopped = session.Advance(&owner, 1);
		Check(stopped.time == 2 && stopped.holdEnd && Drain(session).empty(), "ended session stays parked without replaying marks");
	});
	Run("timer and loop targets choose the earliest completion", [] {
		for (const auto [timer, expectedTime, expectedReason] : std::array{
			std::tuple{ 0.5f, 0.5f, PlaybackEndReason::kTimerComplete },
			std::tuple{ 1.0f, 1.0f, PlaybackEndReason::kTimerComplete },
			std::tuple{ 2.0f, 1.0f, PlaybackEndReason::kLoopComplete } }) {
			PlaybackSession session;
			session.stages = { Segment(1, 1, timer) };
			Check(session.SetSegment(0), "timed segment selected");
			int owner = 0;
			const auto tick = session.Advance(&owner, 8);
			Check(session.ended && session.endReason == expectedReason, "earliest boundary determines completion; timer wins a tie");
			Near(tick.time, expectedTime, "completion position is clamped to first boundary");
			Check(tick.holdEnd == (expectedReason == PlaybackEndReason::kLoopComplete), "only loop completion requests end-pose hold");
		}
		PlaybackSession timed;
		timed.stages = { Segment(1, 0, 2.5f) };
		Check(timed.SetSegment(0), "looping timed segment selected");
		int owner = 0;
		const auto tick = timed.Advance(&owner, 8);
		Check(timed.ended && timed.endReason == PlaybackEndReason::kTimerComplete, "timer tracks elapsed time across clip wraps");
		Near(tick.time, 0.5f, "timer ends at the clip-local remainder after two wraps");
	});
	Run("segment changes reset time and consume the current update", [] {
		PlaybackSession session;
		auto first = Segment(1, 1);
		first.marks = { { .atEnd = true, .token = "first-end" } };
		auto second = Segment(2, 1);
		second.marks = { { .fraction = 0, .token = "second-start" } };
		session.stages = { first, second };
		Check(session.SetSegment(0), "multi-stage session initialized");
		int owner = 0;
		const auto transition = session.Advance(&owner, 100);
		Check(!session.ended && transition.stage == 1 && transition.time == 0 && session.CurrentSegment() == 1,
			"large update advances one segment and leaves new segment at its first pose");
		Check(Drain(session) == Hits{ { 0, "first-end" } }, "next-segment start mark waits for its first update");
		const auto next = session.Advance(&owner, 0.5f);
		Check(next.stage == 1 && next.time == 0.5f && Drain(session) == Hits{ { 0, "second-start" } },
			"next update advances new duration and fires its entrance mark");
		const auto end = session.Advance(&owner, 3);
		Check(session.ended && end.stage == 1 && end.time == 2 && end.holdEnd, "final segment completes at its own clip duration");
	});
	Run("whole-session loops and manual navigation rearm stage marks", [] {
		PlaybackSession session;
		auto stage = Segment(1, 1);
		stage.marks = { { .fraction = 0, .token = "once-per-stage" } };
		session.stages = { stage, Segment(2, 1) };
		session.loopWhole = true;
		Check(session.SetSegment(0), "looping session initialized");
		int owner = 0;
		(void)session.Advance(&owner, 1);
		Check(Drain(session) == Hits{ { 0, "once-per-stage" } }, "initial entrance fires");
		const auto wrap = session.Advance(&owner, 2);
		Check(!session.ended && wrap.stage == 0 && wrap.time == 0, "whole-session loop returns to segment zero without ending");
		(void)session.Advance(&owner, 0.25f);
		Check(Drain(session) == Hits{ { 0, "once-per-stage" } }, "whole-session restart rearms nonrepeating marks");
		Check(!session.SetSegment(-1) && !session.SetSegment(2), "invalid navigation rejected");
		Near(session.GetPlaybackSnapshot().time, 0.25f, "invalid navigation preserves the active clock");
		session.loopWhole = false;
		Check(session.SetSegment(1), "manual navigation selects final stage");
		(void)session.Advance(&owner, 3);
		session.endQueued = true;
		Check(session.SetSegment(0) && !session.ended && !session.endQueued, "manual navigation revives ended session and clears queued end");
		(void)session.Advance(&owner, 0.25f);
		Check(Drain(session) == Hits{ { 0, "once-per-stage" } }, "manual restart rearms entrance marks");
	});
	Run("marks use half-open intervals and drain once", [] {
		PlaybackSession session;
		auto stage = Segment(1);
		stage.marks = {
			{ .fraction = 0, .token = "zero" },
			{ .fraction = 0.5f, .lane = 0, .token = "fraction" },
			{ .seconds = 0.5f, .lane = 1, .token = "absolute" },
			{ .seconds = 1.0f, .everyLoop = true, .token = "at-duration" },
			{ .seconds = 2.0f, .everyLoop = true, .token = "past-duration" },
			{ .atEnd = true, .lane = 3, .token = "end" }
		};
		session.stages = { stage };
		Check(session.SetSegment(0), "mark-boundary session initialized");
		int owner = 0;
		(void)session.Advance(&owner, 0.5f);
		Check(Drain(session) == Hits{ { 0, "zero" } }, "mark at next-time boundary waits until the following interval");
		(void)session.Advance(&owner, 0.25f);
		Check(Drain(session) == Hits{ { 0, "fraction" }, { 1, "absolute" } }, "equal-time lanes preserve authored order and tokens");
		Check(Drain(session).empty(), "second drain cannot replay dispatched marks");
		(void)session.Advance(&owner, 0.25f);
		Check(Drain(session) == Hits{ { 3, "end" } }, "atEnd fires at wrap while absolute marks at or beyond duration do not");
		(void)session.Advance(&owner, 2);
		Check(Drain(session).empty(), "one-shot marks and atEnd do not repeat on later loops");
	});
	Run("repeat marks and loop accounting are independent of update subdivision", [] {
		auto stage = Segment(1);
		stage.marks = { { .fraction = 0, .everyLoop = true, .lane = 0, .token = "zero" },
			{ .fraction = 0.25f, .everyLoop = true, .lane = 1, .token = "quarter" },
			{ .fraction = 0.75f, .everyLoop = true, .lane = 2, .token = "late" },
			{ .atEnd = true, .lane = 3, .token = "first-end" } };
		auto collect = [&](unsigned count, float delta) {
			PlaybackSession session;
			session.stages = { stage };
			Check(session.SetSegment(0), "subdivision comparison initialized");
			int owner = 0;
			Hits hits;
			for (unsigned i = 0; i < count; ++i) {
				(void)session.Advance(&owner, delta);
				const auto batch = Drain(session);
				hits.insert(hits.end(), batch.begin(), batch.end());
			}
			Near(session.GetPlaybackSnapshot().time, 0, "18 exact clip loops finish at phase zero");
			Check(!session.ended, "unbounded looping remains active");
			return hits;
		};
		const auto one = collect(1, 18);
		const auto subdivided = collect(144, 0.125f);
		Check(one == subdivided && one.size() == 55, "large delta preserves all 54 repeated hits and one first-end hit in order");
	});
	Run("pause and invalid time/speed never advance or dispatch", [] {
		PlaybackSession session;
		auto stage = Segment(2);
		stage.marks = { { .fraction = 0, .token = "start" } };
		session.stages = { stage };
		Check(session.SetSegment(0), "invalid-time session initialized");
		int owner = 0;
		for (float delta : { 0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			Near(session.Advance(&owner, delta).time, 0, "invalid delta leaves clock unchanged");
			Check(Drain(session).empty(), "invalid delta fires no marks");
		}
		for (float speed : { 0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			session.speed = speed;
			Near(session.Advance(&owner, 0.5f).time, 0, "paused/invalid speed leaves clock unchanged");
			Check(Drain(session).empty(), "paused/invalid speed fires no marks");
		}
		session.speed = 2;
		Near(session.Advance(&owner, std::numeric_limits<float>::max()).time, 0, "overflowing scaled delta is rejected");
		Near(session.Advance(&owner, 0.25f).time, 0.5f, "valid speed resumes at scaled time");
		Check(Drain(session) == Hits{ { 0, "start" } }, "resuming dispatches the previously unconsumed start mark once");
	});
	Run("shared owner prevents participant double advances", [] {
		PlaybackSession session;
		session.stages = { Segment(2) };
		Check(session.SetSegment(0), "shared-owner session initialized");
		int owner = 0, follower = 0;
		Near(session.Advance(&owner, 0.25f).time, 0.25f, "first participant advances shared time");
		Near(session.Advance(&follower, 0.25f).time, 0.25f, "second participant observes the same shared time");
		session.speed = 2;
		Near(session.Advance(&owner, 0.25f).time, 0.75f, "shared speed applies on owner updates");
		const auto snapshot = session.GetPlaybackSnapshot();
		Check(snapshot.time == 0.75f && snapshot.duration == 2 && snapshot.speed == 2 && snapshot.stage == 0,
			"snapshot describes one coherent transport state");
	});
	Run("held poses fire reached marks once and use elapsed timer", [] {
		for (float hold : { 0.0f, 0.5f, 1.0f }) {
			PlaybackSession session;
			auto stage = Segment(2, 0, 1);
			stage.hold = hold;
			stage.marks = { { .fraction = 0, .everyLoop = true, .token = "start" },
				{ .fraction = 0.5f, .everyLoop = true, .token = "middle" },
				{ .atEnd = true, .token = "end" } };
			session.stages = { stage };
			Check(session.SetSegment(0), "held stage initialized");
			int owner = 0;
			const auto first = session.Advance(&owner, 0.25f);
			Check(!session.ended && first.time <= 2 * hold && (hold != 1 || first.time < 2),
				"hold is parked immediately, with end hold below wrap boundary");
			const auto reached = Drain(session);
			Check(reached.size() == (hold == 0 ? 1u : hold == 0.5f ? 2u : 3u), "only marks at or before held pose fire");
			session.speed = 0;
			(void)session.Advance(&owner, 10);
			Check(!session.ended && Drain(session).empty(), "paused hold does not expire its timer or replay marks");
			session.speed = 2;
			const auto last = session.Advance(&owner, 0.375f);
			Check(session.ended && session.endReason == PlaybackEndReason::kTimerComplete && !last.holdEnd,
				"hold timer uses speed-scaled elapsed time");
			Near(last.time, first.time, "held pose stays fixed until termination");
			Check(Drain(session).empty(), "repeating authored marks remain one-shot while frozen");
		}
	});
	Run("held poses clamp each participant instead of wrapping", [] {
		for (float hold : { 0.0f, 0.5f, 1.0f }) {
			PlaybackSession session;
			auto stage = Segment(2, 0, 1);
			stage.hold = hold;
			session.stages = { stage };
			Check(session.SetSegment(0), "mismatched held stage initialized");
			int owner = 0, follower = 0;
			const auto checkPose = [&](const PlaybackSession::Tick& tick) {
				Near(tick.SampleTime(1.99f), hold == 1 ? 1.99f : 2 * hold,
					"slightly shorter clip holds its final frame instead of wrapping to the start");
				Near(tick.SampleTime(0.75f), hold == 0 ? 0 : 0.75f,
					"hold beyond a participant's end clamps even at a fractional hold position");
				Near(tick.SampleTime(2), 2 * hold, "reference clip keeps its authored hold time");
				Near(tick.SampleTime(2.1f), 2 * hold, "longer clip keeps shared time without rescaling");
			};
			checkPose(session.Advance(&owner, 0));
			session.speed = 0;
			checkPose(session.Advance(&owner, 10));
			checkPose(session.Advance(&follower, 10));
			session.speed = 1;
			checkPose(session.Advance(&owner, 0.25f));
			checkPose(session.Advance(&owner, 0.75f));
			Check(session.ended, "held timer completed");
			checkPose(session.Advance(&owner, 1));
		}
	});
	Run("exit blend clocks preserve held samples while ordinary clips keep playing", [] {
		int owner = 0;
		for (float hold : { 0.0f, 0.5f, 1.0f }) {
			PlaybackSession session;
			auto stage = Segment(2, 0, 0.5f);
			stage.hold = hold;
			session.stages = { stage };
			Check(session.SetSegment(0), "held segment initialized for exit blend");
			const auto manualStop = session.Advance(&owner, 0.25f);
			const auto timerStop = session.Advance(&owner, 0.25f);
			for (const auto& parked : { manualStop, timerStop }) {
				for (const float duration : { 0.75f, 2.0f, 2.5f }) {
					const float lastSample = parked.SampleTime(duration);
					Near(parked.SampleTime(duration, lastSample + 0.016f), lastSample,
						"first detached fade sample retains the participant's held position");
					Near(parked.SampleTime(duration, lastSample + 0.4f), lastSample,
						"the whole exit blend keeps sampling the same frame");
				}
			}
		}
		const PlaybackSession::Tick normal{ .time = 1.99f };
		Near(normal.SampleTime(2.0f, 2.006f), 0.006f, "unheld exit blends continue through a clip wrap");
		const PlaybackSession::Tick countedEnd{ .time = 2.0f, .holdEnd = true };
		Near(countedEnd.SampleTime(2.0f, 2.016f), 2.0f, "loop completion keeps its end clamp during the blend");
		Near(countedEnd.SampleTime(2.5f, 2.016f), 2.016f, "longer unheld participants finish against their own duration");
	});
	Run("leaving a hold restores independent participant wrapping", [] {
		PlaybackSession session;
		auto held = Segment(2, 0, 0.5f);
		held.hold = 1;
		session.stages = { held, Segment(2) };
		Check(session.SetSegment(0), "held transition initialized");
		int owner = 0;
		Near(session.Advance(&owner, 0.25f).SampleTime(1.99f), 1.99f, "initial hold clamps");
		const auto transition = session.Advance(&owner, 0.25f);
		Check(transition.stage == 1, "hold timer advances to normal playback");
		Near(transition.SampleTime(1.99f), 0, "next stage starts at frame zero");
		Near(session.Advance(&owner, 1.995f).SampleTime(1.99f), 0.005f, "normal playback wraps the shorter clip");
		Check(session.SetSegment(0), "manual navigation re-enters hold");
		Near(session.Advance(&owner, 0).SampleTime(1.99f), 1.99f, "re-entered hold clamps immediately");
		Check(session.SetSegment(1), "manual navigation leaves hold");
		Near(session.Advance(&owner, 1.995f).SampleTime(1.99f), 0.005f, "manual navigation restores wrapping");
	});
	Run("untimed hold and empty session remain stable", [] {
		PlaybackSession session;
		auto stage = Segment(4);
		stage.hold = 0.25f;
		session.stages = { stage };
		Check(session.SetSegment(0), "untimed hold initialized");
		int owner = 0;
		Near(session.Advance(&owner, 1000).time, 1, "untimed hold does not drift over a long update");
		Check(!session.ended, "untimed hold stays active for explicit navigation or stop");
		PlaybackSession empty;
		Check(!empty.SetSegment(0), "empty session has no valid segment");
		const auto tick = empty.Advance(&owner, 1);
		Check(tick.time == 0 && tick.stage == 0 && !empty.ended && Drain(empty).empty(), "empty session is safe to tick");
	});
	Run("two participant jobs publish marks before a stage change or final stop", [] {
		for (bool finalStage : { false, true }) {
			for (bool boundaryAlreadyReached : { false, true }) {
				PlaybackSession session;
				auto stage = Segment(1, 1);
				stage.marks = { { .fraction = 0.25f, .token = "early" }, { .atEnd = true, .token = "last" } };
				session.stages = { stage };
				if (!finalStage) session.stages.push_back(Segment(1));
				session.prepareStages = true;
				const auto revision = session.SetSegment(0, true);
				int firstToken{}, secondToken{};
				session.Advance(&firstToken, boundaryAlreadyReached ? 1.0f : 0.5f, 10);

				std::latch publishing{1}, secondAttempt{1};
				std::atomic<int> nextOrder{};
				int firstOrder = -1, secondOrder = -1;
				PlaybackSession::FrameEvents first, second;
				std::jthread other([&] {
					publishing.wait();
					secondAttempt.count_down();
					if (!boundaryAlreadyReached) session.Advance(&secondToken, 0.5f, 10 + kClockOwnerStaleMs + 1);
					session.PublishFrameEvents([&](PlaybackSession::FrameEvents events) {
						secondOrder = nextOrder.fetch_add(1);
						second = std::move(events);
					});
				});
				session.PublishFrameEvents([&](PlaybackSession::FrameEvents events) {
					publishing.count_down();
					secondAttempt.wait(); // the other participant may try to publish before this one posts
					firstOrder = nextOrder.fetch_add(1);
					first = std::move(events);
				});
				if (firstOrder == -1) publishing.count_down(); // report a missing batch without stranding the peer
				other.join();

				Check(firstOrder == 0 && !first.marks.empty() && first.marks[0].token == "early",
					"an earned mark reaches the queue before a competing participant's boundary");
				Check(boundaryAlreadyReached ? secondOrder == -1 : secondOrder == 1,
					"only the worker owning the boundary posts it");
				const auto& boundary = boundaryAlreadyReached ? first : second;
				Check(boundary.stageRevision == revision && !boundary.marks.empty() && boundary.marks.back().token == "last" &&
					boundary.end == finalStage && boundary.nextStage == (finalStage ? -1 : 1),
					"the last cue and its matching stage request or final stop share one publication");
				session.PublishFrameEvents([](auto) { Check(false, "a later participant cannot duplicate the boundary"); });
			}
		}
	});
	Run("stalled playback rechecks its heartbeat and publishes earned marks before interruption", [] {
		PlaybackSession session;
		session.stages = { Segment(1) };
		session.stages[0].marks.push_back({ .fraction = 0, .token = "earned" });
		session.SetSegment(0);
		int owner{};
		session.Advance(&owner, 0.1f, 1000);
		Check(!session.InterruptIfStalled(2500, 1500), "a resumed participant survives an earlier scan");
		Check(session.InterruptIfStalled(2501, 1500) && !session.InterruptIfStalled(2502, 1500),
			"only one interrupted completion can be claimed");
		bool published = false;
		session.PublishFrameEvents([&](PlaybackSession::FrameEvents events) {
			published = events.end && events.marks.size() == 1 && events.marks.front().token == "earned";
		});
		Check(published && session.endReason == PlaybackEndReason::kInterrupted,
			"watchdog preserves the outstanding cue and interruption reason");
	});
	Run("contact observations cannot cross an automatic stage change or a restart", [] {
		PlaybackSession session;
		session.stages = { Segment(1, 1), Segment(1) };
		session.stages[0].handContacts.resize(2);
		ContactTracking::StageContacts contacts;
		contacts.hands[0].emplace();
		contacts.hands[0]->depth = 0.12f;
		contacts.hands[0]->patch = std::make_shared<SurfacePatch>();
		contacts.hands[1].emplace().depth = 0.09f;
		contacts.hands[1]->patch = std::make_shared<SurfacePatch>();
		contacts.markers.emplace();
		auto& tracking = session.contactTracking;
		const auto first = session.SetSegment(0, true, contacts);
		Check(tracking.HasHand(0, first, 0) && tracking.liveMarkers && tracking.hands[0].patch == contacts.hands[0]->patch,
			"contact stage publishes its fit and markers");
		Check(tracking.HasHand(0, first, 1) && tracking.hands[1].patch == contacts.hands[1]->patch &&
			tracking.hands[1].patch != tracking.hands[0].patch, "each arm retains its own surface");
		tracking.hands[1].sample.emplace();
		tracking.hands[0].sample.emplace();
		tracking.hands[0].posed = std::make_shared<PosedSurface>();
		tracking.samples[0].emplace();
		tracking.solution.emplace();
		int owner = 0;
		const auto next = session.Advance(&owner, 1.0f);
		Check(next.stage == 1 && next.stageRevision != first && !tracking.HasHand(0, first, 0),
			"automatic boundary rejects a producer still sampling the previous stage");
		Check(!tracking.hands[1].sample && !tracking.hands[1].patch && !tracking.hands[0].sample && !tracking.hands[0].posed && !tracking.hands[0].patch && !tracking.liveMarkers &&
			!tracking.samples[0] && !tracking.solution, "contact-free destination clears the previous observations");
		Check(!session.PublishStageContacts(0, first, contacts), "delayed fit cannot overwrite a new stage");

		const auto previous = session.SetSegment(0, true, contacts);
		const auto displayed = session.Advance(&owner, 0.0f);
		tracking.hands[0].sample.emplace();
		tracking.hands[0].posed = std::make_shared<PosedSurface>();
		contacts.hands[0]->depth = 0.07f;
		contacts.hands[1].reset();
		const auto restart = session.SetSegment(0, true, contacts);
		Check(restart != previous && displayed.stageRevision == previous && !tracking.HasHand(0, displayed.stageRevision, 0),
			"restarting the same clip invalidates its last sampled pose");
		Check(!tracking.HasHand(0, restart, 1) && tracking.HasHand(0, restart, 0) && !tracking.hands[0].posed && !tracking.hands[0].sample &&
			tracking.hands[0].depth == contacts.hands[0]->depth, "restarted hand uses its new fit before accumulating observations");
		Check(!session.PublishStageContacts(0, previous, contacts) && !session.PublishStageContacts(1, restart, contacts) &&
			session.PublishStageContacts(0, restart, contacts), "only the active stage occurrence can publish a resolved fit");
	});
	Run("prepared stages cannot bypass the frame admission gate", [] {
        for (bool held : {false,true}) {
            PlaybackSession session;
            auto first = Segment(2, 1);
            if (held) {
				first.hold = 1;
				first.timer = 1;
			}
            session.stages={first,Segment(3)};
            Check(session.SetSegment(0), "initial clip admitted");
            session.prepareStages=true;
            int owner=0;
            const auto tick=session.Advance(&owner,3);
            Check(tick.stage==0 && session.pendingSegment==1 && !session.ended, "automatic boundary requests preparation without sampling destination");
            Check(session.Advance(&owner,100).stage==0, "pending readiness holds source across updates");
            Check(!session.SetSegment(1), "ordinary stage setter cannot bypass preparation");
            Check(session.SetSegment(1,true) && session.pendingSegment==-1, "prepared commit releases stage request");
            Check(session.Advance(&owner,0.5f).stage==1, "new clip samples only after commit");
        }
	});
	Run("preparation preserves the sampled pose and cannot revive completed motion", [] {
		PlaybackSession session;
		session.stages = { Segment(2, 1), Segment(3) };
		Check(session.SetSegment(0), "initialize pending-pose test");
		session.prepareStages = true;
		int owner = 0;
		Near(session.Advance(&owner, 1.5f).SampleTime(1), 0.5f, "short participant wraps before preparation");
		Check(session.HoldForPreparation(true), "hold admitted source");
		session.speed = 0;
		Near(session.Advance(&owner, 100).SampleTime(1), 0.5f, "preparation preserves the displayed short-clip pose");
		Check(session.HoldForPreparation(false), "resume still-compatible source");
		Near(session.Advance(&owner, 100).time, 1.5f, "preparation does not clear the user's pause");
		session.speed = 1;
		const auto boundary = session.Advance(&owner, 0.5f);
		Check(boundary.holdEnd && session.pendingSegment == 1, "loop-end preparation clamps final pose");
		Check(!session.HoldForPreparation(false), "pending automatic destination cannot be silently resumed");
		Check(session.SetSegment(1, true), "commit required destination");
		Check(session.HoldForPreparation(false), "committed stage can release the hold");
		session.ended = true;
		Check(!session.HoldForPreparation(false), "ended motion cannot be resumed after refusal");
	});
	Run("skeleton targets validate player-only policy and isolate 1P/3P clip deduplication", [] {
		Check(SkeletonTargetAcceptsActor(SkeletonTarget::kThirdPerson, false) &&
			SkeletonTargetAcceptsActor(SkeletonTarget::kThirdPerson, true),
			"thirdPerson skeleton accepts both NPCs and the player");
		Check(SkeletonTargetAcceptsActor(SkeletonTarget::kFirstPerson, true) &&
			!SkeletonTargetAcceptsActor(SkeletonTarget::kFirstPerson, false),
			"firstPerson skeleton restricts binding to the player");

		PlaybackPlan plan;
		plan.stages.push_back({ { "shared.af", "shared.af" } });
		Check(HasValidRolePolicyShape(plan, 2), "empty skeletonTargets defaults validly");
		plan.skeletonTargets = { SkeletonTarget::kFirstPerson };
		Check(!HasValidRolePolicyShape(plan, 2), "mismatched skeletonTargets count is rejected");
		plan.skeletonTargets = { SkeletonTarget::kFirstPerson, static_cast<SkeletonTarget>(9) };
		Check(!HasValidRolePolicyShape(plan, 2), "unknown SkeletonTarget enum value is rejected");
		plan.skeletonTargets = { SkeletonTarget::kFirstPerson, SkeletonTarget::kThirdPerson };
		Check(HasValidRolePolicyShape(plan, 2), "valid per-role skeletonTargets pass shape check");

		std::vector<SkeletonTarget> loadedTargets;
		const auto stages = PreparePlaybackStages(plan, 2, [&](const AnimationClipSpec& spec) -> std::optional<PlaybackSession::ParticipantSlot> {
			loadedTargets.push_back(spec.skeleton);
			auto slot = DecodedClip(1.0f);
			slot.file = spec.resourcePath;
			return slot;
		});
		Check(stages && stages->size() == 1 && loadedTargets.size() == 2 &&
			loadedTargets[0] == SkeletonTarget::kFirstPerson &&
			loadedTargets[1] == SkeletonTarget::kThirdPerson,
			"same clip path on 1P and 3P roles decodes separately instead of colliding in dedup");
	});
	Run("SurfacePatch deep penetration stays monotonic and guards undersized posed spans", [] {
		SurfacePatch patch;
		patch.vertices.resize(3);
		patch.triangles.push_back({ 0, 1, 2 });
		const std::array<RE::NiPoint3, 3> posed{
			RE::NiPoint3{ -0.2f, -0.2f, 0.0f },
			RE::NiPoint3{  0.2f, -0.2f, 0.0f },
			RE::NiPoint3{  0.0f,  0.2f, 0.0f }
		};

		// Undersized posed span must fail safely instead of reading out of bounds.
		const std::array<RE::NiPoint3, 2> shortPosed{ posed[0], posed[1] };
		Check(!patch.OuterDepth(shortPosed, 0.0f, 0.0f).has_value(), "OuterDepth rejects undersized posed span");
		Check(!patch.Distance(shortPosed, { 0.0f, 0.0f, 0.01f }, 0.05f).has_value(), "Distance rejects undersized posed span");

		// Deep beneath the surface (past reach = 0.05m): Distance must return actual negative depth, not flat -reach.
		const auto shallow = patch.Distance(posed, { 0.0f, 0.0f, -0.08f }, 0.05f);
		const auto deeper = patch.Distance(posed, { 0.0f, 0.0f, -0.12f }, 0.05f);
		Check(shallow.has_value() && deeper.has_value(), "deep penetration beneath surface reports signed distance");
		Near(*shallow, -0.08f, "depth past reach returns exact negative penetration depth");
		Check(*deeper < *shallow, "deeper penetration stays strictly more negative instead of saturating at -reach");

		// HandDigit::Advance must open back out of deep penetration rather than stalling on zero slope.
		float closure = 0.9f;
		const float next = HandDigit::Advance(closure, [&](float c) {
			const float z = -0.15f * c;  // closing pushes deeper beneath z=0 surface
			return patch.Distance(posed, { 0.0f, 0.0f, z }, 0.05f);
		});
		Check(next < closure, "HandDigit::Advance opens digit out of deep penetration beyond reach");
	});
	Run("PosedSurface 2D grid matches brute-force OuterDepth and Distance", [] {
		// Build a curved multi-triangle mesh with overlapping folds.
		SurfacePatch patch;
		PosedSurface surface;
		constexpr int N = 10;
		for (int iy = 0; iy <= N; ++iy) {
			for (int ix = 0; ix <= N; ++ix) {
				const float x = -0.15f + 0.30f * (static_cast<float>(ix) / N);
				const float y = -0.12f + 0.24f * (static_cast<float>(iy) / N);
				const float z = 0.02f * std::cos(x * 10.0f) + 0.015f * std::sin(y * 12.0f);
				surface.posed.push_back({ x, y, z });
			}
		}
		// Add an overlapping upper fold covering part of the patch.
		const auto foldBase = static_cast<std::uint32_t>(surface.posed.size());
		surface.posed.push_back({ -0.05f, -0.05f, 0.04f });
		surface.posed.push_back({  0.08f, -0.04f, 0.05f });
		surface.posed.push_back({  0.02f,  0.06f, 0.06f });
		patch.vertices.resize(surface.posed.size());
		for (int iy = 0; iy < N; ++iy) {
			for (int ix = 0; ix < N; ++ix) {
				const auto i0 = static_cast<std::uint32_t>(iy * (N + 1) + ix);
				const auto i1 = i0 + 1;
				const auto i2 = i0 + (N + 1);
				const auto i3 = i2 + 1;
				patch.triangles.push_back({ i0, i1, i3 });
				patch.triangles.push_back({ i0, i3, i2 });
			}
		}
		patch.triangles.push_back({ foldBase, foldBase + 1, foldBase + 2 });
		surface.BuildGrid(patch);
		Check(surface.hasGrid, "PosedSurface builds 2D spatial grid for valid triangles");

		// Compare grid-accelerated queries against brute-force across interior, fold, boundary,
		// outside-within-reach, outside-beyond-reach, and deep-penetration points.
		const std::array<RE::NiPoint3, 10> probes{ {
			{  0.00f,  0.00f,  0.08f },  // above overlapping fold
			{  0.00f,  0.00f, -0.08f },  // deep penetration past reach
			{  0.00f,  0.00f,  0.01f },  // between lower sheet and upper fold
			{ -0.15f, -0.12f,  0.02f },  // exact min corner
			{  0.15f,  0.12f,  0.02f },  // exact max corner
			{  0.17f,  0.00f,  0.01f },  // outside XY but within 0.05m reach
			{  0.25f,  0.25f,  0.01f },  // outside XY and beyond reach
			{ -0.09f,  0.07f,  0.03f },  // general interior
			{  0.12f, -0.10f, -0.02f },  // shallow penetration
			{  0.03f,  0.02f,  0.055f }  // near fold surface
		} };
		for (const auto& p : probes) {
			const auto bruteD = patch.OuterDepth(surface.posed, p.x, p.y);
			const auto gridD = patch.OuterDepth(surface, p.x, p.y);
			Check(bruteD.has_value() == gridD.has_value(), "grid OuterDepth matches brute-force presence");
			if (bruteD && gridD) {
				Near(*gridD, *bruteD, "grid OuterDepth matches brute-force value");
			}
			const auto bruteDist = patch.Distance(surface.posed, p, 0.05f);
			const auto gridDist = patch.Distance(surface, p, 0.05f);
			Check(bruteDist.has_value() == gridDist.has_value(), "grid Distance matches brute-force presence");
			if (bruteDist && gridDist) {
				Near(*gridDist, *bruteDist, "grid Distance matches brute-force value");
			}
		}
		// With a wide reach, triangles occur in several visited cells. Preserve
		// the closest distance when falling back to a single pass over the patch.
		const RE::NiPoint3 wide{ 0.02f, 0.03f, 0.4f };
		const auto wideGrid = patch.Distance(surface, wide, 1.0f);
		const auto wideBrute = patch.Distance(surface.posed, wide, 1.0f);
		Check(wideGrid && wideBrute, "wide probe reaches the garment");
		if (wideGrid && wideBrute)
			Near(*wideGrid, *wideBrute, "wide probe returns nearest triangle");
	});
	Run("primary vtable checks bound both RTTI reads and the last slot", [] {
		alignas(std::uintptr_t) std::array<std::byte, 96> section{};
		const auto start = reinterpret_cast<std::uintptr_t>(section.data());
		const auto image = start - 0x100;
		const auto table = start + 64;
		std::array<std::uint32_t, 6> locator{ 1, 0, 0, 0, 0, 0x100 };
		const auto storeLocator = [&](std::uintptr_t address) {
			std::memcpy(section.data() + 64 - sizeof(address), &address, sizeof(address));
		};
		const auto check = [&](std::uintptr_t address, std::size_t lastSlot) {
			return OSF::Util::HasPrimaryVtable(section, image, address, lastSlot);
		};
		std::memcpy(section.data(), locator.data(), sizeof(locator));
		storeLocator(start);
		Check(check(table, 3), "primary vtable and final complete slot in section");
		Check(!check(table, 4) && !check(start, 0), "table range covers prefix and final slot");
		Check(!check(table + 1, 0) && !check(0, 0), "unaligned and null mappings rejected");
		storeLocator(start - 1);
		Check(!check(table, 0), "locator below the section rejected");
		storeLocator(start + section.size() - 4);
		Check(!check(table, 0), "truncated locator rejected");
		storeLocator(start);
		locator[1] = 8;
		std::memcpy(section.data(), locator.data(), sizeof(locator));
		Check(!check(table, 0), "secondary subobject vtable rejected");
		locator[1] = 0;
		locator[5] += 4;
		std::memcpy(section.data(), locator.data(), sizeof(locator));
		Check(!check(table, 0), "mismatched locator image offset rejected");
	});
	Run("model-node compose routes both first-person rig shapes", [] {
		Check(!Hooks::NeedsModelNodeCompose(0, false), "idle compose bypasses OSF");
		Check(Hooks::NeedsModelNodeCompose(1, false), "solo flat rig receives model-node composes");
		Check(!Hooks::NeedsModelNodeCompose(1, true), "solo NiNode rig composes through its fade hook");
		Check(Hooks::NeedsModelNodeCompose(2, true), "a 3P participant still composes alongside the 1P fade target");
	});
	Run("overlapping full-width garment folds bound the grid build cost", [] {
		PosedSurface surface;
		SurfacePatch patch;
		surface.posed = { { 0.f, 0.f, .1f }, { 1.f, 0.f, .1f }, { 0.f, 1.f, .1f } };
		patch.vertices.resize(3);
		patch.triangles.assign(8192, { 0, 1, 2 });
		surface.BuildGrid(patch);
		Check(!surface.hasGrid && surface.cellTriangles.empty(), "dense folds skip the duplicated triangle index");
		const auto depth = patch.OuterDepth(surface, .25f, .25f);
		const auto distance = patch.Distance(surface, { .25f, .25f, -.1f }, .05f);
		Check(depth && distance, "dense folds retain depth and deep penetration queries");
		if (depth && distance) {
			Near(*depth, .1f, "dense fold depth");
			Near(*distance, -.2f, "dense fold signed distance");
		}
	});
	Run("segment startTime enters mid-clip, skips earlier one-shot marks, and retains later and end marks", [] {
		PlaybackSession s;
		auto st = Segment(2.0f, 1);
		st.startTime = 0.75f;
		st.marks = {
			{ .seconds = 0.0f, .token = "before0" },
			{ .seconds = 0.50f, .token = "before50" },
			{ .seconds = 0.75f, .token = "exact75" },
			{ .seconds = 1.25f, .token = "after125" },
			{ .atEnd = true, .token = "atEnd" }
		};
		s.stages = { st };
		Check(s.SetSegment(0) != 0, "mid-clip startTime segment initializes");
		Near(s.GetPlaybackSnapshot().time, 0.75f, "clock seeds directly at startTime");
		s.Advance(&s, 0.25f);
		auto first = Drain(s);
		Check(first.size() == 1 && first[0].second == "exact75",
			"marks strictly before startTime are skipped while mark at exact startTime fires");
		s.Advance(&s, 0.50f);
		auto second = Drain(s);
		Check(second.size() == 1 && second[0].second == "after125", "later marks fire normally");
		s.Advance(&s, 0.60f);
		auto endMarks = Drain(s);
		Check(endMarks.size() == 1 && endMarks[0].second == "atEnd" && s.ended,
			"atEnd mark and one-shot completion trigger when the remainder finishes");

		PlaybackSession clamped;
		auto over = Segment(1.0f, 1);
		over.startTime = 5.0f;
		clamped.stages = { over };
		Check(clamped.SetSegment(0) != 0, "oversized startTime is accepted and clamped");
		Check(clamped.GetPlaybackSnapshot().time < 1.0f && clamped.GetPlaybackSnapshot().time > 0.999f,
			"oversized startTime clamps just inside duration without immediate wrap");
	});
	Run("playback snapshot reports 0-based loopIndex across wraps and stage resets", [] {
		PlaybackSession s;
		s.stages = { Segment(1.0f, 0), Segment(1.0f, 0) };
		Check(s.SetSegment(0) != 0, "looping stage initializes");
		Check(s.GetPlaybackSnapshot().loopIndex == 0, "loopIndex starts at zero");
		s.Advance(&s, 0.75f);
		Check(s.GetPlaybackSnapshot().loopIndex == 0, "loopIndex stays zero before first wrap");
		s.Advance(&s, 0.50f);
		Check(s.GetPlaybackSnapshot().loopIndex == 1, "loopIndex increments after first wrap");
		s.Advance(&s, 2.10f);
		Check(s.GetPlaybackSnapshot().loopIndex == 3, "multi-wrap advance accumulates loopIndex");
		Check(s.SetSegment(1) != 0, "changing stage resets loopIndex");
		Check(s.GetPlaybackSnapshot().loopIndex == 0, "new stage starts at loopIndex zero");
	});
	Run("SceneSpeedRamp interpolates linearly, clamps bounds, and cancels cleanly", [] {
		using OSF::Scene::SceneSpeedRamp;
		SceneSpeedRamp ramp;
		Check(!ramp.Start(1.0f, -0.5f, 100, 0.4f), "negative target speed is rejected");
		Check(!ramp.Start(1.0f, 1.5f, 100, -0.1f), "negative duration is rejected");
		Check(!ramp.Start(1.0f, std::numeric_limits<float>::quiet_NaN(), 100, 0.4f), "NaN target is rejected");
		Check(!ramp.Start(1.0f, 1.5f, 100, std::numeric_limits<float>::infinity()), "Inf duration is rejected");

		Check(ramp.Start(1.0f, 1.0f, 100, 0.4f) && !ramp.active, "equal start and target snaps without arming");
		Check(ramp.Start(1.0f, 2.0f, 100, 0.0f) && !ramp.active, "zero duration snaps without arming");
		Check(ramp.Start(0.8f, 1.6f, 1000, 0.4f) && ramp.active, "positive duration arms ramp");
		const auto atStart = ramp.Advance(1000);
		Near(atStart.speed, 0.8f, "same-frame advance stays at start speed");
		Check(!atStart.finished && ramp.active, "ramp stays active at start");
		const auto half = ramp.Advance(1200);
		Near(half.speed, 1.2f, "midpoint reaches halfway linearly");
		Check(!half.finished && ramp.active, "ramp stays active at midpoint");
		const auto end = ramp.Advance(1400);
		Near(end.speed, 1.6f, "end hits exact target speed");
		Check(end.finished && !ramp.active, "ramp deactivates at completion");

		Check(ramp.Start(1.0f, 250.0f, 2000, 0.2f) && ramp.active && ramp.to == 100.0f,
			"target speed clamps to engine maximum");
		ramp.Cancel();
		Check(!ramp.active, "Cancel immediately disarms an active ramp");
	});
	Run("PendingFollowUp survives intermediate edges, consumes once on terminal end, and cancels on interrupt/singleStage", [] {
		using OSF::Scene::PendingFollowUp;
		PendingFollowUp<std::string> follow;
		Check(!follow.Active(), "starts inactive");
		follow.Set("dest.node");
		Check(follow.Active(), "Set arms follow-up");

		// Non-terminal authored edge (wouldEnd = false) keeps the follow-up intact for bridge chains.
		Check(!follow.ConsumeOnCompletion(/*wouldEnd*/ false, /*interrupted*/ false, /*singleStage*/ false).has_value() &&
			follow.Active(), "intermediate authored edge preserves queued follow-up");

		// Single-stage emote end does not hijack termination.
		Check(!follow.ConsumeOnCompletion(/*wouldEnd*/ true, /*interrupted*/ false, /*singleStage*/ true).has_value() &&
			follow.Active(), "single-stage end skips follow-up consumption");

		// Terminal normal completion consumes once and disarms.
		const auto taken = follow.ConsumeOnCompletion(/*wouldEnd*/ true, /*interrupted*/ false, /*singleStage*/ false);
		Check(taken.has_value() && *taken == "dest.node" && !follow.Active(),
			"terminal completion consumes follow-up exactly once");
		Check(!follow.ConsumeOnCompletion(true, false, false).has_value(),
			"second completion does not replay consumed follow-up");

		// Interruption clears any queued follow-up without consuming it.
		follow.Set("other.node");
		Check(!follow.ConsumeOnCompletion(true, /*interrupted*/ true, false).has_value() && !follow.Active(),
			"interruption clears queued follow-up instead of chaining");

		// Explicit clear disarms cleanly.
		follow.Set("manual.node");
		follow.Clear();
		Check(!follow.Active(), "Clear disarms follow-up");
	});
	return OSF::Test::Finish("Playback session");
}
