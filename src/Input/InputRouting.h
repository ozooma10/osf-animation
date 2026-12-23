#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace OSF::Input
{
	// Bit values match OSF::API::InputRouting (verified by static_assert in InputService.cpp).
	inline constexpr std::uint32_t kRouteSuppressRawMouse = 1u;
	inline constexpr std::uint32_t kRouteConsumeThumbsticks = 2u;
	inline constexpr std::uint32_t kRouteConsumeGamepadAfterDispatch = 4u;
	inline constexpr std::uint32_t kRouteAllowNativeFreeCamera = 8u;
	inline constexpr std::uint32_t kRouteSuppressOrbitDpad = 16u;
	inline constexpr std::uint32_t kRouteSuppressOrbitShoulders = 32u;
	inline constexpr std::uint32_t kRouteSuppressOrbitTriggers = 64u;
	inline constexpr std::uint32_t kRouteSuppressOrbitThumbsticks = 128u;
	inline constexpr std::uint32_t kRouteSuppressSceneMenu = 256u;
	inline constexpr std::uint32_t kRouteSupportedMask =
		kRouteSuppressRawMouse | kRouteConsumeThumbsticks |
		kRouteConsumeGamepadAfterDispatch | kRouteAllowNativeFreeCamera |
		kRouteSuppressOrbitDpad | kRouteSuppressOrbitShoulders |
		kRouteSuppressOrbitTriggers | kRouteSuppressOrbitThumbsticks |
		kRouteSuppressSceneMenu;

	struct InputRoutingContext
	{
		bool          legacyButtons{ false };
		bool          captureMouse{ false };
		std::uint32_t routingFlags{ 0 };
		bool          nativeFreeCamGamepad{ false };
		bool          menuOwnsInput{ false };
		bool          cursorMenuOpen{ false };
		bool          playerLocked{ false };
	};

	struct InputRoutingDecision
	{
		bool engaged{ false };
		bool blockJump{ false };
		bool dispatchLegacyButtons{ false };
		bool captureOrbit{ false };
		bool captureOrbitThumbsticks{ false };
		bool captureOrbitDpad{ false };
		bool captureOrbitShoulders{ false };
		bool captureOrbitTriggers{ false };
		bool stopOrbitThumbsticks{ false };
		bool resetOrbitInputs{ false };
		bool consumeThumbsticksPreDispatch{ false };
		bool consumeGamepadPostDispatch{ false };
	};

	// Pure routing decision evaluated once per PerformInputProcessing frame.
	[[nodiscard]] constexpr InputRoutingDecision ComputeInputRouting(const InputRoutingContext& a_ctx) noexcept
	{
		const std::uint32_t thunkFlags = a_ctx.routingFlags & ~kRouteSuppressSceneMenu;
		const bool engaged = a_ctx.legacyButtons || a_ctx.captureMouse || (thunkFlags != 0);
		const bool suppressRawMouse = (a_ctx.routingFlags & kRouteSuppressRawMouse) != 0;
		const bool cursorOwns = a_ctx.captureMouse && !a_ctx.menuOwnsInput && !suppressRawMouse && a_ctx.cursorMenuOpen;
		const bool captureOrbit = a_ctx.captureMouse && !a_ctx.menuOwnsInput && !suppressRawMouse && !cursorOwns;

		InputRoutingDecision out{};
		out.blockJump = a_ctx.playerLocked && !a_ctx.menuOwnsInput && !a_ctx.cursorMenuOpen && !suppressRawMouse;
		out.engaged = engaged || out.blockJump;
		out.dispatchLegacyButtons = a_ctx.legacyButtons && !a_ctx.menuOwnsInput;
		out.captureOrbit = captureOrbit;
		out.captureOrbitThumbsticks = captureOrbit && ((a_ctx.routingFlags & kRouteSuppressOrbitThumbsticks) == 0);
		out.captureOrbitDpad = captureOrbit && ((a_ctx.routingFlags & kRouteSuppressOrbitDpad) == 0);
		out.captureOrbitShoulders = captureOrbit && ((a_ctx.routingFlags & kRouteSuppressOrbitShoulders) == 0);
		out.captureOrbitTriggers = captureOrbit && ((a_ctx.routingFlags & kRouteSuppressOrbitTriggers) == 0);
		out.stopOrbitThumbsticks = out.captureOrbitThumbsticks && !a_ctx.nativeFreeCamGamepad;
		out.resetOrbitInputs = a_ctx.captureMouse && !captureOrbit;
		out.consumeThumbsticksPreDispatch =
			!a_ctx.menuOwnsInput &&
			((a_ctx.routingFlags & kRouteConsumeThumbsticks) != 0) &&
			!(a_ctx.nativeFreeCamGamepad && ((a_ctx.routingFlags & kRouteAllowNativeFreeCamera) != 0));
		out.consumeGamepadPostDispatch =
			!a_ctx.menuOwnsInput && ((a_ctx.routingFlags & kRouteConsumeGamepadAfterDispatch) != 0);
		return out;
	}

	// The movement layer already blocks displacement. Also keep a scene-owned
	// Jump press out of gameplay dispatch, including repeats across unlock.
	class JumpButtons
	{
	public:
		struct Button
		{
			std::uint32_t device, id;
			std::int32_t  code;
			bool operator==(const Button&) const = default;
		};

		bool Held() const noexcept { return count != 0; }
		void Clear() noexcept { count = 0; }

		bool Consume(Button key, bool down, bool first, std::string_view action, bool block) noexcept
		{
			for (std::size_t i = 0; i < count; ++i) {
				if (held[i] != key) continue;
				if (!down || first) held[i] = held[--count];
				if (!first || !down) return true;
				break;  // Fresh press after a lost release. Recheck its current mapping.
			}
			if (!block || !down || !first || (action != "Jump" && action != "jump") || count == held.size()) return false;
			held[count++] = key;
			return true;
		}

	private:
		std::array<Button, 8> held{};
		std::size_t count{};
	};

	struct ButtonRoutingDecision
	{
		bool dispatchSceneKey{ false };
		bool consumeJump{ false };
	};

	// A scene key can share the Jump binding (Space advances by default). Consuming the
	// press only hides it from gameplay, so the two decisions stay independent.
	[[nodiscard]] inline ButtonRoutingDecision RouteButton(const InputRoutingDecision& route, JumpButtons& jump,
		JumpButtons::Button key, bool down, bool first, std::string_view action, bool stopped) noexcept
	{
		return {
			.dispatchSceneKey = route.dispatchLegacyButtons && down && first,
			.consumeJump = jump.Consume(key, down, first, action, route.blockJump && !stopped)
		};
	}
}
