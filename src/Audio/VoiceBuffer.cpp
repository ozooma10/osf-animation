#include "Audio/VoiceBuffer.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <string>

namespace OSF::Audio
{
	namespace
	{
		constinit std::atomic<std::uint32_t> pendingBytes{};

		bool ValidFormat(std::uint32_t bytes, std::uint32_t rate, std::uint32_t channels)
		{
			if (!bytes || bytes > VoiceBuffer::kMaxClipBytes) return false;
			if (!rate && !channels) return true;
			return rate >= 8000 && rate <= 96000 && (channels == 1 || channels == 2) &&
				bytes % (channels * sizeof(std::int16_t)) == 0;
		}
	}

	VoiceBuffer::Ptr VoiceBuffer::Copy(const void* source, std::uint32_t bytes, std::uint32_t rate, std::uint32_t channels)
	{
		if (!source || !ValidFormat(bytes, rate, channels)) return {};
		auto buffer = std::shared_ptr<VoiceBuffer>(new VoiceBuffer(rate, channels));
		// Count snapshots held by workers even after cancellation. The last owner
		// releases the reservation on every exit, including allocation failure.
		auto held = pendingBytes.load(std::memory_order_relaxed);
		do {
			if (bytes > kMaxPendingBytes - held) return {};
		} while (!pendingBytes.compare_exchange_weak(held, held + bytes, std::memory_order_relaxed));
		buffer->size = bytes;
		buffer->data = std::make_unique_for_overwrite<std::uint8_t[]>(bytes);
		std::memcpy(buffer->data.get(), source, bytes);
		return buffer;
	}

	VoiceBuffer::Ptr VoiceBuffer::CopyShared(std::string_view token, std::uint32_t bytes, std::uint32_t rate, std::uint32_t channels)
	{
		if (!ValidFormat(bytes, rate, channels) || token.empty() || token.size() > 64 ||
			token.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string_view::npos) return {};

		// Accept only a short token within this Windows session's OSF namespace.
		const std::string name = "Local\\OSFVoice_" + std::string(token);
		const std::unique_ptr<void, decltype(&CloseHandle)> mapping(
			OpenFileMappingA(FILE_MAP_READ, FALSE, name.c_str()), CloseHandle);
		if (!mapping) return {};
		const std::unique_ptr<const void, decltype(&UnmapViewOfFile)> view(
			MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, bytes), UnmapViewOfFile);
		// A producer can reserve a mapping without committing all of its pages.
		MEMORY_BASIC_INFORMATION region{};
		if (!view || !VirtualQuery(view.get(), &region, sizeof(region)) ||
			region.State != MEM_COMMIT || region.RegionSize < bytes) return {};
		return Copy(view.get(), bytes, rate, channels);
	}

	VoiceBuffer::~VoiceBuffer()
	{
		data.reset();
		pendingBytes.fetch_sub(size, std::memory_order_relaxed);
	}

#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
	std::uint32_t VoiceBuffer::PendingBytes() { return pendingBytes.load(std::memory_order_relaxed); }
#endif
}
