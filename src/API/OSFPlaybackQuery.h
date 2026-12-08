#pragma once

// Optional OSF Animation.dll export. Any-thread, lock-safe query returning a bitmask describing
// what OSF Animation currently owns on an actor, so sibling locomotion plugins can stay active
// beneath 3rd-person unanchored upper-body/arm overlays (e.g. Suit Protocol) while still yielding
// cleanly to full-body, lower-body, anchored, or input-locked scenes.

#include <cstdint>

namespace RE
{
	class Actor;
}

namespace OSF::API
{
	namespace ActorPlaybackFlags
	{
		inline constexpr std::uint32_t kNone             = 0u;
		inline constexpr std::uint32_t kPlaying          = 1u << 0;  // live, non-faded-out playback graph exists
		inline constexpr std::uint32_t kFirstPerson      = 1u << 1;  // targets the 1P viewmodel skeleton
		inline constexpr std::uint32_t kAnchored         = 1u << 2;  // root-pinned to a world/furniture anchor (not followActor)
		inline constexpr std::uint32_t kDrivesLowerBody  = 1u << 3;  // full-body, lowerBody mask, or retiring lower-body crossfade
		inline constexpr std::uint32_t kLocksPlayerInput = 1u << 4;  // OSF player input lock is active for the player
	}

	namespace detail
	{
		inline constexpr std::uint32_t GraphPlaybackFlags(bool a_firstPerson, bool a_anchored, bool a_drivesLowerBody) noexcept
		{
			using namespace ActorPlaybackFlags;
			// The 1P viewmodel never pins the actor's world root or stamps the third-person rig.
			if (a_firstPerson) return kPlaying | kFirstPerson;
			return kPlaying | (a_anchored ? kAnchored : 0u) | (a_drivesLowerBody ? kDrivesLowerBody : 0u);
		}
	}

	inline constexpr bool BlocksThirdPersonLocomotion(std::uint32_t a_flags) noexcept
	{
		constexpr std::uint32_t kBlockingMask =
			ActorPlaybackFlags::kAnchored |
			ActorPlaybackFlags::kDrivesLowerBody |
			ActorPlaybackFlags::kLocksPlayerInput;
		return (a_flags & kBlockingMask) != 0u;
	}

	using GetActorPlaybackFlagsV1_t = std::uint32_t (__cdecl *)(RE::Actor* a_actor) noexcept;
	inline constexpr char kGetActorPlaybackFlagsV1[] = "OSF_GetActorPlaybackFlagsV1";
}
