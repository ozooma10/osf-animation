#include "Animation/AnimationHooks.h"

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

		std::optional<AnimUpdateHook>      g_animUpdateHook;
		std::optional<ModelNodeUpdateHook> g_modelNodeUpdateHook;
		AnimUpdateHandler                  g_onAnimUpdate{ nullptr };
		ModelNodeUpdateHandler             g_onModelNodeUpdate{ nullptr };

		constexpr std::size_t kUpdateVFuncIdx = 4;
		// AnimationManager's primary vtable. Pinned by ID: CommonLibSF regenerates RE::VTABLE arrays in an
		// arbitrary order, so [0] is not reliably the primary and slot 4 of a base-subobject vtable is unrelated.
		constexpr REL::ID kAnimationManagerVtbl{ 467920 };

		// sig (modelNode, &fadeNode->local, NiUpdateData*, outputTransform).
		constexpr std::size_t kModelNodeUpdateVFuncIdx = 2;
		// BGSModelNode's primary vtable, pinned by ID for the same reason as kAnimationManagerVtbl.
		constexpr REL::ID kBGSModelNodeVtbl{ 400534 };

		// Cap (not floor), meters: the engine's near-camera fade distance scales with this radius, so a large
		// sphere hides partners when the orbit zooms in. Frustum safety comes from the torso-lifted center.
		constexpr float kPinCullRadius = 1.0f;
		// Lifts the cull-sphere center from the feet to the torso (meters, +Z).
		constexpr float kPinCullCenterUp = 1.0f;
		// BSFadeNode near-camera fade (+0x1B4, float: 1.0 = drawn, 0.0 = faded); held at 1.0 for pinned actors.
		constexpr std::ptrdiff_t kFadeNodeVisFlagOff = 0x1B4;

		// MSVC RTTI: vtable[-1] is the complete-object locator, whose second dword is the subobject offset.
		bool IsPrimaryVtable(REL::ID a_id)
		{
			const auto  vtbl = REL::Relocation<std::uintptr_t>{ a_id }.address();
			const auto* locator = *reinterpret_cast<const std::uint32_t* const*>(vtbl - sizeof(void*));
			return locator && locator[1] == 0;
		}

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
				static ConsoleMenuSink instance;
				return &instance;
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
				(*g_animUpdateHook)(a_this, a_updateData);
			}
		}

		std::uint64_t ModelNodeUpdateThunk(
			RE::BGSModelNode* a_this, void* a_parentTransform, void* a_updateData, void* a_outputTransform)
		{
			if (g_onModelNodeUpdate) {
				return g_onModelNodeUpdate(a_this, a_parentTransform, a_updateData, a_outputTransform);
			}
			return (*g_modelNodeUpdateHook)(a_this, a_parentTransform, a_updateData, a_outputTransform);
		}
	}

	void Install(AnimUpdateHandler a_onAnimUpdate, ModelNodeUpdateHandler a_onModelNodeUpdate)
	{
		if (Installed()) {
			return;
		}
		if (!IsPrimaryVtable(kAnimationManagerVtbl)) {
			REX::ERROR("[Anim] AddressLib ID {} is not AnimationManager's primary vtable — refusing to hook "
					   "AnimationManager::Update (address library stale for this game version)",
				kAnimationManagerVtbl.id());
			return;
		}
		if (!IsPrimaryVtable(kBGSModelNodeVtbl)) {
			REX::ERROR("[Anim] AddressLib ID {} is not BGSModelNode's primary vtable — refusing to hook "
					   "BGSModelNode::Update (address library stale for this game version)",
				kBGSModelNodeVtbl.id());
			return;
		}

		g_onAnimUpdate = a_onAnimUpdate;
		g_onModelNodeUpdate = a_onModelNodeUpdate;
		// Capture the current targets so earlier plugins remain in the hook chain.
		g_animUpdateHook.emplace("[Anim] AnimationManager::Update", kAnimationManagerVtbl, kUpdateVFuncIdx, &AnimUpdateThunk);
		g_modelNodeUpdateHook.emplace("[Anim] BGSModelNode::Update", kBGSModelNodeVtbl, kModelNodeUpdateVFuncIdx, &ModelNodeUpdateThunk);
		g_animUpdateHook->Enable();
		g_modelNodeUpdateHook->Enable();
		REX::TRACE("[Anim] installed AnimationManager::Update (vfunc {}) + BGSModelNode::Update (vfunc {}) hooks",
			kUpdateVFuncIdx, kModelNodeUpdateVFuncIdx);
	}

	bool Installed()
	{
		return g_animUpdateHook && g_animUpdateHook->GetEnabled() &&
		       g_modelNodeUpdateHook && g_modelNodeUpdateHook->GetEnabled();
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
		(*g_animUpdateHook)(a_animManager, a_updateData);
	}

	std::uint64_t CallOriginalModelNodeUpdate(
		RE::BGSModelNode* a_modelNode, void* a_parentTransform, void* a_updateData, void* a_outputTransform)
	{
		return (*g_modelNodeUpdateHook)(a_modelNode, a_parentTransform, a_updateData, a_outputTransform);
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
