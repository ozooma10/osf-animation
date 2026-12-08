#include "pch.h"

#include "Util/Actor3D.h"
#include "Util/SceneGraph.h"

#include "RE/B/BSFadeNode.h"
#include "RE/N/NiSmartPointer.h"
#include "RE/N/NiNode.h"
#include "RE/N/NiUpdateData.h"
#include "RE/P/PlayerCharacter.h"
#include "RE/T/TESBoundObject.h"
#include "RE/T/TESObjectREFR.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace OSF::Util
{
    namespace
    {
        constexpr std::size_t kGetAsFadeNodeVFuncSlot = 7;
        constexpr std::size_t kPlayerGet3DVFuncSlot = 0xAB;

        constexpr REL::ID kBSFadeNodeVtbl{ 472039 };
        constexpr REL::ID kBSFadeNodeGetAsFadeNodeId{ 37610 };
        constexpr REL::ID kSetGeometry1PFlagId{ 147296 };
        constexpr REL::ID kSetModel1PFlagId{ 126965 };
        constexpr REL::ID kRegisterFadeNodeModelId{ 126963 };

        std::atomic<bool>           g_fadeNodeCastAvailable{ false };
        std::atomic<bool>           g_firstPersonSceneGraphAvailable{ false };
        std::atomic<std::uintptr_t> g_playerPrimaryVtbl{ 0 };

        // MSVC RTTI: vtable[-1] is the complete-object locator, whose second dword is the subobject offset.
        bool IsPrimaryVtable(REL::ID a_id) noexcept
        {
            if (a_id.id() == 0) {
                return false;
            }
            const auto vtbl = REL::Relocation<std::uintptr_t>{ a_id }.address();
            if (!vtbl) {
                return false;
            }
            const auto* locator = *reinterpret_cast<const std::uint32_t* const*>(vtbl - sizeof(void*));
            return locator && locator[1] == 0;
        }
    }

    void InitializeSceneGraphSupport(bool a_verifiedGameVersion)
    {
        bool fadeCastOk = false;
        if (IsPrimaryVtable(kBSFadeNodeVtbl)) {
            const auto* vtbl = reinterpret_cast<const std::uintptr_t*>(kBSFadeNodeVtbl.address());
            const auto  expected = REL::Relocation<std::uintptr_t>{ kBSFadeNodeGetAsFadeNodeId }.address();
            if (vtbl && expected && vtbl[kGetAsFadeNodeVFuncSlot] == expected) {
                fadeCastOk = true;
            } else {
                REX::ERROR("[Scene] BSFadeNode vtable slot {} mismatch (vtbl ID {}, expected ID {}) — GetAsFadeNode disabled",
                    kGetAsFadeNodeVFuncSlot, kBSFadeNodeVtbl.id(), kBSFadeNodeGetAsFadeNodeId.id());
            }
        } else {
            REX::ERROR("[Scene] AddressLib ID {} is not BSFadeNode's primary vtable — GetAsFadeNode disabled",
                kBSFadeNodeVtbl.id());
        }
        g_fadeNodeCastAvailable.store(fadeCastOk, std::memory_order_release);

        bool firstPersonOk = false;
        std::uintptr_t playerPrimaryVtbl = 0;
        if (a_verifiedGameVersion && fadeCastOk) {
            for (const auto& vtblId : ::RE::VTABLE::PlayerCharacter) {
                if (IsPrimaryVtable(vtblId)) {
                    const auto addr = REL::Relocation<std::uintptr_t>{ vtblId }.address();
                    const auto* vtbl = reinterpret_cast<const std::uintptr_t*>(addr);
                    if (vtbl && vtbl[kPlayerGet3DVFuncSlot] != 0) {
                        playerPrimaryVtbl = addr;
                    }
                    break;
                }
            }
            const bool rendererIdsOk =
                REL::Relocation<std::uintptr_t>{ kSetGeometry1PFlagId }.address() != 0 &&
                REL::Relocation<std::uintptr_t>{ kSetModel1PFlagId }.address() != 0 &&
                REL::Relocation<std::uintptr_t>{ kRegisterFadeNodeModelId }.address() != 0;
            firstPersonOk = playerPrimaryVtbl != 0 && rendererIdsOk;
            if (!firstPersonOk) {
                REX::WARN("[Scene] first-person scene graph compatibility check failed (playerVtbl={:#x}, rendererIds={})",
                    playerPrimaryVtbl, rendererIdsOk);
            }
        }
        g_playerPrimaryVtbl.store(playerPrimaryVtbl, std::memory_order_release);
        g_firstPersonSceneGraphAvailable.store(firstPersonOk, std::memory_order_release);
    }

    bool FadeNodeCastAvailable() noexcept
    {
        return g_fadeNodeCastAvailable.load(std::memory_order_acquire);
    }

    bool FirstPersonSceneGraphAvailable() noexcept
    {
        return g_firstPersonSceneGraphAvailable.load(std::memory_order_acquire);
    }

    ::RE::NiPointer<::RE::NiAVObject> ResolveActor3D(
        ::RE::TESObjectREFR* a_refr, Animation::SkeletonTarget a_target)
    {
        ::RE::NiPointer<::RE::NiAVObject> root;
        if (!a_refr) {
            return root;
        }
        if (a_target == Animation::SkeletonTarget::kFirstPerson) {
            if (!g_firstPersonSceneGraphAvailable.load(std::memory_order_acquire)) {
                return root;
            }
            auto* player = ::RE::PlayerCharacter::GetSingleton();
            if (!player || a_refr != static_cast<::RE::TESObjectREFR*>(player)) {
                return root;
            }
            const auto expectedVtbl = g_playerPrimaryVtbl.load(std::memory_order_relaxed);
            const auto liveVtbl = *reinterpret_cast<const std::uintptr_t*>(a_refr);
            if (!expectedVtbl || liveVtbl != expectedVtbl) {
                return root;
            }
            // TESObjectREFR::Get3D(bool a_firstPerson) at vtable slot 0xAB (1.16.244 PlayerCharacter: 0x141A3EBE0).
            using Get3DFn = ::RE::NiPointer<::RE::NiAVObject>* (*)(
                ::RE::TESObjectREFR*, ::RE::NiPointer<::RE::NiAVObject>*, bool);
            auto* vtbl = reinterpret_cast<void**>(liveVtbl);
            if (vtbl[kPlayerGet3DVFuncSlot]) {
                reinterpret_cast<Get3DFn>(vtbl[kPlayerGet3DVFuncSlot])(a_refr, &root, true);
            }
            return root;
        }
        const auto loaded = a_refr->loadedData.LockRead();
        if (*loaded) {
            root = (*loaded)->data3D;
        }
        return root;
    }

    ::RE::BSFadeNode* GetAsFadeNode(::RE::NiAVObject* a_object)
    {
        if (!a_object || !g_fadeNodeCastAvailable.load(std::memory_order_acquire)) {
            return nullptr;
        }
        // NiObject::GetAsFadeNode() at vtable slot 7 (1.16.244 ID 37610 on BSFadeNode).
        using GetAsFadeNodeFn = ::RE::BSFadeNode* (*)(::RE::NiObject*);
        auto* vtbl = *reinterpret_cast<void***>(a_object);
        return (vtbl && vtbl[kGetAsFadeNodeVFuncSlot])
            ? reinterpret_cast<GetAsFadeNodeFn>(vtbl[kGetAsFadeNodeVFuncSlot])(a_object)
            : nullptr;
    }

    void ApplyFirstPersonRenderFlags(::RE::NiAVObject* a_root, bool a_enable)
    {
        if (!a_root || !g_firstPersonSceneGraphAvailable.load(std::memory_order_acquire)) {
            return;
        }
        // 1.16.244 renderer 1P flags: 0x0008 (first-person layer/FOV) + 0x1000 (1P depth/view).
        static const REL::Relocation<void (*)(::RE::NiAVObject*, std::uint16_t, bool)> setGeometryFlag{ kSetGeometry1PFlagId };
        static const REL::Relocation<void (*)(::RE::BSFadeNode*, std::uint16_t, bool)> setModelFlag{ kSetModel1PFlagId };

        std::vector<::RE::NiAVObject*> stack;
        stack.reserve(16);
        stack.push_back(a_root);
        std::size_t geomCount = 0;
        std::size_t fadeCount = 0;
        while (!stack.empty()) {
            auto* obj = stack.back();
            stack.pop_back();
            if (!obj) {
                continue;
            }
            if (auto* geom = obj->GetAsBSGeometry()) {
                setGeometryFlag(geom, 0x0008u, a_enable);
                setGeometryFlag(geom, 0x1000u, a_enable);
                ++geomCount;
                continue;
            }
            if (auto* fade = GetAsFadeNode(obj)) {
                setModelFlag(fade, 0x0008u, a_enable);
                setModelFlag(fade, 0x1000u, a_enable);
                ++fadeCount;
            }
            if (auto* node = obj->GetAsNiNode(); node && node->children) {
                for (std::uint16_t i = 0; i < node->childrenSize; ++i) {
                    if (auto* child = node->children[i]) {
                        stack.push_back(child);
                    }
                }
            }
        }
        REX::DEBUG("[Scene] {} 1P render flags (0x1008) on {} geometry node(s), {} fade node(s)",
            a_enable ? "applied" : "cleared", geomCount, fadeCount);
    }

    void UpdateSubtree(::RE::NiAVObject* a_root)
    {
        if (!a_root) {
            return;
        }
        ::RE::NiUpdateData data{};
        data.flags = 0;
        data.flags2 = 0;
        data.flags3 = 0;
        a_root->Update(&data);
    }

    void RegisterFadeNodeModel(::RE::BSFadeNode* a_fadeNode)
    {
        if (!a_fadeNode || !g_firstPersonSceneGraphAvailable.load(std::memory_order_acquire)) {
            return;
        }
        static const REL::Relocation<void (*)(::RE::BSFadeNode*)> registerModel{ kRegisterFadeNodeModelId };
        registerModel(a_fadeNode);
        REX::TRACE("[Scene] RegisterFadeNodeModel fade={}", static_cast<const void*>(a_fadeNode));
    }
}

namespace OSF::RE
{
    namespace
    {
        bool Fail(std::string* a_err, const char* a_message)
        {
            if (a_err) {
                *a_err = a_message;
            }
            return false;
        }

        bool WouldCreateCycle(const ::RE::NiNode* a_parent, const ::RE::NiAVObject* a_child)
        {
            for (const auto* node = a_parent; node; node = node->parent) {
                if (node == a_child) {
                    return true;
                }
            }
            return false;
        }
    }

    bool AttachChild(::RE::NiNode* a_parent, ::RE::NiAVObject* a_child, std::string* a_err)
    {
        if (!a_parent || !a_child) {
            return Fail(a_err, "null parent/child");
        }
        if (a_child->parent) {
            return Fail(a_err, "child already has a parent (use Reparent)");
        }
        if (WouldCreateCycle(a_parent, a_child)) {
            return Fail(a_err, "attach would create a cycle");
        }

        a_parent->AttachChild(a_child, true);
        return a_child->parent == a_parent || Fail(a_err, "AttachChild did not attach the child");
    }

    bool DetachChild(::RE::NiNode* a_parent, ::RE::NiAVObject* a_child, std::string* a_err)
    {
        if (!a_parent || !a_child) {
            return Fail(a_err, "null parent/child");
        }
        if (a_child->parent != a_parent) {
            return Fail(a_err, "child does not belong to this parent");
        }

        // Holds the parent's reference so the child survives until return.
        ::RE::NiPointer<::RE::NiAVObject> transferred;
        a_parent->DetachChild(a_child, transferred);
        return !a_child->parent || Fail(a_err, "DetachChild did not detach the child");
    }

    bool Reparent(::RE::NiAVObject* a_child, ::RE::NiNode* a_newParent, std::string* a_err)
    {
        if (!a_child || !a_newParent) {
            return Fail(a_err, "null child/newParent");
        }
        if (a_child->parent == a_newParent) {
            return Fail(a_err, "child already attached to newParent");
        }
        if (WouldCreateCycle(a_newParent, a_child)) {
            return Fail(a_err, "reparent would create a cycle");
        }

        // AttachChild detaches from the old parent first, which may drop the last reference.
        const ::RE::NiPointer<::RE::NiAVObject> keepAlive{ a_child };
        a_newParent->AttachChild(a_child, true);
        return a_child->parent == a_newParent || Fail(a_err, "AttachChild did not reparent the child");
    }

    bool CreateWorldModelVisual(::RE::TESBoundObject* a_form,
        ::RE::NiPointer<::RE::NiAVObject>& a_out, std::string* a_err)
    {
        a_out.reset();
        if (!a_form) {
            return Fail(a_err, "null form");
        }

        a_form->Clone3D(nullptr, a_out);
        if (!a_out) {
            return Fail(a_err, "Clone3D produced no visual (model not loadable for this form?)");
        }
        if (a_out->parent) {
            a_out.reset();
            return Fail(a_err, "Clone3D result is already parented");
        }
        return true;
    }
}
