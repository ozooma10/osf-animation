#pragma once

#include "Audio/WwiseBackend.h"
#include "Audio/OneShotMedia.h"
#include "Audio/VoiceBuffer.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>
#include <unordered_map>

// Playback only through the game's Wwise engine, so the game mix (volume sliders, pause, ducking) applies.
// "event:" specs post baked events; file paths post as external sources (non-.wem decoded and wrapped as PCM .wem).
// No private-device fallback: a cue Wwise can't take is logged and skipped.
// Play() is any-thread and does no I/O; media prep runs on a bounded worker queue. StopAll invalidates in-flight work by epoch.

namespace OSF::Audio
{
	class SoundService
	{
	public:
		static SoundService& GetSingleton();

		// Frame drain only: returns an owned actor-following emitter, or 0 on failure.
		std::uint64_t PrepareRoleEmitter(RE::Actor* a_actor);
		void TickRoleEmitters(); // verified frame hook only

		// a_slot is a per-actor voice channel (0 = unslotted, layers): a new Play cuts that slot's previous voice.
		// a_gameObject 0 = listener.
		void Play(std::uint64_t a_slot, const std::string& a_dataRelPath, std::uint64_t a_gameObject = 0);

		// Independent, bounded capability handles. Close retires the handle permanently and
		// serializes with submission: no queued job can post after Close returns.
		std::uint64_t CreateChannel(bool a_latestPending = false, std::uint32_t a_maxAgeMs = 0);
		// OneShot reads a loose file on each job and retains its bytes only until EndOfEvent.
		// A successful return means queue admission. Channel lifetime still belongs to the caller.
		enum class FileLifetime { Cached, OneShot };
		bool PlayChannel(std::uint64_t a_channel, const std::string& a_spec, std::uint64_t a_detectedNs = 0,
			std::uint64_t a_gameObject = 0, FileLifetime a_lifetime = FileLifetime::Cached);
		bool CloseChannel(std::uint64_t a_channel);
		bool BindSlot(std::uint64_t a_slot, std::uint64_t a_channel);

		// One private channel per speaking reference. Only IDs cross the frame boundary.
		std::int32_t PlayVoice(std::uint32_t actor, const char* file, float volume);
		std::int32_t PlayVoiceBuffer(std::uint32_t actor, VoiceBuffer::Ptr buffer, float volume);
		bool StopVoice(std::uint32_t actor);
		bool StopVoiceByHandle(std::int32_t handle);
		OneShotMedia::Result QueryVoice(std::int32_t handle);
#ifdef OSF_AUDIO_TEST
		bool WaitIdleForTest();
#endif
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
		OneShotMedia::Stats InspectOneShots()
		{
			std::lock_guard guard(lock);
			return OneShotMedia::Inspect();
		}
#endif

		// For world replacement (load); normal scene teardown lets short tails finish.
		void StopAll();

#ifdef OSF_ANIMATION_SMOKE
		std::vector<Wwise::EmitterObservation> EmittersForSmoke()
		{
			std::lock_guard guard(lock);
			return Wwise::ObserveRoleEmitters();
		}
		std::uint32_t VoiceForSmoke(std::uint64_t a_slot)
		{
			std::lock_guard guard(lock);
			const auto it = slots.find(a_slot);
			return it == slots.end() ? 0 : it->second.playingID;
		}
		std::uint32_t ChannelVoiceForSmoke(std::uint64_t a_channel)
		{
			std::lock_guard guard(lock);
			const auto it = channels.find(a_channel);
			return it == channels.end() ? 0 : it->second.playingID;
		}
#endif

	private:
		struct PlayTicket
		{
			std::uint64_t epoch = 0;
			std::uint64_t sequence = 0;
			std::uint64_t deadlineNs = 0;
			std::int32_t voice = 0;
			float gain = 1.0f;
		};

		struct SlotVoice
		{
			std::uint64_t sequence = 0;
			std::uint32_t playingID = 0;
			std::uint64_t gameObject = 0;
		};

		struct SlotOrderEntry
		{
			std::uint64_t slot = 0;
			std::uint64_t sequence = 0;
		};

		struct Channel : SlotVoice {
			std::int32_t voiceHandle{}; // published standalone line, independent of Speaker::pending
			bool latestPending{};
			std::uint32_t maxAgeMs{};
			std::uint64_t latestAdmitted{};
		};

		struct Speaker {
			std::uint32_t actor{};
			std::int32_t pending{};
			std::string file;
			VoiceBuffer::Ptr buffer;
			float gain{};
			std::uint64_t emitter{};
		};

		static bool ValidChannelSpec(const std::string& spec, FileLifetime lifetime);
		std::uint64_t CreateChannelLocked(bool latestPending, std::uint32_t maxAgeMs);
		static bool StopChannelVoiceLocked(Channel& voice);
		bool CloseChannelLocked(std::uint64_t channel);
		std::int32_t QueueVoice(std::uint32_t actor, std::string file, VoiceBuffer::Ptr buffer, float volume);
		void TickSpeakers();
		bool EnqueueMedia(std::uint64_t a_slot, std::uint64_t a_channel, const std::string& a_dataRelPath,
			std::uint64_t a_gameObject, std::uint64_t a_detectedNs, FileLifetime a_lifetime, PlayTicket ticket,
			VoiceBuffer::Ptr buffer = {});
		void FailPending(std::uint64_t channel, std::int32_t handle);

		[[nodiscard]] PlayTicket BeginPlay(std::uint64_t a_slot, std::uint64_t& a_channel, std::uint64_t a_detectedNs);
		// Caller holds lock for these helpers. Commit holds it through post AND publication.
		[[nodiscard]] bool TicketCurrent(std::uint64_t a_slot, std::uint64_t a_channel, const PlayTicket& a_ticket) const;
		bool Ready(std::uint64_t a_slot, std::uint64_t a_channel, const PlayTicket& a_ticket, const char* a_cancelPoint) const;
		void PublishVoice(std::uint64_t a_slot, std::uint32_t a_playingID, const PlayTicket& a_ticket, std::uint64_t a_gameObject = 0);
		bool Commit(std::uint64_t a_slot, std::uint64_t a_channel, const PlayTicket& a_ticket,
			std::string_view a_spec, std::uint64_t a_gameObject, const std::function<std::uint32_t()>& a_post);
		bool PlayImpl(std::uint64_t a_slot, std::uint64_t a_channel, const std::string& a_spec, std::uint64_t a_gameObject,
			std::uint64_t a_detectedNs = 0, FileLifetime a_lifetime = FileLifetime::Cached);

		std::mutex lock;
		std::unordered_map<std::uint64_t, SlotVoice> slots;
		std::unordered_map<std::uint64_t, Channel> channels;
		std::unordered_map<std::uint64_t, Speaker> speakers; // keyed by private channel
		std::uint32_t nextVoice{};
		std::unordered_map<std::uint64_t, std::uint64_t> bindings;
		std::deque<SlotOrderEntry> slotOrder;
		std::deque<SlotVoice> unslottedVoices;           // stopped on world teardown
		std::uint64_t teardownEpoch = 1;
		std::uint64_t nextSequence = 1;
		std::uint64_t nextChannel = 1;
	};
}
