#include "Audio/SoundService.h"
#include "Audio/VoiceService.h"
#include "Util/MonotonicClock.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace OSF::Audio
{
	using OneShotMedia::State;

	std::int32_t VoiceService::Play(RE::Actor* actor, const char* file, float volume) noexcept
	{
		try {
			return actor ? SoundService::GetSingleton().PlayVoice(actor->GetFormID(), file, volume) : 0;
		} catch (...) { return 0; }
	}

	std::int32_t VoiceService::PlayMemory(RE::Actor* actor, const void* data, std::uint32_t bytes, float volume,
		std::uint32_t sampleRate, std::uint32_t channels) noexcept
	{
		try {
			if (!actor) return 0;
			return SoundService::GetSingleton().PlayVoiceBuffer(actor->GetFormID(),
				VoiceBuffer::Copy(data, bytes, sampleRate, channels), volume);
		} catch (...) { return 0; }
	}

	std::int32_t VoiceService::PlayShared(RE::Actor* actor, const char* token, std::uint32_t bytes, float volume,
		std::uint32_t sampleRate, std::uint32_t channels) noexcept
	{
		try {
			if (!actor || !token) return 0;
			return SoundService::GetSingleton().PlayVoiceBuffer(actor->GetFormID(),
				VoiceBuffer::CopyShared(token, bytes, sampleRate, channels), volume);
		} catch (...) { return 0; }
	}

	bool VoiceService::Stop(RE::Actor* actor) noexcept
	{
		try {
			return actor && SoundService::GetSingleton().StopVoice(actor->GetFormID());
		} catch (...) { return false; }
	}

	bool VoiceService::StopByHandle(std::int32_t handle) noexcept
	{
		try {
			return SoundService::GetSingleton().StopVoiceByHandle(handle);
		} catch (...) { return false; }
	}

	std::int32_t VoiceService::GetState(std::int32_t handle) noexcept
	{
		try {
			return static_cast<std::int32_t>(SoundService::GetSingleton().QueryVoice(handle).state);
		} catch (...) { return 0; }
	}

	float VoiceService::GetDuration(std::int32_t handle) noexcept
	{
		try {
			return SoundService::GetSingleton().QueryVoice(handle).seconds;
		} catch (...) { return -1.0f; }
	}

	std::int32_t SoundService::PlayVoice(std::uint32_t actor, const char* file, float volume)
	{
		if (!actor || !file || ::strnlen(file, 4097) > 4096) return 0;
		std::string path(file);
		if (!ValidChannelSpec(path, FileLifetime::OneShot) || !Wwise::IsWwiseExternalSource(path)) {
			REX::WARN("[Audio] PlayVoice requires a supported Data-relative file");
			return 0;
		}
		return QueueVoice(actor, std::move(path), {}, volume);
	}

	std::int32_t SoundService::PlayVoiceBuffer(std::uint32_t actor, VoiceBuffer::Ptr buffer, float volume)
	{
		if (!actor || !buffer) return 0;
		return QueueVoice(actor, {}, std::move(buffer), volume);
	}

	std::int32_t SoundService::QueueVoice(std::uint32_t actor, std::string path, VoiceBuffer::Ptr buffer, float volume)
	{
		std::lock_guard guard(lock);
		// Process-local positive Papyrus integers. Vary the initial value across launches.
		if (!nextVoice) nextVoice = 1u + static_cast<std::uint32_t>(Util::MonotonicNs() & 0x3fffffffu);
		if (nextVoice > INT32_MAX) return 0;
		auto it = std::ranges::find_if(speakers, [actor](const auto& entry) { return entry.second.actor == actor; });
		if (it == speakers.end()) {
			if (speakers.size() >= OneShotMedia::kSlots) return 0;
			const auto channel = CreateChannelLocked(true, 0);
			if (!channel) return 0;
			try {
				it = speakers.try_emplace(channel).first;
			} catch (...) {
				channels.erase(channel);
				throw;
			}
			it->second.actor = actor;
		}
		auto& speaker = it->second;
		// This also invalidates a worker that is already decoding the old request.
		// Keep any published voice until the replacement successfully posts.
		OneShotMedia::Record({ speaker.pending, State::Cancelled });
		speaker.pending = static_cast<std::int32_t>(nextVoice++);
		speaker.file = std::move(path);
		speaker.buffer = std::move(buffer);
		speaker.gain = std::isnan(volume) ? 1.0f : std::clamp(volume, 0.0f, 1.0f);
		speaker.emitter = 0;
		return speaker.pending;
	}

	bool SoundService::StopVoice(std::uint32_t actor)
	{
		if (!actor) return false;
		std::lock_guard guard(lock);
		const auto it = std::ranges::find_if(speakers, [actor](const auto& entry) { return entry.second.actor == actor; });
		if (it != speakers.end()) {
			OneShotMedia::Record({ it->second.pending, State::Cancelled });
			CloseChannelLocked(it->first);
			speakers.erase(it);
		}
		return true;
	}

	OneShotMedia::Result SoundService::QueryVoice(std::int32_t handle)
	{
		if (handle <= 0) return {};
		std::lock_guard guard(lock);
		for (const auto& [channel, speaker] : speakers) {
			(void)channel;
			if (speaker.pending == handle) return { handle, State::Pending };
		}
		return OneShotMedia::Lookup(handle);
	}

	void SoundService::FailPending(std::uint64_t channel, std::int32_t handle)
	{
		std::lock_guard guard(lock);
		const auto it = speakers.find(channel);
		if (it == speakers.end() || it->second.pending != handle) return;
		auto& speaker = it->second;
		// Actor loss and explicit cancellation already retired their pending handle.
		OneShotMedia::Record({ handle, State::Failed });
		speaker.pending = 0;
	}

	// Verified frame only, under the same lock as admission, channel commit and StopAll.
	void SoundService::TickSpeakers()
	{
		for (auto it = speakers.begin(); it != speakers.end();) {
			auto channel = it->first;
			auto& speaker = it->second;
			if (speaker.buffer || !speaker.file.empty()) {
				bool queued = false;
				auto failure = State::Failed;
				try {
					const auto emitter = Wwise::PrepareVoiceEmitter(speaker.actor);
					if (emitter) {
						speaker.emitter = *emitter;
						auto ticket = BeginPlay(0, channel, 0);
						ticket.voice = speaker.pending;
						ticket.gain = speaker.gain;
						queued = ticket.sequence &&
							EnqueueMedia(0, channel, speaker.file, speaker.emitter, 0, FileLifetime::OneShot, ticket,
								std::move(speaker.buffer));
					} else if (emitter.error() == Wwise::EmitterError::ActorUnavailable) {
						failure = State::Cancelled;
					}
				} catch (...) {
					REX::WARN("[Audio] Voice queue failed for actor {:08X}", speaker.actor);
				}
				speaker.file.clear();
				speaker.buffer.reset();
				if (!queued) {
					OneShotMedia::Record({ speaker.pending, failure });
					speaker.pending = 0;
				}
			} else if (speaker.pending && !Wwise::RoleEmitterCurrent(speaker.emitter)) {
				// Registry eviction can also invalidate an emitter between frame ticks.
				OneShotMedia::Record({ speaker.pending, State::Failed });
				speaker.pending = 0;
			}
			if (!speaker.pending && !channels.at(channel).playingID) {
				CloseChannelLocked(channel);
				it = speakers.erase(it);
			} else ++it;
		}
	}
}
