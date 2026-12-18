#include "Audio/VoiceBuffer.h"
#include "Audio/WwiseBackend.h"
#include "Check.h"

#include <Windows.h>
#include <array>
#include <cstring>

using OSF::Audio::VoiceBuffer;
using OSF::Test::Check;

void TestVoiceBuffer()
{
	using OSF::Audio::Wwise::PrepareVoiceBuffer;
	std::array<std::int16_t, 4> samples{ 128, -128, 256, -256 };
	Check(!VoiceBuffer::Copy(nullptr, 1, 0, 0) && !VoiceBuffer::Copy(samples.data(), 0, 0, 0) &&
		!VoiceBuffer::Copy(samples.data(), VoiceBuffer::kMaxClipBytes + 1, 0, 0) &&
		!VoiceBuffer::Copy(samples.data(), 1, 24000, 1) && !VoiceBuffer::Copy(samples.data(), 2, 24000, 2) &&
		!VoiceBuffer::Copy(samples.data(), 6, 24000, 3) && !VoiceBuffer::Copy(samples.data(), 2, 0, 1) &&
		!VoiceBuffer::Copy(samples.data(), 2, 24000, 0) && !VoiceBuffer::Copy(samples.data(), 2, 7999, 1) &&
		!VoiceBuffer::Copy(samples.data(), 2, 96001, 1) && !VoiceBuffer::PendingBytes(),
		"refuse missing, oversized and misaligned input and invalid PCM formats before copying");

	{
		const auto stereo = VoiceBuffer::Copy(samples.data(), sizeof(samples), 48000, 2);
		samples.fill(0);
		if (!Check(stereo && VoiceBuffer::PendingBytes() == sizeof(samples), "stereo snapshot reserved")) return;
		const auto output = PrepareVoiceBuffer(*stereo, 0.5f);
		const std::int16_t expected[]{ 64, -64, 128, -128 };
		Check(output.data && output.size == 72 && output.seconds == 2.0f / 48000 &&
			reinterpret_cast<std::uintptr_t>(output.data.get()) % 16 == 0 &&
			std::memcmp(static_cast<const char*>(output.data.get()) + 64, expected, sizeof(expected)) == 0,
			"raw PCM survives caller reuse and becomes an aligned stereo WEM at requested gain");
	}
	{
		// Two mono samples in a complete RIFF/WAVE container. Use the real miniaudio decoder.
		std::uint8_t wav[] = {
			'R','I','F','F', 40,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0,1,0,
			0xc0,0x5d,0,0, 0x80,0xbb,0,0, 2,0,16,0, 'd','a','t','a', 4,0,0,0, 0,4,0,0xfc
		};
		const auto encoded = VoiceBuffer::Copy(wav, sizeof(wav), 0, 0);
		std::memset(wav, 0, sizeof(wav));
		if (!Check(encoded != nullptr, "WAV copied")) return;
		const auto output = PrepareVoiceBuffer(*encoded, 0.25f);
		const std::int16_t expected[]{ 256, -256 };
		Check(output.data && output.size == 68 && output.seconds == 2.0f / 24000 &&
			std::memcmp(static_cast<const char*>(output.data.get()) + 64, expected, sizeof(expected)) == 0,
			"in-memory WAV decodes from the snapshot with duration and gain");
	}
	{
		const auto token = "osf_test_" + std::to_string(GetCurrentProcessId());
		const auto name = "Local\\OSFVoice_" + token;
		Check(!VoiceBuffer::CopyShared(token, 4, 0, 0) && !VoiceBuffer::CopyShared("", 4, 0, 0) &&
			!VoiceBuffer::CopyShared("..\\other", 4, 0, 0), "missing or invalid mapping refused");
		const auto mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4096, name.c_str());
		if (!Check(mapping != nullptr, "create page-file-backed test mapping")) return;
		auto* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 4096);
		if (Check(view != nullptr, "map test producer")) {
			std::memset(view, 0x5a, 4096);
			const auto clip = VoiceBuffer::CopyShared(token, 4096, 24000, 1);
			Check(!VoiceBuffer::CopyShared(token, 8192, 24000, 1), "do not read beyond mapped pages");
			std::memset(view, 0, 4096);
			UnmapViewOfFile(view);
			Check(clip && clip->Bytes().front() == 0x5a && clip->Bytes().back() == 0x5a, "shared input snapshotted");
		}
		CloseHandle(mapping);
		Check(!VoiceBuffer::CopyShared(token, 4, 0, 0), "no OSF mapping handle or view retained");
		const auto reserved = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE,
			0, 4096, name.c_str());
		if (Check(reserved != nullptr, "create uncommitted input mapping")) {
			Check(!VoiceBuffer::CopyShared(token, 4, 0, 0), "uncommitted input refused before reading");
			CloseHandle(reserved);
		}
	}
	{
		std::vector<std::uint8_t> input(VoiceBuffer::kMaxClipBytes);
		std::vector<VoiceBuffer::Ptr> full;
		for (unsigned i = 0; i < VoiceBuffer::kMaxPendingBytes / VoiceBuffer::kMaxClipBytes; ++i)
			full.push_back(VoiceBuffer::Copy(input.data(), VoiceBuffer::kMaxClipBytes, 0, 0));
		Check(VoiceBuffer::PendingBytes() == VoiceBuffer::kMaxPendingBytes &&
			!VoiceBuffer::Copy(input.data(), 1, 0, 0), "pending audio cap includes every snapshot");
		full.pop_back();
		Check(VoiceBuffer::Copy(input.data(), VoiceBuffer::kMaxClipBytes, 0, 0) != nullptr,
			"released capacity is reusable");
	}
	Check(!VoiceBuffer::PendingBytes(), "all input reservations released");
}
