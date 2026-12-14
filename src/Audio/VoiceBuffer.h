#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace OSF::Audio
{
	// A single immutable snapshot, shared by the speaker and its queued job. No
	// caller pointers, mapping views or OS handles survive the submission call.
	class VoiceBuffer
	{
	public:
		using Ptr = std::shared_ptr<const VoiceBuffer>;
		static constexpr std::uint32_t kMaxClipBytes = 16u << 20;
		static constexpr std::uint32_t kMaxPendingBytes = 64u << 20;

		static Ptr Copy(const void* data, std::uint32_t bytes, std::uint32_t rate, std::uint32_t channels);
		static Ptr CopyShared(std::string_view token, std::uint32_t bytes, std::uint32_t rate, std::uint32_t channels);
		~VoiceBuffer();

		std::span<const std::uint8_t> Bytes() const { return { data.get(), size }; }
		const std::uint32_t sampleRate, channels; // both zero for encoded audio
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
		static std::uint32_t PendingBytes();
#endif

	private:
		VoiceBuffer(std::uint32_t rate, std::uint32_t count) : sampleRate(rate), channels(count) {}
		std::unique_ptr<std::uint8_t[]> data;
		std::uint32_t size{};
	};
}
