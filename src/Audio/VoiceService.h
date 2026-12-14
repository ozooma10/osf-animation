#pragma once

// Shared actor-facing entry points for Papyrus and the engine services table.
namespace OSF::Audio::VoiceService
{
	std::int32_t Play(RE::Actor* actor, const char* file, float volume) noexcept;
	std::int32_t PlayMemory(RE::Actor* actor, const void* data, std::uint32_t bytes, float volume,
		std::uint32_t sampleRate, std::uint32_t channels) noexcept;
	std::int32_t PlayShared(RE::Actor* actor, const char* token, std::uint32_t bytes, float volume,
		std::uint32_t sampleRate, std::uint32_t channels) noexcept;
	std::int32_t GetState(std::int32_t handle) noexcept;
	float GetDuration(std::int32_t handle) noexcept;
	bool Stop(RE::Actor* actor) noexcept;
	bool StopByHandle(std::int32_t handle) noexcept;
}
