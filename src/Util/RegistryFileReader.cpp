#include "Util/RegistryFiles.h"

#include <Windows.h>
#include <limits>

namespace OSF::Util
{
	std::optional<std::string> ReadRegistryFile(const std::filesystem::path& a_file, std::uintmax_t a_maxBytes,
		std::uint64_t& a_actualBytes, std::uint64_t a_prepareLimit)
	{
		struct File
		{
			HANDLE handle;
			~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
		};
		const File file{ OSF_PROFILE_CALL("Registry.File.Open", CreateFileW(a_file.c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) };
		if (file.handle == INVALID_HANDLE_VALUE) throw std::runtime_error("file could not be opened");

		LARGE_INTEGER size;
		if (!OSF_PROFILE_CALL("Registry.File.Size", GetFileSizeEx(file.handle, &size)) || size.QuadPart < 0)
			throw std::runtime_error("file size could not be read");
		a_actualBytes = static_cast<std::uint64_t>(size.QuadPart);
		if (a_actualBytes > a_maxBytes || a_actualBytes >= (std::numeric_limits<DWORD>::max)())
			throw std::runtime_error("file exceeds the registry file size limit");
		if (a_actualBytes > a_prepareLimit) return std::nullopt;

		// A single bulk read includes room for one extra byte so a growing file cannot be
		// mistaken for a complete JSON document at its previous length.
		OSF_PROFILE_SCOPE("Registry.File.Read");
		std::string input(static_cast<std::size_t>(a_actualBytes) + 1, '\0');
		DWORD read = 0;
		if (!ReadFile(file.handle, input.data(), static_cast<DWORD>(input.size()), &read, nullptr) || read != a_actualBytes)
			throw std::runtime_error("file changed size or could not be read completely");
		input.resize(read);
		return input;
	}
}
