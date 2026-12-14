#pragma once

#include <expected>
#include <malloc.h>
#include <memory>

namespace OSF::Audio { class VoiceBuffer; }

// Posts through the game's statically linked Wwise (RE::BGSAudio::AkSoundEngine), so the game mix applies.

namespace OSF::Audio::Wwise
{
	// Actor reads/updates run on the verified frame drain; SoundService serializes
	// these functions with submissions and world teardown. Zero selects listener.
	void InitializeRoleEmitters();
	std::uint64_t PrepareRoleEmitter(RE::Actor* a_actor);
	enum class EmitterError { ActorUnavailable, BackendFailure };
	using EmitterResult = std::expected<std::uint64_t, EmitterError>;
	struct RetiredEmitter {
		std::uint64_t id;
		EmitterError reason;
	};
	EmitterResult PrepareVoiceEmitter(std::uint32_t a_actorId);
	bool RoleEmitterCurrent(std::uint64_t a_gameObject);
	std::vector<RetiredEmitter> TickRoleEmitters();
	void ResetRoleEmitters();
#ifdef OSF_ANIMATION_SMOKE
	struct EmitterObservation {
		std::uint64_t id; std::uint32_t actor; RE::BGSAudio::AkSoundPosition position; std::uint64_t updates;
	};
	std::vector<EmitterObservation> ObserveRoleEmitters();
	std::size_t CachedBytesForSmoke();
#endif

	// Borrowed from the process-lifetime media cache; preparation does no Wwise submission.
	struct PreparedMedia
	{
		void* data{};
		std::uint32_t size{};
		RE::BGSAudio::AkCodecID codec{ RE::BGSAudio::AkCodecID::kVorbis };
	};
	PreparedMedia PrepareExternalFile(const std::wstring& a_path);
	// Uncached media belongs to the worker until Wwise accepts the post.
	struct OwnedMedia
	{
		struct Free { void operator()(void* data) const noexcept { _aligned_free(data); } };
		std::unique_ptr<void, Free> data;
		std::uint32_t size{};
		RE::BGSAudio::AkCodecID codec{};
		float seconds{ -1.0f };

		PreparedMedia View() const noexcept { return { data.get(), size, codec }; }
	};
	inline constexpr std::size_t kMaxMediaBytes = 64u << 20;
	PreparedMedia DecodeToPcmWem(const std::wstring& path, float gain = 1.0f, float* seconds = nullptr);
	OwnedMedia PrepareUncachedFile(const std::wstring& a_path, float a_gain = 1.0f);
	OwnedMedia PrepareVoiceBuffer(const VoiceBuffer& source, float gain);
	// No file I/O or decoding. The caller serializes its final validity check and this commit.
	std::uint32_t PostPreparedFile(const PreparedMedia& a_media, std::uint64_t a_gameObject = 0,
		void* a_oneShotCookie = nullptr);
	// AK::SoundEngine::GetIDFromString: FNV-1 32-bit over the lowercased name (basis 0x811C9DC5, prime 0x1000193).
	std::uint32_t HashEventName(std::string_view a_name);

	// "event:" spec -> AkUniqueID (hex literal verbatim, else hashed); nullopt for file paths / "$pool" refs.
	std::optional<std::uint32_t> ParseEventSpec(std::string_view a_spec);

	// gameObject 0 = listener. Returns the AkPlayingID (0 = rejected, usually an event not in a loaded bank). Any thread.
	std::uint32_t PostEvent(std::uint32_t a_eventID, std::uint64_t a_gameObject = 0);

	// Any thread; harmless on a retired playing ID. True when a stop was issued.
	bool StopVoice(std::uint32_t a_playingID);

	// .wem or a miniaudio-decodable format. A raw .wav posted as bytes is silent, hence the decode.
	bool IsWwiseExternalSource(std::string_view a_path);

	// Game-root-relative 'Data\...' path via the process file API (so MO2/USVFS resolves), prepared once into a process-lifetime cache.
	// Returns the AkPlayingID (0 = failed). Any thread. Gate on IsWwiseExternalSource first.
	std::uint32_t PostExternalFile(const std::wstring& a_path, std::uint64_t a_gameObject = 0);
}
