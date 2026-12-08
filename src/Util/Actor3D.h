#pragma once

#include "Animation/Scene.h"

namespace RE
{
	class BSFadeNode;
	class NiAVObject;
	class TESObjectREFR;

	template <class T>
	class NiPointer;
}

namespace OSF::Util
{
	// Verifies vtable/AddressLib compatibility for GetAsFadeNode and first-person scene graph helpers.
	// Call once at SFSE_PLUGIN_LOAD.
	void InitializeSceneGraphSupport(bool a_verifiedGameVersion);
	[[nodiscard]] bool FadeNodeCastAvailable() noexcept;
	[[nodiscard]] bool FirstPersonSceneGraphAvailable() noexcept;

	// Resolves loadedData->data3D for 3P, or PlayerCharacter::Get3D(true) for 1P (player only).
	[[nodiscard]] ::RE::NiPointer<::RE::NiAVObject> ResolveActor3D(
		::RE::TESObjectREFR* a_refr,
		Animation::SkeletonTarget a_target = Animation::SkeletonTarget::kThirdPerson);

	[[nodiscard]] ::RE::BSFadeNode* GetAsFadeNode(::RE::NiAVObject* a_object);

	// Marks or clears cloned BSGeometry (ID 147296) and nested BSFadeNode (ID 126965) 1P render flags 0x0008 + 0x1000.
	void ApplyFirstPersonRenderFlags(::RE::NiAVObject* a_root, bool a_enable = true);

	// Forces an immediate world-transform/bounds update (zeroed NiUpdateData flags).
	void UpdateSubtree(::RE::NiAVObject* a_root);

	// Synchronously registers newly attached geometry with the owning fade node's renderer Model (ID 126963).
	void RegisterFadeNodeModel(::RE::BSFadeNode* a_fadeNode);
}
