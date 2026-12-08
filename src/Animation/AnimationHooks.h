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

	// Installs primary-vtable-verified hooks on AnimationManager::Update (vfunc 4), BGSModelNode::Update (vfunc 2),
	// and BSFadeNode::Update / UpdateSelected (vfuncs 73 / 74, used for first-person NiNode skeletons).
	void Install(
		AnimUpdateHandler      a_onAnimUpdate,
		ModelNodeUpdateHandler a_onModelNodeUpdate,
		FadeNodeUpdateHandler  a_onFadeNodeUpdate = nullptr);
	[[nodiscard]] bool Installed();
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
