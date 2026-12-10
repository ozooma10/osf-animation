#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace REL { class ID; }

namespace OSF::Util
{
	// MSVC x64 vftables have a pointer immediately before their first slot.
	// The complete-object locator contains its own image-relative address.
	inline bool HasPrimaryVtable(std::span<const std::byte> a_rdata, std::uintptr_t a_imageBase,
		std::uintptr_t a_table, std::size_t a_lastSlot) noexcept
	{
		const auto start = reinterpret_cast<std::uintptr_t>(a_rdata.data());
		if (a_table < start || a_table % alignof(std::uintptr_t) != 0)
			return false;
		const auto offset = a_table - start;
		if (offset < sizeof(std::uintptr_t) || offset >= a_rdata.size() ||
			a_lastSlot >= (a_rdata.size() - offset) / sizeof(std::uintptr_t))
			return false;

		std::uintptr_t locator{};
		std::memcpy(&locator, a_rdata.data() + offset - sizeof(locator), sizeof(locator));
		struct Locator {
			std::uint32_t signature, subobjectOffset, constructionOffset, type, hierarchy, self;
		} record{};
		if (locator < start || locator < a_imageBase || locator - start > a_rdata.size() ||
			a_rdata.size() - (locator - start) < sizeof(record))
			return false;
		std::memcpy(&record, a_rdata.data() + (locator - start), sizeof(record));
		return record.signature == 1 && record.subobjectOffset == 0 && locator - a_imageBase == record.self;
	}

	std::uintptr_t PrimaryVtableAddress(REL::ID a_id, std::size_t a_lastSlot);
}
