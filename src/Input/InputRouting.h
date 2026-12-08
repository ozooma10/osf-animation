#pragma once

#include <cstdint>

namespace OSF::Input
{
	// Bit values match OSF::API::InputRouting (verified by static_assert in InputService.cpp).
	inline constexpr std::uint32_t kRouteSuppressRawMouse = 1u;
	inline constexpr std::uint32_t kRouteConsumeThumbsticks = 2u;
	inline constexpr std::uint32_t kRouteConsumeGamepadAfterDispatch = 4u;
	inline constexpr std::uint32_t kRouteAllowNativeFreeCamera = 8u;
	inline constexpr std::uint32_t kRouteSupportedMask =
		kRouteSuppressRawMouse | kRouteConsumeThumbsticks |
		kRouteConsumeGamepadAfterDispatch | kRouteAllowNativeFreeCamera;

	struct InputRoutingContext
	{
		bool          legacyButtons{ false };
		bool          captureMouse{ false };
		std::uint32_t routingFlags{ 0 };
		bool          nativeFreeCamGamepad{ false };
		bool          menuOwnsInput{ false };
		bool          cursorMenuOpen{ false };
	};

	struct InputRoutingDecision
	{
		bool engaged{ false };
		bool dispatchLegacyButtons{ false };
		bool captureOrbit{ false };
		bool stopOrbitThumbsticks{ false };
		bool resetOrbitInputs{ false };
		bool consumeThumbsticksPreDispatch{ false };
		bool consumeGamepadPostDispatch{ false };
	};

	// Pure routing decision evaluated once per PerformInputProcessing frame.
	[[nodiscard]] constexpr InputRoutingDecision ComputeInputRouting(const InputRoutingContext& a_ctx) noexcept
	{
		const bool engaged = a_ctx.legacyButtons || a_ctx.captureMouse || (a_ctx.routingFlags != 0);
		const bool suppressRawMouse = (a_ctx.routingFlags & kRouteSuppressRawMouse) != 0;
		const bool cursorOwns = a_ctx.captureMouse && !a_ctx.menuOwnsInput && !suppressRawMouse && a_ctx.cursorMenuOpen;
		const bool captureOrbit = a_ctx.captureMouse && !a_ctx.menuOwnsInput && !suppressRawMouse && !cursorOwns;

		InputRoutingDecision out{};
		out.engaged = engaged;
		out.dispatchLegacyButtons = a_ctx.legacyButtons && !a_ctx.menuOwnsInput;
		out.captureOrbit = captureOrbit;
		out.stopOrbitThumbsticks = captureOrbit && !a_ctx.nativeFreeCamGamepad;
		out.resetOrbitInputs = a_ctx.captureMouse && !captureOrbit;
		out.consumeThumbsticksPreDispatch =
			!a_ctx.menuOwnsInput &&
			((a_ctx.routingFlags & kRouteConsumeThumbsticks) != 0) &&
			!(a_ctx.nativeFreeCamGamepad && ((a_ctx.routingFlags & kRouteAllowNativeFreeCamera) != 0));
		out.consumeGamepadPostDispatch =
			!a_ctx.menuOwnsInput && ((a_ctx.routingFlags & kRouteConsumeGamepadAfterDispatch) != 0);
		return out;
	}
}
