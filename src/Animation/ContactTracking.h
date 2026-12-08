#pragma once

#include "Animation/WornSurface.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

namespace OSF::Animation
{
	// Bound to a single playback session. Each graph publishes only its own completed compose.
	struct ContactTracking
	{
		using Clock = std::chrono::steady_clock;
		struct Observation
		{
			RE::NiPoint3 world{}, applied{};
			float phase{};
			std::uint32_t actor{};
			bool midpoint{};
			Clock::time_point measured{};
			unsigned feet{};
			float footMaxError{};
			RE::NiPoint3 authored{}, authoredBase{}, liveBase{}, unaidedTip{};
			float aimDegrees{}, reachableDepth{}, supportMaxError{};
			unsigned supports{};
			const char* aimStatus = "missing-pair";
		};
		std::mutex lock;
		std::optional<std::array<ContactMarker, 3>> liveMarkers; // reference, moving, optional segment base
		std::uint32_t resolvedStage = UINT32_MAX;
		std::uint64_t landmarkRevision = 0;
		struct SurfaceSample
		{
			RE::NiPoint3      point{}, normal{};
			float             phase{};
			Clock::time_point measured{};
		};
		struct HandSurface
		{
			std::uint32_t                       stage = UINT32_MAX;
			std::uint64_t                       patchRevision{};
			float                               depth{};
			std::shared_ptr<const SurfacePatch> patch;
			std::vector<RE::NiPoint3>           posed;  // tangent, bitangent and depth in surface-bone space
			RE::NiPoint3                        tangent{}, bitangent{};
			float                               scale{ 1 };
			std::optional<SurfaceSample>        sample;
			int                                 logBin = -1;
		} hand;
		int reportedPhaseBin = -1;
		std::uint32_t stage = UINT32_MAX;
		std::array<std::uint64_t, 2> bindings{};
		std::array<bool, 2> manual{};
		std::array<std::optional<Observation>, 2> samples{};
		std::optional<RE::NiPoint3> solution;
		Clock::time_point acquired{};
		bool reported = false;
	};

	struct ContactBones
	{
		std::uint64_t binding{};
		std::uint32_t stage = UINT32_MAX;
		std::array<std::uint16_t, 3> indices{};
		std::uint64_t landmarkRevision{};
		int sourceJoint = -1;
		int axisSourceJoint = -1;
		std::uint16_t axisLiveIndex = UINT16_MAX;
		std::array<std::uint16_t, 8> supportIndices{};
		// Rig topology for the segment aim, fixed for this binding: the tip descends from the
		// axis base, and no support bone does.
		bool segmentTopology = false;
		bool supportTopology = false;
	};
}
