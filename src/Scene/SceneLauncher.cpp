#include "Scene/SceneLauncher.h"
#include "Profiling/Profile.h"

#include "Animation/GraphManager.h"
#include "Matchmaking/Matchmaker.h"
#include "Scene/AnchorResolve.h"
#include "Scene/SceneRuntime.h"
#include "UI/HudMessage.h"
#include "Util/ClipPath.h"
#include "Util/Math.h"

#include <cmath>
#include <format>

namespace OSF::Scene
{
	namespace
	{
		constexpr float kLoopScaleMax = 20.0f;

		bool ValidActors(const std::vector<RE::Actor*>& a_actors, const char* a_logTag)
		{
			if (a_actors.empty()) {
				REX::DEBUG("{}: no actors given", a_logTag);
				return false;
			}
			for (auto* actor : a_actors) {
				if (!actor) {
					REX::DEBUG("{}: null actor in list", a_logTag);
					return false;
				}
			}
			return true;
		}

		std::optional<std::int32_t> ResolveStage(const Registry::NodeDef& def,
			const DefLaunchOptions& options, const char* logTag)
		{
			if (!def.legacyScene.empty()) {
				if (options.stage <= 0 || (!def.legacyStages || def.legacyStages->empty()))
					return 0;
				if (options.stage >= 0 && static_cast<std::size_t>(options.stage) < def.legacyStages->size())
					return options.stage;
				return options.invalidStage == InvalidStagePolicy::kUseEntry ? std::optional<std::int32_t>(0) : std::nullopt;
			}
			if (options.stage >= 0 && static_cast<std::size_t>(options.stage) < def.stages.size())
				return options.stage;
			REX::WARN("{}: stage {} out of range for node '{}' ({} stages)", logTag, options.stage, def.id, def.stages.size());
			if (options.invalidStage == InvalidStagePolicy::kUseEntry && !def.stages.empty()) return 0;
			if (options.emitHud) UI::HudMessage::Error(std::format("node '{}' has no stage {}", def.id, options.stage));
			return std::nullopt;
		}
	}

	std::optional<float> OptHeadingRad(const LaunchOpts& a_opts)
	{
		return (!std::isfinite(a_opts.headingDeg) || a_opts.headingDeg < 0.0f)
			? std::nullopt
			: std::optional<float>(a_opts.headingDeg * Util::kDegToRadF);
	}

	SceneRuntime::AnchorOverride MakeAnchor(const LaunchOpts& a_opts)
	{
		return MakeAnchorAt(a_opts.anchor, OptHeadingRad(a_opts));
	}

	SceneRuntime::StartOverrides MakeOverrides(const LaunchOpts& a_opts)
	{
		auto over = MakeOverrides(a_opts.playerInputLockMode, a_opts.sceneControlsMode,
			a_opts.fadeMode, a_opts.followActorMode, a_opts.camera, a_opts.loopScale);
		over.legacyStripMode = a_opts.legacyStripMode;
		over.anchorRef = a_opts.anchor;
		over.anchorBase = MakeAnchor(a_opts);
		return over;
	}

	SceneRuntime::StartOverrides MakeOverrides(std::int32_t a_playerInputLockMode,
		std::int32_t a_sceneControlsMode, std::int32_t a_fadeMode, std::int32_t a_followActorMode,
		std::string_view a_camera, float a_loopScale)
	{
		SceneRuntime::StartOverrides over{};
		const auto triState = [](std::int32_t a_v) -> std::optional<bool> {
			if (a_v == 1) {
				return true;
			}
			if (a_v == 0) {
				return false;
			}
			return std::nullopt;
		};
		over.playerInputLock = triState(a_playerInputLockMode);
		over.sceneControls = triState(a_sceneControlsMode);
		over.fade = triState(a_fadeMode);
		if (const auto followActor = triState(a_followActorMode)) {
			over.worldPlacement = Animation::WorldPlacementFromFollowActor(*followActor);
		}
		if (!a_camera.empty()) {
			over.camera = std::string(a_camera);
		}
		float ls = a_loopScale;
		if (!(ls > 0.0f)) {  // also catches NaN
			ls = 1.0f;
		} else if (ls > kLoopScaleMax) {
			ls = kLoopScaleMax;
		}
		over.loopScale = ls;
		return over;
	}

	DefLaunchOptions MakeDefLaunchOptions(const LaunchOpts& a_opts)
	{
		DefLaunchOptions launch;
		launch.overrides = MakeOverrides(a_opts.playerInputLockMode, a_opts.sceneControlsMode,
			a_opts.fadeMode, a_opts.followActorMode, a_opts.camera, a_opts.loopScale);
		launch.overrides.legacyStripMode = a_opts.legacyStripMode;
		launch.overrides.anchorRef = a_opts.anchor;
		launch.anchorRef = a_opts.anchor;
		launch.headingRad = OptHeadingRad(a_opts);
		launch.stage = a_opts.stage;
		launch.speed = a_opts.speed;
		return launch;
	}

	std::int32_t LaunchDef(std::string_view a_sceneId, const std::vector<RE::Actor*>& a_actors,
		const DefLaunchOptions& a_opts, const char* a_logTag, const std::vector<std::string>* a_roles)
	{
		OSF_PROFILE_SCOPE("Launch.Def");
		if (!ValidActors(a_actors, a_logTag)) {
			return 0;
		}
		const auto& registry = Registry::ContentRegistry::GetSingleton();
		const auto def = registry.Find(a_sceneId);
		if (!def) {
			REX::ERROR("{}: no scene '{}'", a_logTag, a_sceneId);
			return 0;
		}
		const auto stage = ResolveStage(*def, a_opts, a_logTag);
		if (!stage) {
			return 0;
		}
		auto anchorDef = def;
		if (def->legacyStages && !def->legacyStages->empty() && *stage > 0 &&
			static_cast<std::size_t>(*stage) < def->legacyStages->size()) {
			if (const auto stageDef = registry.Find((*def->legacyStages)[*stage], def)) {
				anchorDef = stageDef;
			}
		}
		auto anchor = a_opts.worldAnchor;
		if (a_opts.anchorRef || anchorDef->RequiresAnchor()) {
			const auto resolved = ResolveSceneAnchor(anchorDef->id, a_opts.anchorRef, a_opts.headingRad, a_opts.emitHud);
			if (!resolved) {
				return 0;
			}
			anchor = *resolved;
		}
		auto& rt = SceneRuntime::GetSingleton();
		auto overrides = a_opts.overrides;
		overrides.anchorRef = a_opts.anchorRef;
		overrides.anchorBase = MakeAnchorAt(a_opts.anchorRef, a_opts.headingRad);
		if (a_opts.speed) overrides.speed = a_opts.speed;
		return rt.Start(def, *stage, a_actors, anchor, overrides, a_roles);
	}

	std::int32_t LaunchFiles(const std::vector<RE::Actor*>& a_actors, const std::vector<std::string>& a_files,
		float a_speed, float a_blendIn, const SceneRuntime::AnchorOverride& a_anchor,
		const SceneRuntime::StartOverrides& a_overrides,
		std::vector<Animation::ParticipantPlacement> a_placements)
	{
		if (a_actors.empty() || a_actors.size() != a_files.size()) {
			return 0;
		}
		Animation::PlaybackPlan          plan;
		Animation::PlaybackPlan::Segment stage;
		stage.files.reserve(a_files.size());
		stage.animIds.reserve(a_files.size());
		for (const auto& spec : a_files) {
			auto [file, animId] = Util::SplitRuntimeClipSpec(spec);
			stage.files.push_back(std::move(file));
			stage.animIds.push_back(std::move(animId));
		}
		if (!a_placements.empty()) {
			stage.placements = std::move(a_placements);
		}
		stage.loops = 0;  // one synthetic holding stage
		plan.stages.push_back(std::move(stage));
		plan.speed = a_speed;
		plan.blendIn = a_blendIn;
		return SceneRuntime::GetSingleton().StartFromPlan(a_actors, std::move(plan), 0, a_anchor, a_overrides);
	}

	std::int32_t LaunchMatched(const std::vector<RE::Actor*>& a_actors, const Matchmaking::TagQuery& a_query,
		const LaunchOpts& a_opts, const char* a_logTag, Matchmaking::AnchorMode a_mode)
	{
		return LaunchMatched(a_actors, a_query, {}, MakeDefLaunchOptions(a_opts), a_logTag, a_mode);
	}

	std::int32_t LaunchMatched(const std::vector<RE::Actor*>& a_actors, const Matchmaking::TagQuery& a_query,
		const Matchmaking::RoleConstraints& a_roles, DefLaunchOptions a_launch, const char* a_logTag,
		Matchmaking::AnchorMode a_mode)
	{
		if (!ValidActors(a_actors, a_logTag)) {
			return 0;
		}
		if (!Matchmaking::RoleConstraintsFit(a_roles, a_actors.size())) {
			REX::WARN("{}: {} role constraint(s) for {} actor(s) — pass none or one per actor",
				a_logTag, a_roles.size(), a_actors.size());
			return 0;
		}
		auto pick = Matchmaking::Pick(a_actors, a_query, a_launch.anchorRef, a_mode, a_roles);
		if (!pick) {
			REX::DEBUG("{}: no matching animation found for the given tags/actors", a_logTag);
			if (a_launch.emitHud) {
				UI::HudMessage::Error("no matching animation for the given tags/actors");
			}
			return 0;
		}
		std::vector<RE::Actor*> ordered(pick->order.size());
		for (size_t slot = 0; slot < pick->order.size(); slot++) {
			ordered[slot] = a_actors[pick->order[slot]];
		}
		const bool anchored = a_launch.anchorRef != nullptr;
		a_launch.stage = 0;  // Matchmade starts have always entered at the authored entry.
		const std::int32_t handle = LaunchDef(pick->id, ordered, a_launch, a_logTag);
		if (handle) {
			REX::DEBUG("{}: matched '{}' handle {:#010x}{}", a_logTag, pick->id, handle, anchored ? " (anchored)" : "");
		} else {
			REX::WARN("{}: could not start matched scene '{}'", a_logTag, pick->id);
			if (a_launch.emitHud) {
				UI::HudMessage::Error(std::format("could not start scene '{}'", pick->id));
			}
		}
		return handle;
	}
}
