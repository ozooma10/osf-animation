#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

// Types only, so the scene registry can use them without depending on InputService.

namespace RE
{
	class Actor;
}

namespace OSF::Input
{
	// Bits revocable via `sceneControls.disable`.
	enum class Capability : std::uint32_t
	{
		kAdvance = 1u << 0,
		kNavigate = 1u << 1,
		kSpeed = 1u << 2,
		kAlign = 1u << 3,
		kFreecam = 1u << 4,
		kEnd = 1u << 5,
	};

	inline constexpr std::uint32_t kAllCapabilities =
		static_cast<std::uint32_t>(Capability::kAdvance) |
		static_cast<std::uint32_t>(Capability::kNavigate) |
		static_cast<std::uint32_t>(Capability::kSpeed) |
		static_cast<std::uint32_t>(Capability::kAlign) |
		static_cast<std::uint32_t>(Capability::kFreecam) |
		static_cast<std::uint32_t>(Capability::kEnd);

	// Capabilities kept when sceneControlsMode=0 revokes playback/progression keys for a consumer HUD.
	inline constexpr std::uint32_t kConsumerRetainedCapabilities =
		static_cast<std::uint32_t>(Capability::kFreecam) |
		static_cast<std::uint32_t>(Capability::kAlign);

	struct ResolvedControls
	{
		bool          enabled = false;
		std::uint32_t capabilities = 0;
		bool          locked = false;
	};

	inline ResolvedControls ResolveSceneControls(
		bool a_authoredEnabled, std::uint32_t a_authoredCapabilities, bool a_authoredLocked,
		std::optional<bool> a_controlOverride, bool a_playerInputLock,
		std::optional<std::uint32_t> a_explicitCapabilities = std::nullopt,
		std::optional<bool> a_explicitLocked = std::nullopt) noexcept
	{
		if (a_explicitCapabilities.has_value()) {
			const auto mask = *a_explicitCapabilities & kAllCapabilities;
			return { mask != 0, mask, a_explicitLocked.value_or(a_authoredLocked) };
		}
		ResolvedControls out{ a_authoredEnabled, a_authoredCapabilities & kAllCapabilities, a_authoredLocked };
		if (a_controlOverride.has_value()) {
			if (*a_controlOverride) {
				out.enabled = true;
			} else {
				const auto retained = out.capabilities & kConsumerRetainedCapabilities;
				if (a_playerInputLock && out.enabled && retained != 0) {
					out.capabilities = retained;
					out.locked = true;
				} else {
					out.enabled = false;
					out.capabilities = 0;
				}
			}
		}
		if (!out.enabled || out.capabilities == 0) {
			out.enabled = false;
			out.capabilities = 0;
		}
		return out;
	}

	// 0 if unrecognized (caller warns).
	inline std::uint32_t CapabilityBit(std::string_view a_name)
	{
		if (a_name == "advance") return static_cast<std::uint32_t>(Capability::kAdvance);
		if (a_name == "navigate") return static_cast<std::uint32_t>(Capability::kNavigate);
		if (a_name == "speed") return static_cast<std::uint32_t>(Capability::kSpeed);
		if (a_name == "align") return static_cast<std::uint32_t>(Capability::kAlign);
		if (a_name == "freecam") return static_cast<std::uint32_t>(Capability::kFreecam);
		if (a_name == "end") return static_cast<std::uint32_t>(Capability::kEnd);
		return 0;
	}

	// Each verb requires its capability.
	enum class Verb : std::uint32_t
	{
		kNone = 0,
		kAdvance,
		kSpeedUp,
		kSpeedDown,
		kSpeedReset,
		kPause,
		kFreecam,
		kEnd,         // blocked if Grant.locked
		kAlignSelect, kAlignXPlus, kAlignXMinus, kAlignYPlus, kAlignYMinus,
		kAlignZPlus, kAlignZMinus, kAlignHeadingPlus, kAlignHeadingMinus,
		kAlignStep, kAlignReset, kAlignSave,
	};


	inline std::uint32_t RequiredCapability(Verb a_verb)
	{
		switch (a_verb) {
		case Verb::kAdvance:
			return static_cast<std::uint32_t>(Capability::kAdvance);
		case Verb::kSpeedUp:
		case Verb::kSpeedDown:
		case Verb::kSpeedReset:
		case Verb::kPause:
			return static_cast<std::uint32_t>(Capability::kSpeed);
		case Verb::kFreecam:
			return static_cast<std::uint32_t>(Capability::kFreecam);
		case Verb::kEnd:
			return static_cast<std::uint32_t>(Capability::kEnd);
		case Verb::kAlignSelect: case Verb::kAlignXPlus: case Verb::kAlignXMinus:
		case Verb::kAlignYPlus: case Verb::kAlignYMinus: case Verb::kAlignZPlus:
		case Verb::kAlignZMinus: case Verb::kAlignHeadingPlus: case Verb::kAlignHeadingMinus:
		case Verb::kAlignStep: case Verb::kAlignReset: case Verb::kAlignSave:
			return static_cast<std::uint32_t>(Capability::kAlign);
		default:
			return 0;
		}
	}

	// `driver` is the participant the local input drives (the player).
	struct Grant
	{
		std::int32_t  handle = 0;
		std::uint32_t capabilities = 0;
		RE::Actor*    driver = nullptr;
		bool          locked = false;  // player may not End
		std::uint64_t revision = 0;
	};

	inline bool CanUse(const Grant& grant, Verb verb)
	{
		return grant.handle != 0 && grant.revision != 0 && (grant.capabilities & RequiredCapability(verb)) != 0 &&
			!(verb == Verb::kEnd && grant.locked);
	}

	inline bool GrantAllows(const Grant& posted, const Grant& current, Verb verb)
	{
		return posted.handle == current.handle && posted.revision == current.revision && CanUse(current, verb);
	}
}
