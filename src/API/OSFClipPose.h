#pragma once

#include <cstdint>

namespace OSF::API
{
	// Optional OSF Animation.dll export. Registers a process-lifetime callback for one clip, keyed
	// by the clip spec as scenes and Play calls spell it (case, slash direction and a leading Data
	// folder are ignored). One registration per clip; repeating an identical one succeeds. The
	// resource and joint names are copied. A clip that is already playing keeps its binding, so
	// register before playback starts.
	//
	// The callback runs after the clip is sampled and before the rig blend, on engine job threads
	// with OSF locks held: concurrently for different actors, and possibly more than once per frame
	// for one actor. Edit only the supplied pose; never call OSF or game services, block, or do file
	// IO. `locals` holds `count` slots in registered joint order. Each slot is a borrowed
	// column-major local (parent-relative, not rest-relative) affine of 16 floats, or null when the
	// skeleton lacks that joint. A non-finite result is discarded and unbinds the callback until the
	// clip next starts.
	inline constexpr std::uint32_t kClipPoseMaxJoints = 64;

	using ClipPoseCallbackV1 = void (__cdecl *)(std::uint32_t actorFormId, float seconds, float* const* locals, std::uint32_t count) noexcept;
	using RegisterClipPoseV1 = bool (__cdecl *)(const char* resource, const char* const* joints, std::uint32_t count, ClipPoseCallbackV1 callback);
	inline constexpr char kRegisterClipPoseV1[] = "OSF_RegisterClipPoseV1";
}
