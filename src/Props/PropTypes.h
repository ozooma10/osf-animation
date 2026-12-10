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
	// excluding any carrying `excludeKeywords` and preferring items with a world model.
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
	};

	constexpr int EquippedArmorCandidateRank(const EquippedArmorCandidate& a_candidate) noexcept
	{
		if (!a_candidate.matchesKeyword || a_candidate.matchesExclude) {
			return -1;
		}
		return a_candidate.hasWorldModel ? 2 : 1;
	}

	struct Attachment
	{
		std::string          targetNode;
		std::array<float, 3> position{};
		std::array<float, 3> rotation{};
		float                scale = 1.0f;
	};
}
