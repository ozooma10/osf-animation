#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace OSF::Props
{
	enum class SourceKind : std::uint8_t
	{
		kForm,
		kEquippedArmor
	};

	// kForm: Plugin|LocalID. kEquippedArmor: worn ARMO carrying any of `keywords`,
	// excluding any carrying `excludeKeywords`, preferring items with a world model
	// and a third-person worn model over first-person-only or invisible overlays.
	struct Source
	{
		SourceKind               kind = SourceKind::kForm;
		std::string              form;
		std::vector<std::string> keywords;
		std::vector<std::string> excludeKeywords;
	};

	struct EquippedArmorCandidate
	{
		bool matchesKeyword = false;
		bool matchesExclude = false;
		bool hasWorldModel = false;
		bool hasWornModel = false;
	};

	constexpr int EquippedArmorCandidateRank(const EquippedArmorCandidate& a_candidate) noexcept
	{
		if (!a_candidate.matchesKeyword || a_candidate.matchesExclude) {
			return -1;
		}
		if (a_candidate.hasWorldModel) {
			return a_candidate.hasWornModel ? 3 : 2;
		}
		return 1;
	}

	struct Attachment
	{
		std::string          targetNode;
		std::array<float, 3> position{};
		std::array<float, 3> rotation{};
		float                scale = 1.0f;
	};
}
