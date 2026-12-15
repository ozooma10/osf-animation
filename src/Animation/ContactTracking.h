#pragma once

#include "Animation/WornSurface.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace OSF::Animation
{
	// Bound to a single playback session. Each graph publishes only its own completed compose.
	struct ContactTracking
	{
		using Clock = std::chrono::steady_clock;
		struct StageContacts
		{
			std::array<std::optional<SurfaceFit>, kMaxHandContacts> hands{};
			std::optional<std::array<ContactMarker, 3>> markers;
		};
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
		// Updated under both the session clock and contact locks when a segment starts or restarts.
		std::uint64_t stageRevision{};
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
			std::shared_ptr<const PosedSurface> posed;  // immutable tangent-space vertices + 2D grid
			RE::NiPoint3                        tangent{}, bitangent{};
			float                               scale{ 1 };
			std::optional<SurfaceSample>        sample;
		};
		std::array<HandSurface, kMaxHandContacts> hands{};
		int reportedPhaseBin = -1;
		std::uint32_t stage = UINT32_MAX;
		std::array<std::uint64_t, 2> bindings{};
		std::array<bool, 2> manual{};
		std::array<std::optional<Observation>, 2> samples{};
		std::optional<RE::NiPoint3> solution;
		Clock::time_point acquired{};
		bool reported = false;

		// Caller holds lock. The sampled revision also distinguishes restarts of the same index.
		bool HasHand(std::uint32_t index, std::uint64_t revision, std::size_t slot) const noexcept
		{
			return revision && slot < hands.size() && hands[slot].stage == index && stageRevision == revision;
		}

		void Publish(std::uint32_t index, StageContacts contacts)
		{
			liveMarkers = std::move(contacts.markers);
			resolvedStage = index;
			++landmarkRevision;
			stage = UINT32_MAX;
			samples = {};
			solution.reset();
			reportedPhaseBin = -1;
			hands = {};
			for (std::size_t i = 0; i < hands.size(); ++i) {
				if (!contacts.hands[i]) continue;
				auto& hand = hands[i];
				hand.stage = index;
				hand.patchRevision = landmarkRevision;
				hand.depth = contacts.hands[i]->depth;
				hand.patch = std::move(contacts.hands[i]->patch);
			}
		}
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
