#include "Audio/SoundService.h"

#include "Audio/WwiseBackend.h"
#include "Profiling/Profile.h"
#include "Testing/D3AudioProbe.h"
#include "Util/MonotonicClock.h"

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <thread>

namespace OSF::Audio
{
	namespace
	{
		constexpr std::size_t kAudioWorkerCount = 2;
		constexpr std::size_t kMaxPendingAudioJobs = 256;
		constexpr std::size_t kMaxTrackedUnslottedVoices = 256;
		constexpr std::size_t kMaxTrackedSlottedVoices = 4096;
		constexpr std::size_t kMaxSlotOrderRecords = 8192;

		// Leaked on purpose: avoids static-destruction races with decoder/Wwise code at process exit.
		class AudioWorker
		{
		public:
			static AudioWorker& GetSingleton()
			{
				static auto* instance = new AudioWorker();
				return *instance;
			}

			struct Job {
				std::uint64_t channel{}; // owner for cancellation; zero only for legacy playback
				std::uint64_t coalescingKey{}; // nonzero only for latest-pending channels
				std::function<void()> run;
#ifdef OSF_ANIMATION_SMOKE
				std::uint64_t d3{};
#endif
			};
			bool Enqueue(Job a_job)
			{
				{
#ifdef OSF_ANIMATION_SMOKE
					const auto d3 = a_job.d3;
#endif
					std::lock_guard lock{ _mutex };
					if (a_job.coalescingKey) {
						for (auto& waiting : _jobs) if (waiting.coalescingKey == a_job.coalescingKey) {
#ifdef OSF_ANIMATION_SMOKE
							{
								Testing::D3AudioProbe::AudioContext context(waiting.d3);
								Testing::D3AudioProbe::Point(waiting.d3, "coalescedNs");
							}
#endif
							waiting = std::move(a_job); // retains FIFO position; no extra queue slot
#ifdef OSF_ANIMATION_SMOKE
							Testing::D3AudioProbe::Point(d3, "queueDepth", _jobs.size());
#endif
							return true;
						}
					}
					if (_jobs.size() >= kMaxPendingAudioJobs) {
#ifdef OSF_ANIMATION_SMOKE
						Testing::D3AudioProbe::Point(d3, "queueDepth", _jobs.size());
#endif
						return false;
					}
					_jobs.push_back(std::move(a_job));
					OSF_PROFILE_GAUGE("Audio.QueueDepth", _jobs.size());
#ifdef OSF_ANIMATION_SMOKE
					Testing::D3AudioProbe::Point(d3, "queueDepth", _jobs.size());
#endif
#ifdef OSF_AUDIO_TEST
					++_pending;
#endif
				}
				_cv.notify_one();
				return true;
			}

			void Revoke(std::uint64_t channel = 0) {
				std::lock_guard l{_mutex};
				std::erase_if(_jobs, [&](const Job& job) {
					if (channel && job.channel != channel) return false;
#ifdef OSF_ANIMATION_SMOKE
					{
						Testing::D3AudioProbe::AudioContext context(job.d3);
						Testing::D3AudioProbe::Point(job.d3, "cancelledBeforePrepareNs");
					}
#endif
#ifdef OSF_AUDIO_TEST
					--_pending;
#endif
					return true;
				});
#ifdef OSF_AUDIO_TEST
				_idle.notify_all();
#endif
			}

#ifdef OSF_AUDIO_TEST
			bool WaitIdle()
			{
				std::unique_lock l{ _mutex };
				return _idle.wait_for(l, std::chrono::seconds(5), [&] { return _pending == 0; });
			}
#endif

		private:
			AudioWorker()
			{
				for (std::size_t i = 0; i < kAudioWorkerCount; ++i) {
					std::thread([this] { Run(); }).detach();
				}
			}

			void Run()
			{
				OSF_PROFILE_THREAD_NAME("OSF Audio Worker");
				for (;;) {
					Job job;
					{
						std::unique_lock lock{ _mutex };
						_cv.wait(lock, [&] { return !_jobs.empty(); });
						job = std::move(_jobs.front());
						_jobs.pop_front();
					}
					try {
						OSF_PROFILE_SCOPE("Audio.Job");
						job.run();
					} catch (const std::exception& e) {
						REX::ERROR("[Audio] background audio job failed: {}", e.what());
					} catch (...) {
						REX::ERROR("[Audio] background audio job failed with an unknown exception");
					}
#ifdef OSF_AUDIO_TEST
					job.run = {}; // Release captured inputs before publishing idle to tests.
					{ std::lock_guard l{ _mutex }; --_pending; }
					_idle.notify_all();
#endif
				}
			}

			std::mutex _mutex;
			std::condition_variable _cv;
			std::deque<Job> _jobs;
#ifdef OSF_AUDIO_TEST
			std::condition_variable _idle;
			std::size_t _pending{};
#endif
		};
	}

	SoundService& SoundService::GetSingleton()
	{
		// Leaked: detached workers capture it.
		static auto* instance = new SoundService();
		return *instance;
	}
#ifdef OSF_AUDIO_TEST
	bool SoundService::WaitIdleForTest() { return AudioWorker::GetSingleton().WaitIdle(); }
#endif

	std::uint64_t SoundService::PrepareRoleEmitter(RE::Actor* a_actor)
	{
		std::lock_guard l{ lock };
		return Wwise::PrepareRoleEmitter(a_actor);
	}

	void SoundService::TickRoleEmitters()
	{
		std::lock_guard l{ lock };
		OneShotMedia::Reap([this](std::uint64_t channel, std::uint32_t playing, std::int32_t handle) {
			// The channel may have closed or acquired a newer voice since the end callback.
			const auto it = channels.find(channel);
			if (it != channels.end() && it->second.playingID == playing && it->second.voiceHandle == handle) {
				it->second.playingID = 0;
				it->second.voiceHandle = 0;
			}
		});
		for (const auto& [id, reason] : Wwise::TickRoleEmitters()) {
			// Resolve pending work while the retirement reason is still known.
			// A posted voice follows the normal interruption and end callback path.
			for (auto& [channel, speaker] : speakers) {
				if (speaker.pending && speaker.emitter == id) {
					OneShotMedia::Record({ speaker.pending, reason == Wwise::EmitterError::ActorUnavailable ?
						OneShotMedia::State::Cancelled : OneShotMedia::State::Failed });
					speaker.pending = 0;
				}
			}
			// No pending decoder may post to an unregistered object. Commit checks the
			// same registry under this lock; already-published voices stop by playing ID.
			for (auto& [slot, voice] : slots) {
				(void)slot;
				if (voice.gameObject == id && voice.playingID) {
					Wwise::StopVoice(voice.playingID); voice.playingID = 0;
				}
			}
			for (auto& voice : unslottedVoices) {
				if (voice.gameObject == id && voice.playingID) {
					Wwise::StopVoice(voice.playingID); voice.playingID = 0;
				}
			}
			for (auto& [channel, voice] : channels) {
				(void)channel;
				if (voice.gameObject == id) StopChannelVoiceLocked(voice);
			}
		}
		TickSpeakers();
	}

	std::uint64_t SoundService::CreateChannel(bool a_latestPending, std::uint32_t a_maxAgeMs)
	{
		std::lock_guard l{ lock };
		return CreateChannelLocked(a_latestPending, a_maxAgeMs);
	}

	std::uint64_t SoundService::CreateChannelLocked(bool a_latestPending, std::uint32_t a_maxAgeMs)
	{
		if (!nextChannel || channels.size() >= kMaxTrackedSlottedVoices) return 0;
		const auto id = nextChannel++;
		Channel channel;
		channel.latestPending = a_latestPending;
		channel.maxAgeMs = a_maxAgeMs;
		channels.emplace(id, channel);
		return id;
	}

	bool SoundService::CloseChannel(std::uint64_t a_channel)
	{
		std::lock_guard l{ lock };
		return !speakers.contains(a_channel) && CloseChannelLocked(a_channel);
	}

	bool SoundService::StopChannelVoiceLocked(Channel& voice)
	{
		if (!voice.playingID) return false;
		const bool stopped = voice.voiceHandle ? OneShotMedia::Interrupt(voice.voiceHandle) : Wwise::StopVoice(voice.playingID);
		voice.playingID = 0;
		voice.voiceHandle = 0;
		return stopped;
	}

	bool SoundService::StopVoiceByHandle(std::int32_t handle)
	{
		if (handle <= 0) return false;
		std::lock_guard guard(lock);
		for (auto it = speakers.begin(); it != speakers.end(); ++it) {
			auto& speaker = it->second;
			auto& channel = channels.at(it->first);
			if (speaker.pending == handle) {
				// Clearing pending fences an in-flight decoder at Commit. A queued
				// replacement can be removed without touching the current line.
				OneShotMedia::Record({ handle, OneShotMedia::State::Cancelled });
				speaker.pending = 0;
				speaker.file.clear();
				speaker.buffer.reset();
				if (channel.playingID) AudioWorker::GetSingleton().Revoke(it->first);
			} else if (channel.voiceHandle == handle) {
				// Leave any newer pending submission (and its worker ticket) intact.
				if (!StopChannelVoiceLocked(channel)) return false;
			} else continue;
			if (!speaker.pending && !channel.playingID) {
				CloseChannelLocked(it->first);
				speakers.erase(it);
			}
			return true;
		}
		return false;
	}

	bool SoundService::CloseChannelLocked(std::uint64_t a_channel)
	{
		const auto it = channels.find(a_channel);
		if (it == channels.end()) return false;
		StopChannelVoiceLocked(it->second);
		channels.erase(it);
		AudioWorker::GetSingleton().Revoke(a_channel);
		std::erase_if(bindings, [=](const auto& entry) { return entry.second == a_channel; });
		return true;
	}

	bool SoundService::BindSlot(std::uint64_t a_slot, std::uint64_t a_channel)
	{
		std::lock_guard l{ lock };
		if (!a_slot || !channels.contains(a_channel) || speakers.contains(a_channel) || !nextSequence) return false;
		if (const auto it = bindings.find(a_slot); it != bindings.end()) return it->second == a_channel;
		if (bindings.size() >= kMaxTrackedSlottedVoices) return false;
		bindings.emplace(a_slot, a_channel);
		// Fence earlier legacy completions and stop any published legacy tail on opt-in.
		PublishVoice(a_slot, 0, {teardownEpoch, nextSequence++});
		return true;
	}

	bool SoundService::PlayChannel(std::uint64_t a_channel, const std::string& a_spec, std::uint64_t a_detectedNs,
		std::uint64_t a_gameObject, FileLifetime a_lifetime)
	{
		if (!a_detectedNs) a_detectedNs = Util::MonotonicNs();
		if (!a_channel || !ValidChannelSpec(a_spec, a_lifetime)) return false;
		return PlayImpl(0, a_channel, a_spec, a_gameObject, a_detectedNs, a_lifetime);
	}

	bool SoundService::ValidChannelSpec(const std::string& a_spec, FileLifetime a_lifetime)
	{
		if (a_spec.empty() || a_spec.size() > 4096 || a_spec.front() == '$') return false;
		if (a_lifetime == FileLifetime::OneShot &&
			(a_spec.find(':') != std::string::npos || a_spec.find('\0') != std::string::npos)) return false;
		if (!a_spec.starts_with("event:")) {
			const std::filesystem::path path(a_spec);
			if (path.has_root_path()) return false;
			for (const auto& part : path) if (part == "..") return false;
		}
		return true;
	}

	SoundService::PlayTicket SoundService::BeginPlay(std::uint64_t a_slot, std::uint64_t& a_channel, std::uint64_t a_detectedNs)
	{
		if (!a_channel) if (const auto it = bindings.find(a_slot); it != bindings.end()) a_channel = it->second;
		if (!nextSequence || (a_channel && !channels.contains(a_channel))) return {};
		const auto now = Util::MonotonicNs();
		if (a_detectedNs > now) return {};
		if (!a_detectedNs) a_detectedNs = now;
		const auto sequence = nextSequence++;
		const auto age = a_channel ? channels.at(a_channel).maxAgeMs : 0;
		return { teardownEpoch, sequence, age ? a_detectedNs + static_cast<std::uint64_t>(age) * 1000000 : 0 };
	}

	bool SoundService::TicketCurrent(std::uint64_t a_slot, std::uint64_t a_channel, const PlayTicket& a_ticket) const
	{
		if (!a_ticket.sequence || a_ticket.epoch != teardownEpoch) return false;
		if (a_ticket.voice) {
			const auto speaker = speakers.find(a_channel);
			if (speaker == speakers.end() || speaker->second.pending != a_ticket.voice) return false;
		}
		if (a_channel) {
			const auto it = channels.find(a_channel);
			return it != channels.end() && it->second.sequence <= a_ticket.sequence;
		}
		const auto it = slots.find(a_slot);
		return !a_slot || (!bindings.contains(a_slot) && (it == slots.end() || it->second.sequence <= a_ticket.sequence));
	}

	bool SoundService::Ready(std::uint64_t slot, std::uint64_t channel, const PlayTicket& ticket, const char* cancelPoint) const {
		const char* reason = nullptr;
		if (!TicketCurrent(slot, channel, ticket)) reason = cancelPoint;
		else if (channel && channels.at(channel).latestPending && channels.at(channel).latestAdmitted > ticket.sequence)
			reason = "supersededNs";
		else if (ticket.deadlineNs && Util::MonotonicNs() >= ticket.deadlineNs) reason = "expiredNs";
#ifdef OSF_ANIMATION_SMOKE
		if (reason) Testing::D3AudioProbe::Point(Testing::D3AudioProbe::Current(), reason);
#endif
		return !reason;
	}

	bool SoundService::Commit(std::uint64_t a_slot, std::uint64_t a_channel, const PlayTicket& a_ticket,
		std::string_view a_spec, std::uint64_t a_gameObject, const std::function<std::uint32_t()>& a_post)
	{
		// Preparation must finish before this lock. Close/StopAll cannot interleave the
		// final validity check, Wwise submission and publication; no user callbacks run here.
		std::unique_lock l{ lock };
		if (!Ready(a_slot, a_channel, a_ticket, "cancelledBeforePostNs") || !Wwise::RoleEmitterCurrent(a_gameObject)) return false;
		const auto playing = a_post();
		if (!playing) {
			l.unlock();
			REX::WARN("[Audio] Audio submission failed '{}' — cue skipped", a_spec);
			return false;
		}
		if (a_channel) {
			if (a_ticket.voice) speakers.at(a_channel).pending = 0;
			auto& voice = channels.at(a_channel);
			StopChannelVoiceLocked(voice);
			voice.playingID = playing;
			voice.voiceHandle = a_ticket.voice;
			voice.gameObject = a_gameObject;
			voice.sequence = a_ticket.sequence;
			voice.latestAdmitted = std::max(voice.latestAdmitted, a_ticket.sequence);
		} else PublishVoice(a_slot, playing, a_ticket, a_gameObject);
#ifdef OSF_ANIMATION_SMOKE
		Testing::D3AudioProbe::Point(Testing::D3AudioProbe::Current(), "publishedNs");
#endif
		return true;
	}

	void SoundService::PublishVoice(
		std::uint64_t a_slot, std::uint32_t a_playingID, const PlayTicket& a_ticket, std::uint64_t a_gameObject)
	{
		if (a_slot == 0) {
			unslottedVoices.push_back({a_ticket.sequence, a_playingID, a_gameObject});
			if (unslottedVoices.size() > kMaxTrackedUnslottedVoices) {
				Wwise::StopVoice(unslottedVoices.front().playingID);
				unslottedVoices.pop_front();
			}
			return;
		}

		if (const auto it = slots.find(a_slot); it != slots.end()) {
			if (it->second.playingID != 0) {
				Wwise::StopVoice(it->second.playingID);
			}
		}
		slots[a_slot] = SlotVoice{ a_ticket.sequence, a_playingID, a_gameObject };
		slotOrder.push_back({ a_slot, a_ticket.sequence });
		if (slotOrder.size() > kMaxSlotOrderRecords) {
			std::erase_if(slotOrder, [&](const SlotOrderEntry& a_entry) {
				const auto it = slots.find(a_entry.slot);
				return it == slots.end() || it->second.sequence != a_entry.sequence;
			});
		}
		while (slots.size() > kMaxTrackedSlottedVoices && !slotOrder.empty()) {
			const auto oldest = slotOrder.front();
			slotOrder.pop_front();
			const auto it = slots.find(oldest.slot);
			if (it == slots.end() || it->second.sequence != oldest.sequence) {
				continue;
			}
			Wwise::StopVoice(it->second.playingID);
			slots.erase(it);
		}
	}

	void SoundService::Play(std::uint64_t a_slot, const std::string& a_dataRelPath, std::uint64_t a_gameObject)
	{
		(void)PlayImpl(a_slot, 0, a_dataRelPath, a_gameObject);
	}

	bool SoundService::PlayImpl(std::uint64_t a_slot, std::uint64_t a_channel, const std::string& a_dataRelPath,
		std::uint64_t a_gameObject, std::uint64_t a_detectedNs, FileLifetime a_lifetime)
	{
		OSF_PROFILE_SCOPE("Audio.PlayImpl");
		if (!a_detectedNs) a_detectedNs = Util::MonotonicNs();
		const auto eventID = Wwise::ParseEventSpec(a_dataRelPath);
		if (a_dataRelPath.starts_with("event:") && !eventID) return false;
		if (!eventID && !Wwise::IsWwiseExternalSource(a_dataRelPath)) {
			REX::WARN("[Audio] unsupported sound spec '{}' — cue skipped", a_dataRelPath);
			return false;
		}
		// Admission, queue replacement and latest-admitted publication are one operation.
		// Workers release the queue mutex before acquiring this service mutex.
		std::unique_lock admission{lock};
		if (a_channel && speakers.contains(a_channel)) return false;
		const PlayTicket ticket = BeginPlay(a_slot, a_channel, a_detectedNs);
		if (!ticket.sequence) return false;

		if (eventID) {
			admission.unlock();
			return Commit(a_slot, a_channel, ticket, a_dataRelPath, a_gameObject, [&] { return Wwise::PostEvent(*eventID, a_gameObject); });
		}

		return EnqueueMedia(a_slot, a_channel, a_dataRelPath, a_gameObject, a_detectedNs, a_lifetime, ticket);
	}

	// Caller holds the service lock through enqueue and publication of the coalescing sequence.
	bool SoundService::EnqueueMedia(std::uint64_t a_slot, std::uint64_t a_channel, const std::string& a_dataRelPath,
		std::uint64_t a_gameObject, [[maybe_unused]] std::uint64_t a_detectedNs, FileLifetime a_lifetime, PlayTicket ticket,
		VoiceBuffer::Ptr buffer)
	{
		const auto rel = buffer ? std::wstring{} : (std::filesystem::path("Data") / a_dataRelPath).make_preferred().wstring();
#ifdef OSF_ANIMATION_SMOKE
		const auto d3 = Testing::D3AudioProbe::CaptureAudio(a_dataRelPath, a_slot);
		if (a_channel) Testing::D3AudioProbe::Point(d3, "channel", a_channel);
		Testing::D3AudioProbe::Point(d3, "requestSequence", ticket.sequence);
		if (ticket.deadlineNs) Testing::D3AudioProbe::Point(d3, "deadlineNs", ticket.deadlineNs);
		if (a_detectedNs) Testing::D3AudioProbe::Point(d3, "detectedNs", a_detectedNs);
#endif
		if (ticket.deadlineNs && Util::MonotonicNs() >= ticket.deadlineNs) {
#ifdef OSF_ANIMATION_SMOKE
			Testing::D3AudioProbe::AudioContext context(d3);
			Testing::D3AudioProbe::Point(d3, "expiredNs");
#endif
			return false; // never admitted; does not supersede a pending replacement
		}
		const auto key = a_channel && channels.at(a_channel).latestPending ? a_channel : 0;
		const bool queued = AudioWorker::GetSingleton().Enqueue(
			{a_channel, key,
			[this, ticket, a_slot, a_channel, a_gameObject, a_lifetime, rel,
				path = a_dataRelPath.empty() ? std::string("voice buffer") : a_dataRelPath, input = std::move(buffer)
#ifdef OSF_ANIMATION_SMOKE
			, d3
#endif
			]() {
#ifdef OSF_ANIMATION_SMOKE
				Testing::D3AudioProbe::AudioContext context(d3);
				Testing::D3AudioProbe::Point(d3, "workerNs");
				Testing::D3AudioProbe::Checkpoint(d3, "worker");
#endif
				{
					std::lock_guard l{ lock };
					if (!Ready(a_slot, a_channel, ticket, "cancelledBeforePrepareNs")) return;
				}
				if (a_lifetime == FileLifetime::OneShot) {
					try {
						auto owned = OSF_PROFILE_CALL("Audio.Job.Prepare", input ?
							Wwise::PrepareVoiceBuffer(*input, ticket.gain) : Wwise::PrepareUncachedFile(rel, ticket.gain));
						if (!owned.data) {
							REX::WARN("[Audio] Temporary media preparation failed '{}'", path);
						} else {
							OSF_PROFILE_SCOPE("Audio.Job.Commit");
							if (Commit(a_slot, a_channel, ticket, path, a_gameObject,
								[&] { return OneShotMedia::Post(owned, a_channel, a_gameObject, ticket.voice); })) return;
						}
					} catch (...) {
						if (ticket.voice) FailPending(a_channel, ticket.voice);
						throw;
					}
					if (ticket.voice) FailPending(a_channel, ticket.voice);
					return;
				}
				const auto media = OSF_PROFILE_CALL("Audio.Job.Prepare", Wwise::PrepareExternalFile(rel));
				if (!media.data) {
					REX::WARN("[Audio] media preparation failed '{}' — cue skipped", path);
					return;
				}
				OSF_PROFILE_SCOPE("Audio.Job.Commit");
				(void)Commit(a_slot, a_channel, ticket, path, a_gameObject, [&] { return Wwise::PostPreparedFile(media, a_gameObject); });
			}
#ifdef OSF_ANIMATION_SMOKE
			, d3
#endif
			});
		if (queued && key) channels.at(key).latestAdmitted = ticket.sequence;
#ifdef OSF_ANIMATION_SMOKE
		if (queued) Testing::D3AudioProbe::Point(d3, "admittedNs");
#endif
		if (!queued) {
#ifdef OSF_ANIMATION_SMOKE
			Testing::D3AudioProbe::AudioContext context(d3);
			Testing::D3AudioProbe::Point(d3, "queueRejectedNs");
#endif
			REX::WARN("[Audio] background audio queue is full ({} jobs) — '{}' skipped",
				kMaxPendingAudioJobs, a_dataRelPath);
		}
		return queued;
	}

	void SoundService::StopAll()
	{
		std::lock_guard l{ lock };
		if (++teardownEpoch == 0) {
			teardownEpoch = 1;
		}
		for (auto& [id, voice] : channels) {
			(void)id;
			StopChannelVoiceLocked(voice);
		}
		for (const auto& [channel, speaker] : speakers) {
			(void)channel;
			OneShotMedia::Record({ speaker.pending, OneShotMedia::State::Cancelled });
		}
		speakers.clear();
		channels.clear();
		AudioWorker::GetSingleton().Revoke();
		bindings.clear();
		for (const auto& [key, voice] : slots) {
			(void)key;
			if (voice.playingID != 0) {
				Wwise::StopVoice(voice.playingID);
			}
		}
		slots.clear();
		slotOrder.clear();
		for (const auto& voice : unslottedVoices) {
			if (voice.playingID != 0) {
				Wwise::StopVoice(voice.playingID);
			}
		}
		unslottedVoices.clear();
		Wwise::ResetRoleEmitters();
	}
}
