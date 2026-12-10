#pragma once

#include "Util/StringUtil.h"
#include "Profiling/Profile.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace OSF::Util
{
	inline constexpr std::uintmax_t kMaxRegistryFileBytes = 16u << 20;
	inline constexpr std::size_t kMaxRegistryFiles = 4096;
	inline constexpr std::size_t kMaxRegistryEntriesScanned = 65536;

	struct RegistryFile
	{
		std::filesystem::path path;
		std::uint64_t bytes = 0;
	};

	struct RegistryFileDiscovery
	{
		std::vector<RegistryFile> files;
		std::vector<std::string> problems;
		bool fatal = false;
	};

	enum class RegistryJsonProblemKind : std::uint8_t
	{
		kGameDirectory,
		kDiscovery,
		kFile
	};

	struct RegistryJsonSource
	{
		std::filesystem::path root;
		std::filesystem::path file;
		std::uint64_t         bytes = 0;
		std::chrono::steady_clock::time_point begun;
	};

	struct RegistryJsonVisit
	{
		std::filesystem::path root;
		std::size_t           discovered = 0;
	};

	inline std::string RegistryPathLabel(
		const std::filesystem::path& a_root, const std::filesystem::path& a_path)
	{
		const auto relative = a_path.lexically_relative(a_root);
		if (!relative.empty()) {
			return relative.generic_string();
		}
		const auto filename = a_path.filename().generic_string();
		return filename.empty() ? std::string{ "registry entry" } : filename;
	}

	// A fatal failure returns no files rather than a partial registry; bad single files are skipped.
	inline RegistryFileDiscovery DiscoverRegistryFiles(
		const std::filesystem::path& a_root, std::string_view a_lowerSuffix,
		std::uintmax_t a_maxFileBytes = kMaxRegistryFileBytes,
		std::size_t a_maxFiles = kMaxRegistryFiles,
		std::size_t a_maxEntriesScanned = kMaxRegistryEntriesScanned)
	{
		OSF_PROFILE_SCOPE("Registry.Discover");
		namespace fs = std::filesystem;
		RegistryFileDiscovery result;

		std::error_code ec;
		if (!fs::is_directory(a_root, ec)) {
			if (ec) {
				result.problems.push_back("cannot inspect registry root: " + ec.message());
			}
			return result;
		}

		try {
			fs::recursive_directory_iterator it{
				a_root, fs::directory_options::skip_permission_denied, ec
			};
			const fs::recursive_directory_iterator end;
			if (ec) {
				result.problems.push_back("cannot open registry root: " + ec.message());
				result.fatal = true;
				return result;
			}

			std::size_t scanned = 0;
			for (; it != end;) {
				if (++scanned > a_maxEntriesScanned) {
					result.problems.push_back(
						"registry tree exceeds the " + std::to_string(a_maxEntriesScanned) +
						"-entry scan limit");
					result.fatal = true;
					break;
				}

				const fs::path path = it->path();
				std::error_code typeEc;
				const bool regular = it->is_regular_file(typeEc);
				if (typeEc) {
					result.problems.push_back("cannot inspect '" + RegistryPathLabel(a_root, path) +
						"': " + typeEc.message());
				} else if (regular && ToLower(path.filename().string()).ends_with(a_lowerSuffix)) {
					std::error_code sizeEc;
					const auto bytes = it->file_size(sizeEc);
					if (sizeEc) {
						result.problems.push_back("cannot size '" + RegistryPathLabel(a_root, path) +
							"': " + sizeEc.message());
					} else if (bytes > a_maxFileBytes) {
						result.problems.push_back(
							"'" + RegistryPathLabel(a_root, path) + "' is " + std::to_string(bytes) +
							" bytes; maximum registry file size is " + std::to_string(a_maxFileBytes));
					} else if (result.files.size() >= a_maxFiles) {
						result.problems.push_back(
							"registry contains more than " + std::to_string(a_maxFiles) +
							" matching files");
						result.fatal = true;
						break;
					} else {
						result.files.push_back({ path, bytes });
					}
				}

				it.increment(ec);
				if (ec) {
					result.problems.push_back("registry traversal failed below '" +
						RegistryPathLabel(a_root, path) + "': " + ec.message());
					result.fatal = true;
					break;
				}
			}
		} catch (const fs::filesystem_error& e) {
			result.problems.push_back(std::string("registry traversal failed: ") + e.code().message());
			result.fatal = true;
		}

		if (result.fatal) {
			result.files.clear();
			return result;
		}

		struct KeyedPath
		{
			RegistryFile file;
			std::string key;
			std::string tieBreak;
		};
		std::vector<KeyedPath> keyed;
		keyed.reserve(result.files.size());
		for (auto& file : result.files) {
			const auto display = RegistryPathLabel(a_root, file.path);
			keyed.push_back({ std::move(file), ToLower(display), display });
		}
		std::sort(keyed.begin(), keyed.end(), [](const KeyedPath& a_lhs, const KeyedPath& a_rhs) {
			return a_lhs.key != a_rhs.key ? a_lhs.key < a_rhs.key : a_lhs.tieBreak < a_rhs.tieBreak;
		});
		result.files.clear();
		result.files.reserve(keyed.size());
		for (auto& entry : keyed) {
			result.files.push_back(std::move(entry.file));
		}
		return result;
	}

	// A file above the hard limit throws. A file above the optional preparation limit
	// returns nullopt without allocating so the caller can read it alone.
	std::optional<std::string> ReadRegistryFile(const std::filesystem::path& a_file, std::uintmax_t a_maxBytes,
		std::uint64_t& a_actualBytes, std::uint64_t a_prepareLimit = (std::numeric_limits<std::uint64_t>::max)());

	// a_onProblem gets a null source for game-directory/discovery failures.
	template <class ParseJson, class OnJson, class OnProblem>
	RegistryJsonVisit ForEachRegistryJson(std::string_view a_lowerSuffix,
		ParseJson&& a_parseJson, OnJson&& a_onJson, OnProblem&& a_onProblem,
		std::uintmax_t a_maxFileBytes = kMaxRegistryFileBytes,
		std::size_t a_maxFiles = kMaxRegistryFiles,
		std::size_t a_maxEntriesScanned = kMaxRegistryEntriesScanned)
	{
		namespace fs = std::filesystem;
		RegistryJsonVisit visit;
		std::error_code cwdError;
		const fs::path cwd = fs::current_path(cwdError);
		if (cwdError) {
			a_onProblem(RegistryJsonProblemKind::kGameDirectory, nullptr,
				"cannot resolve the game directory: " + cwdError.message());
			return visit;
		}

		visit.root = cwd / "Data" / "OSF";
		auto discovery = DiscoverRegistryFiles(
			visit.root, a_lowerSuffix, a_maxFileBytes, a_maxFiles, a_maxEntriesScanned);
		visit.discovered = discovery.files.size();
		for (const auto& problem : discovery.problems) {
			a_onProblem(RegistryJsonProblemKind::kDiscovery, nullptr, problem);
		}

		using Document = std::invoke_result_t<ParseJson&, std::string_view>;
		struct PreparedFile
		{
			RegistryJsonSource source;
			std::optional<Document> document;
			std::exception_ptr error;
			std::chrono::steady_clock::duration preparationTime{};
		};
		auto prepare = [&](const RegistryFile& file) {
			OSF_PROFILE_SCOPE("Registry.File.Prepare");
			PreparedFile result;
			result.source = { visit.root, file.path, file.bytes, std::chrono::steady_clock::now() };
			try {
				if (auto input = ReadRegistryFile(file.path, a_maxFileBytes, result.source.bytes, file.bytes)) {
					result.document.emplace(OSF_PROFILE_CALL("Registry.File.Parse", a_parseJson(std::string_view(*input))));
				}
			} catch (const std::exception&) {
				result.error = std::current_exception();
			}
			result.preparationTime = std::chrono::steady_clock::now() - result.source.begun;
			return result;
		};
		auto publish = [&](PreparedFile result) {
			// Import records retain each file's read + parse + visit time, excluding waits
			// for earlier documents to publish in discovery order.
			result.source.begun = std::chrono::steady_clock::now() - result.preparationTime;
			try {
				if (result.error) std::rethrow_exception(result.error);
				if (!result.document) {
					// It grew since discovery. Reopen and check its current size before allocating.
					const auto input = ReadRegistryFile(result.source.file, a_maxFileBytes, result.source.bytes);
					result.document.emplace(OSF_PROFILE_CALL("Registry.File.Parse", a_parseJson(std::string_view(input.value()))));
				}
				OSF_PROFILE_CALL("Registry.File.Visit", a_onJson(result.source, *result.document));
			} catch (const std::exception& e) {
				a_onProblem(RegistryJsonProblemKind::kFile, &result.source, e.what());
			}
			OSF_PROFILE_CALL("Registry.File.DestroyJson", result.document.reset());
		};

		// Prepare at most four documents and 1 MiB of discovered input together. Large files
		// run alone. Only the caller visits documents, owns registry state and reports errors.
		constexpr std::size_t kFilesPerBatch = 4;
		constexpr std::uint64_t kBatchBytes = 1u << 20;
		for (std::size_t first = 0; first < discovery.files.size();) {
			std::size_t count = 1;
			auto bytes = discovery.files[first].bytes;
			while (count < kFilesPerBatch && first + count < discovery.files.size() && bytes <= kBatchBytes &&
				discovery.files[first + count].bytes <= kBatchBytes - bytes) {
				bytes += discovery.files[first + count].bytes;
				++count;
			}
			std::array<std::future<PreparedFile>, kFilesPerBatch - 1> workers;
			for (std::size_t i = 1; i < count; ++i) {
				try {
					workers[i - 1] = std::async(std::launch::async, prepare, std::cref(discovery.files[first + i]));
				} catch (const std::exception&) {
					// Submission or its state allocation failed; prepare this slot on the caller.
				}
			}
			publish(prepare(discovery.files[first]));
			for (std::size_t i = 1; i < count; ++i) {
				auto& worker = workers[i - 1];
				if (worker.valid()) publish(OSF_PROFILE_CALL("Registry.File.Wait", worker.get()));
				else publish(prepare(discovery.files[first + i]));
			}
			first += count;
		}
		return visit;
	}
}
