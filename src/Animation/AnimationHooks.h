#pragma once

#include <cstdint>

namespace RE
{
	class BGSModelNode;
	class BSAnimationUpdateData;
	class NiPoint3;
	class TESObjectREFR;
}

namespace OSF::Animation::Hooks
{
	using AnimUpdateHandler = void (*)(void* a_animManager, RE::BSAnimationUpdateData* a_updateData);
	using ModelNodeUpdateHandler = std::uint64_t (*)(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform);

	// Installs primary-vtable-verified hooks on AnimationManager::Update (vfunc 4) and BGSModelNode::Update (vfunc 2).
	void Install(AnimUpdateHandler a_onAnimUpdate, ModelNodeUpdateHandler a_onModelNodeUpdate);
	[[nodiscard]] bool Installed();

	// Freezes playback while the console is open (pauses the world without setting isGameMenuPaused).
	void RegisterConsolePauseSink();

	[[nodiscard]] bool  IsPlaybackPaused();
	[[nodiscard]] float PlaybackDelta(const RE::BSAnimationUpdateData& a_updateData);

	void          CallOriginalAnimUpdate(void* a_animManager, RE::BSAnimationUpdateData* a_updateData);
	std::uint64_t CallOriginalModelNodeUpdate(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform);

	// Pins the compose root transform, logical location/heading, cull sphere, and near-camera fade flag.
	void ApplyComposeRootPin(
		void*               a_parentTransform,
		RE::TESObjectREFR&  a_refr,
		const RE::NiPoint3& a_pinWorld,
		const RE::NiPoint3& a_logicalWorld,
		bool                a_hasHeading,
		float               a_pinHeading);
}
