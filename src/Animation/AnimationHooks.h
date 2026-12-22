#pragma once

#include <cstddef>
#include <cstdint>

namespace RE
{
	class BGSModelNode;
	class BSAnimationUpdateData;
	class BSFadeNode;
	class NiPoint3;
	class NiUpdateData;
	class TESObjectREFR;
}

namespace OSF::Animation::Hooks
{
	// Only the player can own a 1P graph. A published fade target means its
	// bones use the NiNode path; a 1P flat rig still needs model-node composes.
	constexpr bool NeedsModelNodeCompose(std::size_t a_graphCount, bool a_hasFirstPersonFadeTarget) noexcept
	{
		return a_graphCount > 1 || (a_graphCount == 1 && !a_hasFirstPersonFadeTarget);
	}

	using AnimUpdateHandler = void (*)(void* a_animManager, RE::BSAnimationUpdateData* a_updateData);
	using ModelNodeUpdateHandler = std::uint64_t (*)(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform);
	using FadeNodeUpdateHandler = void* (*)(
		RE::BSFadeNode* a_fadeNode, RE::NiUpdateData* a_updateData, bool a_selected);

	// Plugin load: verifies the AnimationManager and BGSModelNode primary vtables, stores the handlers and hooks
	// BGSModelNode::Update (vfunc 2), which compose clients attach to.
	void Install(
		AnimUpdateHandler      a_onAnimUpdate,
		ModelNodeUpdateHandler a_onModelNodeUpdate,
		FadeNodeUpdateHandler  a_onFadeNodeUpdate = nullptr);
	// kPostPostDataLoad: hooks AnimationManager::Update (vfunc 4) and BSFadeNode::Update / UpdateSelected
	// (vfuncs 73 / 74, used for first-person NiNode skeletons). SHiFT installs at kPostDataLoad and abandons most
	// of its features if vfunc 4 or 73 has left game code by then; installing later chains over it instead.
	void InstallUpdateHooks();

	// Both vtables verified and the compose hook live; the update hooks follow before any world loads.
	[[nodiscard]] bool Installed();
	[[nodiscard]] bool UpdateHooksInstalled();
	[[nodiscard]] bool FadeHooksInstalled();

	// Freezes playback while the console is open (pauses the world without setting isGameMenuPaused).
	void RegisterConsolePauseSink();

	[[nodiscard]] bool  IsPlaybackPaused();
	[[nodiscard]] float PlaybackDelta(const RE::BSAnimationUpdateData& a_updateData);

	void          CallOriginalAnimUpdate(void* a_animManager, RE::BSAnimationUpdateData* a_updateData);
	std::uint64_t CallOriginalModelNodeUpdate(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform);
	void* CallOriginalFadeNodeUpdate(
		RE::BSFadeNode* a_fadeNode, RE::NiUpdateData* a_updateData, bool a_selected);

	// Pins the compose root transform, logical location/heading, cull sphere, and near-camera fade flag.
	void ApplyComposeRootPin(
		void*               a_parentTransform,
		RE::TESObjectREFR&  a_refr,
		const RE::NiPoint3& a_pinWorld,
		const RE::NiPoint3& a_logicalWorld,
		bool                a_hasHeading,
		float               a_pinHeading);
}
