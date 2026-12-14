#include "Audio/OneShotMedia.h"
#include "Util/MonotonicClock.h"

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>

namespace OSF::Audio::OneShotMedia
{
	namespace
	{
		struct Slot
		{
			Wwise::OwnedMedia media;
			std::uint64_t channel{}, gameObject{}, warnAt{};
			std::uint32_t playing{};
			std::int32_t handle{};
			bool interrupted{};
		};

		struct Pool
		{
			std::array<Slot, kSlots> slots{};
			std::size_t count{}, bytes{};
			std::uintptr_t generation{};
			std::array<Result, 256> history{};
			std::size_t next{};
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
			std::uint64_t posted{}, reaped{};
#endif
		};

		// Process lifetime like SoundService. Neither a stop nor world teardown is a
		// release fence for Wwise's zero-copy external source.
		Pool& Get()
		{
			static auto* pool = new Pool;
			return *pool;
		}

		// Nonzero while Wwise can read the buffer. Each cookie encodes a unique
		// generation and slot, never a pointer into a potentially retired object.
		static_assert(std::atomic<std::uintptr_t>::is_always_lock_free);
		constinit std::array<std::atomic<std::uintptr_t>, kSlots> pending{};
		// Upper word tags the reuse generation. Lower word holds Wwise duration in ms.
		constinit std::array<std::atomic<std::uint64_t>, kSlots> durations{};

		bool RequestStop(Slot& slot, std::size_t i)
		{
			// EndOfEvent may already have won, even though Reap hasn't run yet.
			// The callback never touches the slot and may fire inside StopPlayingID.
			if (!slot.media.data || !slot.handle || slot.interrupted || !pending[i].load(std::memory_order_acquire))
				return false;
			slot.interrupted = Wwise::StopVoice(slot.playing);
			return slot.interrupted;
		}

		float Seconds(const Slot& slot, std::size_t i)
		{
			if (slot.media.seconds >= 0) return slot.media.seconds;
			const auto ms = std::bit_cast<float>(static_cast<std::uint32_t>(durations[i].load(std::memory_order_acquire)));
			return std::isfinite(ms) && ms > 0 ? ms / 1000.0f : -1.0f;
		}
	}

	bool Interrupt(std::int32_t handle)
	{
		if (handle <= 0) return false;
		auto& slots = Get().slots;
		for (std::size_t i = 0; i < kSlots; ++i)
			if (slots[i].handle == handle) return RequestStop(slots[i], i);
		return false;
	}

	void InterruptEmitter(std::uint64_t gameObject)
	{
		// UnregisterGameObj itself can end speech, including on eviction.
		auto& slots = Get().slots;
		for (std::size_t i = 0; i < kSlots; ++i)
			if (slots[i].gameObject == gameObject) RequestStop(slots[i], i);
	}

	void Record(Result result)
	{
		if (!result.handle) return;
		auto& pool = Get();
		pool.history[pool.next++ % pool.history.size()] = result;
	}

	Result Lookup(std::int32_t handle)
	{
		if (handle <= 0) return {};
		const auto& pool = Get();
		for (std::size_t i = 0; i < kSlots; ++i) {
			const auto& slot = pool.slots[i];
			if (slot.media.data && slot.handle == handle) return { handle, State::Playing, Seconds(slot, i) };
		}
		for (const auto& result : pool.history) if (result.handle == handle) return result;
		return {};
	}

	void Callback(std::uint32_t type, void* info) noexcept
	{
		// AkCallbackInfo starts with the cookie (same ABI as D3WwiseTrace).
		if ((type != 1 && type != 8) || !info) return;
		std::uintptr_t cookie{};
		std::memcpy(&cookie, info, sizeof(cookie));
		if (!cookie) return;
		const auto i = cookie % kSlots;
		if (type == 1) {
			pending[i].compare_exchange_strong(cookie, 0, std::memory_order_release, std::memory_order_relaxed);
		} else if (pending[i].load(std::memory_order_acquire) == cookie) {
			std::uint32_t bits{};
			std::memcpy(&bits, static_cast<const char*>(info) + 24, sizeof(bits));
			std::uint64_t tag = (cookie / kSlots) << 32;
			durations[i].compare_exchange_strong(tag, tag | bits, std::memory_order_release, std::memory_order_relaxed);
		}
	}

	std::uint32_t Post(Wwise::OwnedMedia& media, std::uint64_t channel, std::uint64_t gameObject, std::int32_t handle)
	{
		auto& pool = Get();
		if (!media.data || !media.size) return 0;
		if (pool.count == kSlots || media.size > kMaxBytes - pool.bytes) {
			REX::WARN("[Audio] Temporary audio limit reached ({} voices, {} bytes retained)", pool.count, pool.bytes);
			return 0;
		}
		for (std::size_t i = 0; i < kSlots; ++i) {
			auto& slot = pool.slots[i];
			if (slot.media.data) continue;
			// Arm before posting. Even a callback inside PostEvent must survive publication.
			if (pool.generation == UINTPTR_MAX / kSlots) return 0;
			const auto cookie = ++pool.generation * kSlots + i;
			durations[i].store(pool.generation << 32, std::memory_order_relaxed);
			pending[i].store(cookie, std::memory_order_release);
			const auto playing = Wwise::PostPreparedFile(media.View(), gameObject, reinterpret_cast<void*>(cookie));
			if (!playing) {
				pending[i].store(0, std::memory_order_relaxed);
				return 0;
			}
			slot.media = std::move(media);
			slot.playing = playing;
			slot.channel = channel;
			slot.gameObject = gameObject;
			slot.handle = handle;
			slot.interrupted = false;
			slot.warnAt = Util::MonotonicMs() + 300000;
			pool.bytes += slot.media.size;
			++pool.count;
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
			++pool.posted;
#endif
			return playing;
		}
		return 0;
	}

	void Reap(const std::function<void(std::uint64_t, std::uint32_t, std::int32_t)>& onEnd)
	{
		auto& pool = Get();
		if (!pool.count) return;
		const auto now = Util::MonotonicMs();
		for (std::size_t i = 0; i < kSlots; ++i) {
			auto& slot = pool.slots[i];
			if (!slot.media.data) continue;
			if (pending[i].load(std::memory_order_acquire)) {
				// Long/paused clips can legitimately outlive this diagnostic. Never free on time alone.
				if (slot.warnAt && now >= slot.warnAt) {
					slot.warnAt = 0;
					REX::WARN("[Audio] Holding {} temporary bytes for playing ID {} after five minutes without EndOfEvent",
						slot.media.size, slot.playing);
				}
				continue;
			}
			Record({ slot.handle, slot.interrupted ? State::Interrupted : State::Finished, Seconds(slot, i) });
			pool.bytes -= slot.media.size;
			--pool.count;
			slot.media.data.reset();
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
			++pool.reaped;
#endif
			onEnd(slot.channel, slot.playing, slot.handle);
		}
	}

#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
	Stats Inspect()
	{
		const auto& pool = Get();
		return { pool.count, pool.bytes, pool.posted, pool.reaped };
	}
#endif
}
