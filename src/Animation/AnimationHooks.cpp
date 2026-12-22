#include "Animation/AnimationHooks.h"
#include "Util/PrimaryVtable.h"

#include "REL/FHookStore.h"
#include "REL/THook.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <optional>

namespace OSF::Animation::Hooks
{
	namespace
	{
		using AnimUpdateHook = REL::THookVFT<void(void*, RE::BSAnimationUpdateData*)>;
		using ModelNodeUpdateHook = REL::THookVFT<std::uint64_t(RE::BGSModelNode*, void*, void*, void*)>;
		using FadeNodeUpdateHook = REL::THookVFT<void*(RE::BSFadeNode*, RE::NiUpdateData*)>;

		std::optional<AnimUpdateHook>& AnimUpdateHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<AnimUpdateHook> hook;
			return hook;
		}
		std::optional<ModelNodeUpdateHook>& ModelNodeUpdateHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<ModelNodeUpdateHook> hook;
			return hook;
		}
		std::optional<FadeNodeUpdateHook>& FadeNodeUpdateHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<FadeNodeUpdateHook> hook;
			return hook;
		}
		std::optional<FadeNodeUpdateHook>& FadeNodeUpdateSelectedHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<FadeNodeUpdateHook> hook;
			return hook;
		}
		AnimUpdateHandler                  g_onAnimUpdate{ nullptr };
		ModelNodeUpdateHandler             g_onModelNodeUpdate{ nullptr };
		FadeNodeUpdateHandler              g_onFadeNodeUpdate{ nullptr };

		constexpr std::size_t kUpdateVFuncIdx = 4;
		// AnimationManager's primary vtable. Pinned by ID: CommonLibSF regenerates RE::VTABLE arrays in an
		// arbitrary order, so [0] is not reliably the primary and slot 4 of a base-subobject vtable is unrelated.
		constexpr REL::ID kAnimationManagerVtbl{ 467920 };

		// sig (modelNode, &fadeNode->local, NiUpdateData*, outputTransform).
		constexpr std::size_t kModelNodeUpdateVFuncIdx = 2;
		// BGSModelNode's primary vtable, pinned by ID for the same reason as kAnimationManagerVtbl.
		constexpr REL::ID kBGSModelNodeVtbl{ 400534 };

		// BSFadeNode primary vtable: slot 73 = Update (ID 126944), slot 74 = UpdateSelected.
		constexpr std::size_t kFadeNodeUpdateVFuncIdx = 73;
		constexpr std::size_t kFadeNodeUpdateSelectedVFuncIdx = 74;
		constexpr REL::ID     kBSFadeNodeVtbl{ 472039 };

		// Cap (not floor), meters: the engine's near-camera fade distance scales with this radius, so a large
		// sphere hides partners when the orbit zooms in. Frustum safety comes from the torso-lifted center.
		constexpr float kPinCullRadius = 1.0f;
		// Lifts the cull-sphere center from the feet to the torso (meters, +Z).
		constexpr float kPinCullCenterUp = 1.0f;
		// BSFadeNode near-camera fade (+0x1B4, float: 1.0 = drawn, 0.0 = faded); held at 1.0 for pinned actors.
		constexpr std::ptrdiff_t kFadeNodeVisFlagOff = 0x1B4;

		bool IsGameMenuPaused()
		{
			if (auto* main = RE::Main::GetSingleton()) {
				return main->isGameMenuPaused;
			}
			return false;
		}

		std::atomic<bool> g_consoleOpen{ false };

		class ConsoleMenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			static ConsoleMenuSink* GetSingleton()
			{
				// Process lifetime: registered with RE::UI and never unregistered.
				static auto* const instance = new ConsoleMenuSink();
				return instance;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::MenuOpenCloseEvent& a_event,
				RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event.menuName == RE::Console::MENU_NAME) {
					g_consoleOpen.store(a_event.opening, std::memory_order_relaxed);
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		void AnimUpdateThunk(void* a_this, RE::BSAnimationUpdateData* a_updateData)
		{
			if (g_onAnimUpdate) {
				g_onAnimUpdate(a_this, a_updateData);
			} else {
				(*AnimUpdateHookSlot())(a_this, a_updateData);
			}
		}

		std::uint64_t ModelNodeUpdateThunk(
			RE::BGSModelNode* a_this, void* a_parentTransform, void* a_updateData, void* a_outputTransform)
		{
			if (g_onModelNodeUpdate) {
				return g_onModelNodeUpdate(a_this, a_parentTransform, a_updateData, a_outputTransform);
			}
			return (*ModelNodeUpdateHookSlot())(a_this, a_parentTransform, a_updateData, a_outputTransform);
		}

		void* FadeNodeUpdateThunk(RE::BSFadeNode* a_this, RE::NiUpdateData* a_updateData)
		{
			if (g_onFadeNodeUpdate) {
				return g_onFadeNodeUpdate(a_this, a_updateData, false);
			}
			return (*FadeNodeUpdateHookSlot())(a_this, a_updateData);
		}

		void* FadeNodeUpdateSelectedThunk(RE::BSFadeNode* a_this, RE::NiUpdateData* a_updateData)
		{
			if (g_onFadeNodeUpdate) {
				return g_onFadeNodeUpdate(a_this, a_updateData, true);
			}
			return (*FadeNodeUpdateSelectedHookSlot())(a_this, a_updateData);
		}
	}

	void Install(
		AnimUpdateHandler      a_onAnimUpdate,
		ModelNodeUpdateHandler a_onModelNodeUpdate,
		FadeNodeUpdateHandler  a_onFadeNodeUpdate)
	{
		if (Installed()) {
			return;
		}
		if (!Util::PrimaryVtableAddress(kAnimationManagerVtbl, kUpdateVFuncIdx)) {
			REX::ERROR("[Anim] AddressLib ID {} is not AnimationManager's primary vtable — refusing to hook "
					   "AnimationManager::Update (address library stale for this game version)",
				kAnimationManagerVtbl.id());
			return;
		}
		if (!Util::PrimaryVtableAddress(kBGSModelNodeVtbl, kModelNodeUpdateVFuncIdx)) {
			REX::ERROR("[Anim] AddressLib ID {} is not BGSModelNode's primary vtable — refusing to hook "
					   "BGSModelNode::Update (address library stale for this game version)",
				kBGSModelNodeVtbl.id());
			return;
		}

		g_onAnimUpdate = a_onAnimUpdate;
		g_onModelNodeUpdate = a_onModelNodeUpdate;
		g_onFadeNodeUpdate = a_onFadeNodeUpdate;
		auto& modelHook = ModelNodeUpdateHookSlot();
		modelHook.emplace("[Anim] BGSModelNode::Update", kBGSModelNodeVtbl, kModelNodeUpdateVFuncIdx, &ModelNodeUpdateThunk);
		modelHook->Enable();
	}

	void InstallUpdateHooks()
	{
		if (!Installed() || UpdateHooksInstalled()) {
			return;
		}
		// Capture the current targets so earlier plugins remain in the hook chain.
		auto& animHook = AnimUpdateHookSlot();
		animHook.emplace("[Anim] AnimationManager::Update", kAnimationManagerVtbl, kUpdateVFuncIdx, &AnimUpdateThunk);
		animHook->Enable();
		if (g_onFadeNodeUpdate) {
			if (Util::PrimaryVtableAddress(kBSFadeNodeVtbl, kFadeNodeUpdateSelectedVFuncIdx)) {
				auto& fadeHook = FadeNodeUpdateHookSlot();
				auto& fadeSelectedHook = FadeNodeUpdateSelectedHookSlot();
				fadeHook.emplace("[Anim] BSFadeNode::Update", kBSFadeNodeVtbl, kFadeNodeUpdateVFuncIdx, &FadeNodeUpdateThunk);
				fadeSelectedHook.emplace("[Anim] BSFadeNode::UpdateSelected", kBSFadeNodeVtbl, kFadeNodeUpdateSelectedVFuncIdx, &FadeNodeUpdateSelectedThunk);
				fadeHook->Enable();
				fadeSelectedHook->Enable();
			} else {
				REX::WARN("[Anim] AddressLib ID {} is not BSFadeNode's primary vtable — first-person NiNode stamping unavailable",
					kBSFadeNodeVtbl.id());
			}
		}
		if (FadeHooksInstalled()) {
			REX::TRACE("[Anim] installed AnimationManager::Update (vfunc {}) + BGSModelNode::Update (vfunc {}) + BSFadeNode::Update (vfuncs {}/{}) hooks",
				kUpdateVFuncIdx, kModelNodeUpdateVFuncIdx, kFadeNodeUpdateVFuncIdx, kFadeNodeUpdateSelectedVFuncIdx);
		} else {
			REX::TRACE("[Anim] installed AnimationManager::Update (vfunc {}) + BGSModelNode::Update (vfunc {}) hooks",
				kUpdateVFuncIdx, kModelNodeUpdateVFuncIdx);
		}
	}

	bool Installed()
	{
		const auto& modelHook = ModelNodeUpdateHookSlot();
		return modelHook && modelHook->GetEnabled();
	}

	bool UpdateHooksInstalled()
	{
		const auto& animHook = AnimUpdateHookSlot();
		return animHook && animHook->GetEnabled();
	}

	bool FadeHooksInstalled()
	{
		const auto& fadeHook = FadeNodeUpdateHookSlot();
		const auto& fadeSelectedHook = FadeNodeUpdateSelectedHookSlot();
		return fadeHook && fadeHook->GetEnabled() &&
		       fadeSelectedHook && fadeSelectedHook->GetEnabled();
	}

	void RegisterConsolePauseSink()
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::WARN("[Anim] console-pause sink not registered: RE::UI singleton null — the console will NOT freeze playback");
			return;
		}
		ui->RegisterSink<RE::MenuOpenCloseEvent>(ConsoleMenuSink::GetSingleton());
		REX::DEBUG("[Anim] registered console MenuOpenCloseEvent sink (freezes playback while the console is open)");
	}

	bool IsPlaybackPaused()
	{
		// Console pauses the world without setting isGameMenuPaused.
		return IsGameMenuPaused() || g_consoleOpen.load(std::memory_order_relaxed);
	}

	float PlaybackDelta(const RE::BSAnimationUpdateData& a_updateData)
	{
		if (IsPlaybackPaused()) {
			return 0.0f;
		}
		// After a menu pause the engine may report accumulated wall time; drop that catch-up spike.
		constexpr float kMaxUpdateStep = 0.1f;
		const float     dt = a_updateData.timeDelta;
		return (std::isfinite(dt) && dt >= 0.0f && dt <= kMaxUpdateStep) ? dt : 0.0f;
	}

	void CallOriginalAnimUpdate(void* a_animManager, RE::BSAnimationUpdateData* a_updateData)
	{
		(*AnimUpdateHookSlot())(a_animManager, a_updateData);
	}

	std::uint64_t CallOriginalModelNodeUpdate(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform)
	{
		return (*ModelNodeUpdateHookSlot())(a_modelNode, a_parentTransform, a_updateData, a_outputTransform);
	}

	void* CallOriginalFadeNodeUpdate(
		RE::BSFadeNode* a_fadeNode, RE::NiUpdateData* a_updateData, bool a_selected)
	{
		return a_selected
			? (*FadeNodeUpdateSelectedHookSlot())(a_fadeNode, a_updateData)
			: (*FadeNodeUpdateHookSlot())(a_fadeNode, a_updateData);
	}

	void ApplyComposeRootPin(
		void*               a_parentTransform,
		RE::TESObjectREFR&  a_refr,
		const RE::NiPoint3& a_pinWorld,
		const RE::NiPoint3& a_logicalWorld,
		bool                a_hasHeading,
		float               a_pinHeading)
	{
		float* root = reinterpret_cast<float*>(a_parentTransform);
		root[12] = a_pinWorld.x;  // NiTransform translation (+0x30)
		root[13] = a_pinWorld.y;
		root[14] = a_pinWorld.z;

		a_refr.data.location = a_logicalWorld;

		// Pin root rotation (overrides player camera heading / NPC look-at). NiMatrix3 rows at +0x00: root[r*4 + c].
		if (a_hasHeading) {
			const float c = std::cos(a_pinHeading);
			const float s = std::sin(a_pinHeading);
			root[0] = c;    root[1] = -s;   root[2] = 0.0f;
			root[4] = s;    root[5] = c;    root[6] = 0.0f;
			root[8] = 0.0f; root[9] = 0.0f; root[10] = 1.0f;
			// Logical heading too (root only affects rendering).
			a_refr.data.angle.z = a_pinHeading;
		}

		// Keep the cull sphere on the pin; worldBound follows the capsule (~0.3 m off) and pops on orbit.
		// fadeNode = local - 0x40; worldBound center +0x100, radius +0x10C; written after the bound pass.
		auto* fadeNode = reinterpret_cast<RE::NiAVObject*>(
			reinterpret_cast<std::byte*>(a_parentTransform) - offsetof(RE::NiAVObject, local));

		fadeNode->worldBound.center = { a_pinWorld.x, a_pinWorld.y, a_pinWorld.z + kPinCullCenterUp };
		fadeNode->worldBound.radius = std::min(fadeNode->worldBound.radius, kPinCullRadius);

		*reinterpret_cast<float*>(reinterpret_cast<std::byte*>(fadeNode) + kFadeNodeVisFlagOff) = 1.0f;
	}
}
