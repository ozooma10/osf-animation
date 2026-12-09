#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace RE
{
	class TESBoundObject;
}

namespace OSF::Props
{
	enum class SourceKind : std::uint8_t
	{
		kForm,
		kEquippedArmor,
		kObject
	};

	// kForm: Plugin|LocalID. kEquippedArmor: first worn ARMO carrying any of the keyword editor IDs.
	// kObject: caller-supplied TESBoundObject* (e.g. from inventory inspection).
	struct Source
	{
		SourceKind               kind = SourceKind::kForm;
		std::string              form;
		std::vector<std::string> keywords;
		::RE::TESBoundObject*    object = nullptr;
	};

	struct Attachment
	{
		std::string          targetNode;
		std::array<float, 3> position{};
		std::array<float, 3> rotation{};
		float                scale = 1.0f;
	};
}
