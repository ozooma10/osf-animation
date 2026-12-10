#pragma once

#include "REL/ID.h"

#include <algorithm>
#include <span>

namespace OSF::Util
{
	// REL::ID::address() expects a required ID and can terminate on an absent entry.
	inline std::uint64_t FindMappedOffset(std::uint64_t id, std::span<const std::uint32_t> dense,
		std::span<const REL::IDDB::MAPPING> sorted)
	{
		if (!id) return 0;
		if (!dense.empty()) return id < dense.size() ? dense[static_cast<std::size_t>(id)] : 0;
		const auto it = std::ranges::lower_bound(sorted, id, {}, &REL::IDDB::MAPPING::id);
		return it != sorted.end() && it->id == id ? it->offset : 0;
	}

	namespace detail
	{
		// Read the two table views already loaded by CommonLib. The member pointers below
		// refer to IDDB itself. No cast or second instance of the singleton is needed.
		struct AddressTableView : REL::IDDB
		{
			template <class T>
			static std::span<const T> Read(const REL::IDDB& db)
			{
				using Accessor = std::span<T> (REL::IDDB::*)() const noexcept;
				const auto view = static_cast<Accessor>(&AddressTableView::get_id2offset<T>);
				return (db.*view)();
			}
		};
	}

	inline std::uintptr_t MappedAddress(REL::ID id, const REX::FModuleSection& section, std::size_t bytes = 1)
	{
		const auto* db = REL::IDDB::GetSingleton();
		const auto offset = FindMappedOffset(id.id(), detail::AddressTableView::Read<std::uint32_t>(*db),
			detail::AddressTableView::Read<REL::IDDB::MAPPING>(*db));
		const auto start = static_cast<std::uint64_t>(section.GetOffset());
		if (!offset || offset < start || offset - start >= section.GetSize() || bytes > section.GetSize() - (offset - start)) return 0;
		return section.GetAddress() + (offset - start);
	}

	inline std::uintptr_t CodeAddress(REL::ID id, std::size_t bytes = 1)
	{
		static const auto code = REX::FModule::GetExecutingModule().GetSection(".text");
		return MappedAddress(id, code, bytes);
	}
}
