#include "Audio/WwiseBackend.h"
#include "Audio/PcmWem.h"
#include "Audio/VoiceBuffer.h"

#include <filesystem>

// miniaudio is used only as a decoder; device I/O is compiled out. Not /Wall-clean.
#pragma warning(push, 0)
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_DEVICE_IO
#include <miniaudio.h>
#pragma warning(pop)

// A miniaudio platform header defines ERROR, which breaks REX::ERROR.
#ifdef ERROR
#undef ERROR
#endif

namespace OSF::Audio::Wwise
{
	namespace
	{
		PreparedMedia BuildPcmWem(std::span<const std::byte> pcm, std::uint32_t channels, std::uint32_t sampleRate, float gain)
		{
			if (pcm.empty() || pcm.size() > kMaxMediaBytes) return {};
			const auto size = static_cast<std::uint32_t>(pcm.size()) + kPcmWemHeaderBytes;
			auto* buf = static_cast<std::uint8_t*>(_aligned_malloc(size, 16));
			if (!buf) return {};
			WritePcmWemHeader(std::span<std::uint8_t, kPcmWemHeaderBytes>(buf, kPcmWemHeaderBytes),
				static_cast<std::uint32_t>(pcm.size()), channels, sampleRate);
			auto* samples = reinterpret_cast<std::int16_t*>(buf + kPcmWemHeaderBytes);
			std::memcpy(samples, pcm.data(), pcm.size());
			ApplyVoiceGain({ samples, pcm.size() / sizeof(std::int16_t) }, gain);
			return { buf, size, RE::BGSAudio::AkCodecID::kPCM };
		}

		// Empty on decode failure; the cue is skipped.
		PreparedMedia Decode(const std::wstring& a_path, const VoiceBuffer* source, float gain, float* seconds)
		{
			ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 0, 0);
			ma_decoder decoder;
			const auto open = [&] {
				if (source) return ma_decoder_init_memory(source->Bytes().data(), source->Bytes().size(), &cfg, &decoder);
				return ma_decoder_init_file_w(a_path.c_str(), &cfg, &decoder);
			};
			if (open() != MA_SUCCESS) {
				REX::DEBUG("[Audio] cannot decode '{}'", std::filesystem::path(a_path).string());
				return {};
			}

			std::uint32_t channels = decoder.outputChannels;
			// Only mono/stereo AkChannelConfig masks are RE-proven; re-open forcing a stereo downmix.
			if (channels > 2) {
				ma_decoder_uninit(&decoder);
				cfg = ma_decoder_config_init(ma_format_s16, 2, 0);
				if (open() != MA_SUCCESS) {
					REX::DEBUG("[Audio] cannot re-open '{}' for stereo downmix",
						std::filesystem::path(a_path).string());
					return {};
				}
				channels = decoder.outputChannels;
			}
			// Close the file even on allocation failure while growing the decode buffers.
			const std::unique_ptr<ma_decoder, decltype(&ma_decoder_uninit)> cleanup(&decoder, ma_decoder_uninit);
			const std::uint32_t sampleRate = decoder.outputSampleRate;
			if (!channels || channels > 2 || !sampleRate) return {};

			// Chunked: mp3/vorbis report only an estimated length.
			std::vector<std::int16_t> pcm;
			constexpr std::size_t kFramesPerRead = 4096;
			std::vector<std::int16_t> chunk(kFramesPerRead * channels);
			for (;;) {
				ma_uint64 got = 0;
				const ma_result r = ma_decoder_read_pcm_frames(&decoder, chunk.data(), kFramesPerRead, &got);
				if (source && r != MA_SUCCESS && r != MA_AT_END) return {};
				if (got * channels > kMaxMediaBytes / sizeof(std::int16_t) - pcm.size()) {
					REX::DEBUG("[Audio] decoded '{}' exceeds {} bytes — aborting",
						std::filesystem::path(a_path).string(), kMaxMediaBytes);
					return {};
				}
				if (got != 0) {
					pcm.insert(pcm.end(), chunk.begin(),
						chunk.begin() + static_cast<std::ptrdiff_t>(got * channels));
				}
				if (r != MA_SUCCESS || got < kFramesPerRead) {
					break;
				}
			}
			if (pcm.empty()) {
				REX::DEBUG("[Audio] '{}' decoded to 0 frames", std::filesystem::path(a_path).string());
				return {};
			}
			const auto frames = pcm.size() / channels;
			if (seconds) *seconds = static_cast<float>(frames) / static_cast<float>(sampleRate);
			return BuildPcmWem(std::as_bytes(std::span(pcm)), channels, sampleRate, gain);
		}
	}

	PreparedMedia DecodeToPcmWem(const std::wstring& path, float gain, float* seconds)
	{
		return Decode(path, nullptr, gain, seconds);
	}

	OwnedMedia PrepareVoiceBuffer(const VoiceBuffer& source, float gain)
	{
		float seconds = -1.0f;
		PreparedMedia media;
		if (source.sampleRate) {
			const auto bytes = source.Bytes();
			const auto frames = bytes.size() / (sizeof(std::int16_t) * source.channels);
			seconds = static_cast<float>(frames) / static_cast<float>(source.sampleRate);
			media = BuildPcmWem(std::as_bytes(bytes), source.channels, source.sampleRate, gain);
		} else {
			media = Decode(L"voice buffer", &source, gain, &seconds);
		}
		return { std::unique_ptr<void, OwnedMedia::Free>(media.data), media.size, media.codec, seconds };
	}
}
