#include "Audio/OneShotMedia.h"
#include "Util/MonotonicClock.h"

#include <array>
#include <atomic>
#include <cstring>

namespace OSF::Audio::OneShotMedia
{
	namespace
	{
		struct Slot
		{
			Wwise::OwnedMedia media;
			std::uint64_t channel{}, warnAt{};
			std::uint32_t playing{};
		};

		struct Pool
		{
			std::array<Slot, kSlots> slots{};
			std::size_t count{}, bytes{};
			std::uintptr_t generation{};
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
	}

	void EndOfEvent(std::uint32_t type, void* info) noexcept
	{
		// AkCallbackInfo starts with the cookie (same ABI as D3WwiseTrace).
		if (type != 1 || !info) return;
		std::uintptr_t cookie{};
		std::memcpy(&cookie, info, sizeof(cookie));
		if (!cookie) return;
		auto& signal = pending[cookie % kSlots];
		signal.compare_exchange_strong(cookie, 0, std::memory_order_release, std::memory_order_relaxed);
	}

	std::uint32_t Post(Wwise::OwnedMedia& media, std::uint64_t channel, std::uint64_t gameObject)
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
			pending[i].store(cookie, std::memory_order_relaxed);
			const auto playing = Wwise::PostPreparedFile(media.View(), gameObject, reinterpret_cast<void*>(cookie));
			if (!playing) {
				pending[i].store(0, std::memory_order_relaxed);
				return 0;
			}
			slot.media = std::move(media);
			slot.playing = playing;
			slot.channel = channel;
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

	void Reap(const std::function<void(std::uint64_t, std::uint32_t)>& onEnd)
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
			pool.bytes -= slot.media.size;
			--pool.count;
			slot.media.data.reset();
#if defined(OSF_AUDIO_TEST) || defined(OSF_ANIMATION_SMOKE)
			++pool.reaped;
#endif
			onEnd(slot.channel, slot.playing);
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
