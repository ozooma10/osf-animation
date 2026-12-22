// Fixture-less teardown test for REL::THookVFT (real AnimationHooks.cpp slots) and REL::THook (CALL5).
// Installs all 4 AnimationHooks.cpp VFT hooks + a CALL5 hook through function-local HookSlot()
// accessors, verifies interception and original forwarding, and intentionally exits main() WITHOUT
// resetting any hook so every ~optional<THook*>() -> FHookStore::Remove() runs during CRT atexit.
#include "Check.h"

#include "Animation/AnimationHooks.h"
#include "Util/PrimaryVtable.h"

#include "REL/FHookStore.h"
#include "REL/ID.h"
#include "REL/THook.h"
#include "REL/Trampoline.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#undef ERROR

using OSF::Test::Finish;

namespace
{
	constexpr std::uint64_t kAnimationManagerVtblId = 467920;
	constexpr std::uint64_t kBGSModelNodeVtblId = 400534;
	constexpr std::uint64_t kBSFadeNodeVtblId = 472039;
	constexpr std::uint64_t kSyntheticCallSiteId = 999001;

	constexpr std::size_t kUpdateVFuncIdx = 4;
	constexpr std::size_t kModelNodeUpdateVFuncIdx = 2;
	constexpr std::size_t kFadeNodeUpdateVFuncIdx = 73;
	constexpr std::size_t kFadeNodeUpdateSelectedVFuncIdx = 74;

	std::array<std::uintptr_t, 8>  g_animVtbl{};
	std::array<std::uintptr_t, 8>  g_modelVtbl{};
	std::array<std::uintptr_t, 80> g_fadeVtbl{};
	std::uintptr_t                 g_callSiteAddress{};

	int g_origAnimCalls{};
	int g_hookAnimCalls{};
	int g_origModelCalls{};
	int g_hookModelCalls{};
	int g_origFadeCalls{};
	int g_hookFadeCalls{};
	int g_origFadeSelectedCalls{};
	int g_hookFadeSelectedCalls{};
	int g_foreignAnimCalls{};
	int g_foreignFadeCalls{};
	int g_origCall5Calls{};
	int g_hookCall5Calls{};

	void OrigAnimUpdate(void*, RE::BSAnimationUpdateData*)
	{
		++g_origAnimCalls;
	}

	std::uint64_t OrigModelNodeUpdate(RE::BGSModelNode*, void*, void*, void*)
	{
		++g_origModelCalls;
		return 0x11223344ULL;
	}

	void* OrigFadeNodeUpdate(RE::BSFadeNode* a_self, RE::NiUpdateData*)
	{
		++g_origFadeCalls;
		return a_self;
	}

	void* OrigFadeNodeUpdateSelected(RE::BSFadeNode* a_self, RE::NiUpdateData*)
	{
		++g_origFadeSelectedCalls;
		return reinterpret_cast<std::byte*>(a_self) + 1;
	}

	// Another plugin's hooks, installed between Install and InstallUpdateHooks.
	void ForeignAnimUpdate(void* a_mgr, RE::BSAnimationUpdateData* a_data)
	{
		++g_foreignAnimCalls;
		OrigAnimUpdate(a_mgr, a_data);
	}

	void* ForeignFadeNodeUpdate(RE::BSFadeNode* a_self, RE::NiUpdateData* a_data)
	{
		++g_foreignFadeCalls;
		return OrigFadeNodeUpdate(a_self, a_data);
	}

	void OnAnimUpdate(void* a_mgr, RE::BSAnimationUpdateData* a_data)
	{
		++g_hookAnimCalls;
		OSF::Animation::Hooks::CallOriginalAnimUpdate(a_mgr, a_data);
	}

	std::uint64_t OnModelNodeUpdate(RE::BGSModelNode* a_node, void* a_parent, void* a_data, void* a_out)
	{
		++g_hookModelCalls;
		return OSF::Animation::Hooks::CallOriginalModelNodeUpdate(a_node, a_parent, a_data, a_out);
	}

	void* OnFadeNodeUpdate(RE::BSFadeNode* a_node, RE::NiUpdateData* a_data, bool a_selected)
	{
		if (a_selected) {
			++g_hookFadeSelectedCalls;
		} else {
			++g_hookFadeCalls;
		}
		return OSF::Animation::Hooks::CallOriginalFadeNodeUpdate(a_node, a_data, a_selected);
	}

	int OrigCall5Target(int a_value)
	{
		++g_origCall5Calls;
		return a_value + 10;
	}

	using Call5Hook = REL::THook<int(int)>;
	std::optional<Call5Hook>& Call5HookSlot()
	{
		(void)REL::FHookStore::GetSingleton();
		static std::optional<Call5Hook> hook;
		return hook;
	}

	int Call5Thunk(int a_value)
	{
		++g_hookCall5Calls;
		return (*Call5HookSlot())(a_value) + 100;
	}

	std::uintptr_t BuildFakeCall5Site()
	{
		auto& trampoline = REL::GetTrampoline();
		trampoline.create(512);

		// Allocate both the fake caller site and a nearby relay stub from the trampoline so every
		// rel32 CALL5 displacement stays well inside +/-2 GiB regardless of ASLR layout.
		auto* code = static_cast<std::uint8_t*>(trampoline.allocate(64));
		auto* relay = code + 32;

		// relay: mov rax, imm64(&OrigCall5Target); jmp rax
		relay[0] = 0x48;
		relay[1] = 0xB8;
		const auto targetAddr = reinterpret_cast<std::uintptr_t>(&OrigCall5Target);
		std::memcpy(relay + 2, &targetAddr, sizeof(targetAddr));
		relay[10] = 0xFF;
		relay[11] = 0xE0;

		// caller: sub rsp, 0x28; call rel32(relay); add rsp, 0x28; ret
		code[0] = 0x48;
		code[1] = 0x83;
		code[2] = 0xEC;
		code[3] = 0x28;
		code[4] = 0xE8;
		const auto rel = static_cast<std::int32_t>(
			reinterpret_cast<std::intptr_t>(relay) - reinterpret_cast<std::intptr_t>(code + 9));
		std::memcpy(code + 5, &rel, sizeof(rel));
		code[9] = 0x48;
		code[10] = 0x83;
		code[11] = 0xC4;
		code[12] = 0x28;
		code[13] = 0xC3;

		::FlushInstructionCache(::GetCurrentProcess(), code, 64);
		return reinterpret_cast<std::uintptr_t>(code);
	}
}

namespace REL
{
	IDDB::IDDB() = default;

	std::uint64_t IDDB::offset(std::uint64_t a_id) const
	{
		std::uintptr_t address{};
		switch (a_id) {
			case kAnimationManagerVtblId:
				address = reinterpret_cast<std::uintptr_t>(g_animVtbl.data());
				break;
			case kBGSModelNodeVtblId:
				address = reinterpret_cast<std::uintptr_t>(g_modelVtbl.data());
				break;
			case kBSFadeNodeVtblId:
				address = reinterpret_cast<std::uintptr_t>(g_fadeVtbl.data());
				break;
			case kSyntheticCallSiteId:
				address = g_callSiteAddress;
				break;
			default:
				throw std::runtime_error("Unexpected REL::ID in HookTeardownTest: " + std::to_string(a_id));
		}
		return address - REX::FModule::GetExecutingModule().GetBaseAddress();
	}
}

namespace OSF::Util
{
	std::uintptr_t PrimaryVtableAddress(REL::ID a_id, std::size_t)
	{
		return a_id.address();
	}
}

int main()
{
	// 1. Seed fake vtables and install all 4 real AnimationHooks.cpp REL::THookVFT slots.
	g_animVtbl[kUpdateVFuncIdx] = reinterpret_cast<std::uintptr_t>(&OrigAnimUpdate);
	g_modelVtbl[kModelNodeUpdateVFuncIdx] = reinterpret_cast<std::uintptr_t>(&OrigModelNodeUpdate);
	g_fadeVtbl[kFadeNodeUpdateVFuncIdx] = reinterpret_cast<std::uintptr_t>(&OrigFadeNodeUpdate);
	g_fadeVtbl[kFadeNodeUpdateSelectedVFuncIdx] = reinterpret_cast<std::uintptr_t>(&OrigFadeNodeUpdateSelected);

	OSF::Animation::Hooks::Install(&OnAnimUpdate, &OnModelNodeUpdate, &OnFadeNodeUpdate);
	CHECK(OSF::Animation::Hooks::Installed());

	// SHiFT hooks these two slots at kPostDataLoad and only accepts game code there. They must still be
	// untouched after Install, and InstallUpdateHooks must chain over whatever took them in between.
	CHECK(g_animVtbl[kUpdateVFuncIdx] == reinterpret_cast<std::uintptr_t>(&OrigAnimUpdate));
	CHECK(g_fadeVtbl[kFadeNodeUpdateVFuncIdx] == reinterpret_cast<std::uintptr_t>(&OrigFadeNodeUpdate));
	CHECK(!OSF::Animation::Hooks::UpdateHooksInstalled());
	g_animVtbl[kUpdateVFuncIdx] = reinterpret_cast<std::uintptr_t>(&ForeignAnimUpdate);
	g_fadeVtbl[kFadeNodeUpdateVFuncIdx] = reinterpret_cast<std::uintptr_t>(&ForeignFadeNodeUpdate);

	OSF::Animation::Hooks::InstallUpdateHooks();
	CHECK(OSF::Animation::Hooks::UpdateHooksInstalled());
	CHECK(OSF::Animation::Hooks::FadeHooksInstalled());

	// 2. Invoke each hooked vtable slot and verify interception + original forwarding.
	using AnimFn = void (*)(void*, RE::BSAnimationUpdateData*);
	using ModelFn = std::uint64_t (*)(RE::BGSModelNode*, void*, void*, void*);
	using FadeFn = void* (*)(RE::BSFadeNode*, RE::NiUpdateData*);

	reinterpret_cast<AnimFn>(g_animVtbl[kUpdateVFuncIdx])(nullptr, nullptr);
	CHECK(g_hookAnimCalls == 1 && g_foreignAnimCalls == 1 && g_origAnimCalls == 1);

	const auto modelResult = reinterpret_cast<ModelFn>(g_modelVtbl[kModelNodeUpdateVFuncIdx])(
		nullptr, nullptr, nullptr, nullptr);
	CHECK(modelResult == 0x11223344ULL);
	CHECK(g_hookModelCalls == 1 && g_origModelCalls == 1);

	auto* const fakeFadeNode = reinterpret_cast<RE::BSFadeNode*>(static_cast<std::uintptr_t>(0x1000));
	const auto  fadeResult = reinterpret_cast<FadeFn>(g_fadeVtbl[kFadeNodeUpdateVFuncIdx])(fakeFadeNode, nullptr);
	CHECK(fadeResult == fakeFadeNode);
	CHECK(g_hookFadeCalls == 1 && g_foreignFadeCalls == 1 && g_origFadeCalls == 1);

	const auto fadeSelectedResult = reinterpret_cast<FadeFn>(g_fadeVtbl[kFadeNodeUpdateSelectedVFuncIdx])(
		fakeFadeNode, nullptr);
	CHECK(fadeSelectedResult == reinterpret_cast<std::byte*>(fakeFadeNode) + 1);
	CHECK(g_hookFadeSelectedCalls == 1 && g_origFadeSelectedCalls == 1);

	// 3. Install a CALL5 REL::THook through the same HookSlot() pattern and verify interception.
	g_callSiteAddress = BuildFakeCall5Site();
	using CallerFn = int (*)(int);
	const auto caller = reinterpret_cast<CallerFn>(g_callSiteAddress);
	CHECK(caller(5) == 15);
	CHECK(g_origCall5Calls == 1 && g_hookCall5Calls == 0);

	auto& call5 = Call5HookSlot();
	call5.emplace("[Test] SyntheticCall5", REL::ID{ kSyntheticCallSiteId }, 4, &Call5Thunk);
	CHECK(call5->Init());
	CHECK(call5->Enable());
	CHECK(caller(5) == 115);
	CHECK(g_origCall5Calls == 2 && g_hookCall5Calls == 1);

	// 4. Intentionally leave all 5 hooks emplaced across main() exit so CRT atexit runs every
	// ~optional<THook*>() -> FHookStore::Remove() against a still-alive FHookStore.
	return Finish("HookTeardown");
}
