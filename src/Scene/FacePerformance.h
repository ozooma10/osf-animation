#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RE
{
	class Actor;
}

namespace OSF::Scene
{
	struct SceneEvent;

	namespace FacePerformance
	{
		inline constexpr std::size_t kMaxFaceChannels = 4096;

		void Initialize(bool a_verifiedRuntime);
		bool IsAvailable() noexcept;
		void OnEvent(const SceneEvent& a_event);
		// SaveLoadEvent begin on the main thread, before a load can discard the current actors.
		void ReleaseBeforeLoad();
		void WorldReset();

		// Scoped programmatic channels for OSFEngineAPI.
		std::uint64_t CreateChannel(std::int32_t a_scene = 0, std::int32_t a_priority = 0);
		bool          SetChannelArchetype(std::uint64_t a_channel, RE::Actor* a_actor, std::string_view a_archetype);
		bool          ClearChannel(std::uint64_t a_channel, RE::Actor* a_actor = nullptr);
		bool          CloseChannel(std::uint64_t a_channel);

		namespace detail
		{
			inline constexpr std::string_view kCuePrefix = "osf.face.";
			inline constexpr std::string_view kArchetypePrefix = "AnimFaceArchetype";

			inline std::string_view NormalizeArchetype(std::string_view a_input) noexcept
			{
				if (a_input.starts_with(kCuePrefix)) {
					a_input.remove_prefix(kCuePrefix.size());
				}
				return a_input.starts_with(kArchetypePrefix) ? a_input : std::string_view{};
			}

			template <class Track, class Controller, class ReadActive>
			bool Owns(const Track& track, Controller* controller, ReadActive active)
			{
				return !track.yielded && controller && controller == track.controller &&
					active(controller) == track.applied;
			}

			template <class Tracks, class Restore>
			void ReleaseBeforeLoad(Tracks& tracks, std::mutex& mutex, Restore restore)
			{
				Tracks released;
				{
					std::lock_guard guard{ mutex };
					released.swap(tracks);
				}
				// Engine calls can re-enter listeners. Release each previous claim exactly once.
				for (const auto& [id, track] : released) restore(id, track);
			}

			// Engine-free ownership & priority arbitration store shared by authored cues and programmatic channels.
			// Priority order per actor: active authored (scene, node) cue > programmatic channel with highest (priority, id).
			template <class ActorId, class ActorPtr, class ControllerPtr, class Value>
			class ChannelStore
			{
			public:
				struct AuthoredClaim
				{
					std::int32_t scene{};
					std::string  node;
					Value        desired{};
				};

				struct ProgrammaticClaim
				{
					std::uint64_t channel{};
					std::int32_t  priority{};
					std::int32_t  scene{};
					Value         desired{};
				};

				struct ActorTrack
				{
					ActorPtr                       identity{};
					ControllerPtr                  controller{};
					Value                          previous{};
					Value                          applied{};
					std::int32_t                   lastScene{};
					bool                           yielded{};
					std::optional<AuthoredClaim>   authored;
					std::vector<ProgrammaticClaim> claims;
				};

				struct ChannelEntry
				{
					std::int32_t         scene{};
					std::int32_t         priority{};
					std::vector<ActorId> actors;
				};

				template <class SceneLiveCheck>
				std::uint64_t CreateChannel(std::int32_t a_scene, std::int32_t a_priority, SceneLiveCheck&& a_isSceneLive)
				{
					std::lock_guard guard{ _mutex };
					if (_channels.size() >= kMaxFaceChannels || _nextChannel == 0) {
						return 0;
					}
					if (a_scene != 0 && !a_isSceneLive(a_scene)) {
						return 0;
					}
					const auto id = _nextChannel++;
					_channels.emplace(id, ChannelEntry{ a_scene, a_priority, {} });
					return id;
				}

				std::uint64_t CreateChannel(std::int32_t a_scene, std::int32_t a_priority)
				{
					return CreateChannel(a_scene, a_priority, [](std::int32_t) { return true; });
				}

				template <class Backend>
				bool ApplyAuthored(std::int32_t a_scene, std::string_view a_node,
					ActorId a_actorId, ActorPtr a_actor, const Value& a_desired, Backend& a_backend,
					Value* a_outPrevious = nullptr)
				{
					std::lock_guard guard{ _mutex };
					auto*           controller = a_backend.controllerFor(a_actor);
					if (!controller) return false;

					auto it = _actors.find(a_actorId);
					bool fresh = false;
					if (it == _actors.end()) {
						Value previous{};
						if (!CaptureBaseline(a_actorId, a_actor, controller, previous, a_backend)) return false;
						it = _actors.emplace(a_actorId, ActorTrack{ a_actor, controller, previous, previous, a_scene, false, {}, {} }).first;
						fresh = true;
					}
					auto& track = it->second;
					if (track.authored && (track.authored->scene != a_scene || track.authored->node != a_node)) {
						return false;
					}
					if (track.identity != a_actor || !Owns(track, controller, a_backend.readActive)) {
						track.yielded = true;
						return false;
					}
					if (!a_backend.apply(a_actor, controller, a_desired)) {
						if (fresh) _actors.erase(it);
						return false;
					}
					track.authored = AuthoredClaim{ a_scene, std::string(a_node), a_desired };
					track.applied = a_desired;
					track.lastScene = a_scene;
					if (a_outPrevious) *a_outPrevious = track.previous;
					return true;
				}

				template <class Backend>
				bool SetChannelArchetype(std::uint64_t a_channel, ActorId a_actorId, ActorPtr a_actor,
					const Value& a_desired, Backend& a_backend)
				{
					if (a_desired.empty()) {
						return ClearChannel(a_channel, std::optional<ActorId>{ a_actorId }, a_backend);
					}
					std::lock_guard guard{ _mutex };
					const auto      chIt = _channels.find(a_channel);
					if (chIt == _channels.end()) return false;
					auto* controller = a_backend.controllerFor(a_actor);
					if (!controller) return false;

					auto it = _actors.find(a_actorId);
					bool fresh = false;
					if (it == _actors.end()) {
						Value previous{};
						if (!CaptureBaseline(a_actorId, a_actor, controller, previous, a_backend)) return false;
						it = _actors.emplace(a_actorId, ActorTrack{ a_actor, controller, previous, previous, chIt->second.scene, false, {}, {} }).first;
						fresh = true;
					}
					auto& track = it->second;
					if (track.identity != a_actor || !Owns(track, controller, a_backend.readActive)) {
						track.yielded = true;
						return false;
					}

					const auto prevClaims = track.claims;
					const auto existing = std::ranges::find(track.claims, a_channel, &ProgrammaticClaim::channel);
					if (existing != track.claims.end()) {
						existing->desired = a_desired;
					} else {
						track.claims.push_back({ a_channel, chIt->second.priority, chIt->second.scene, a_desired });
					}

					const auto winner = EffectiveWinner(track);
					if (winner && winner->desired != track.applied) {
						if (!a_backend.apply(a_actor, controller, winner->desired)) {
							track.claims = prevClaims;
							if (fresh) _actors.erase(it);
							return false;
						}
						track.applied = winner->desired;
						track.lastScene = winner->scene;
					} else if (winner && fresh) {
						track.lastScene = winner->scene;
					}
					if (!std::ranges::contains(chIt->second.actors, a_actorId)) {
						chIt->second.actors.push_back(a_actorId);
					}
					return true;
				}

				template <class Backend>
				bool ClearChannel(std::uint64_t a_channel, std::optional<ActorId> a_actorId, Backend& a_backend)
				{
					std::lock_guard guard{ _mutex };
					const auto      chIt = _channels.find(a_channel);
					if (chIt == _channels.end()) return false;
					std::vector<ActorId> affected;
					if (a_actorId) {
						if (std::erase(chIt->second.actors, *a_actorId) > 0) {
							affected.push_back(*a_actorId);
						}
					} else {
						affected.swap(chIt->second.actors);
					}
					for (const auto id : affected) {
						RemoveChannelClaimLocked(id, a_channel);
						ReconcileLocked(id, a_backend);
					}
					return true;
				}

				template <class Backend>
				bool CloseChannel(std::uint64_t a_channel, Backend& a_backend)
				{
					std::lock_guard guard{ _mutex };
					const auto      chIt = _channels.find(a_channel);
					if (chIt == _channels.end()) return false;
					auto affected = std::move(chIt->second.actors);
					_channels.erase(chIt);
					for (const auto id : affected) {
						RemoveChannelClaimLocked(id, a_channel);
						ReconcileLocked(id, a_backend);
					}
					return true;
				}

				template <class Backend>
				void OnNodeExit(std::int32_t a_scene, std::string_view a_node, Backend& a_backend)
				{
					std::lock_guard      guard{ _mutex };
					std::vector<ActorId> affected;
					for (auto& [id, track] : _actors) {
						if (track.authored && track.authored->scene == a_scene && track.authored->node == a_node) {
							track.authored.reset();
							affected.push_back(id);
						}
					}
					for (const auto id : affected) {
						ReconcileLocked(id, a_backend);
					}
				}

				template <class Backend>
				void OnSceneEnd(std::int32_t a_scene, Backend& a_backend)
				{
					std::lock_guard      guard{ _mutex };
					std::vector<ActorId> affected;
					const auto           noteAffected = [&](ActorId a_id) {
						if (!std::ranges::contains(affected, a_id)) affected.push_back(a_id);
					};
					for (auto it = _channels.begin(); it != _channels.end();) {
						if (it->second.scene == a_scene) {
							const auto chId = it->first;
							for (const auto id : it->second.actors) {
								RemoveChannelClaimLocked(id, chId);
								noteAffected(id);
							}
							it = _channels.erase(it);
						} else {
							++it;
						}
					}
					for (auto& [id, track] : _actors) {
						if (track.authored && track.authored->scene == a_scene) {
							track.authored.reset();
							noteAffected(id);
						}
					}
					for (const auto id : affected) {
						ReconcileLocked(id, a_backend);
					}
				}

				template <class Restore>
				void ReleaseBeforeLoad(Restore&& a_restore)
				{
					std::unordered_map<ActorId, ActorTrack> released;
					{
						std::lock_guard guard{ _mutex };
						released.swap(_actors);
						for (auto& [id, ch] : _channels) ch.actors.clear();
					}
					// Engine calls can re-enter listeners. Release each previous claim exactly once.
					for (const auto& [id, track] : released) a_restore(id, track);
				}

				void WorldReset()
				{
					std::lock_guard guard{ _mutex };
					_actors.clear();
					_channels.clear();
				}

				std::size_t TrackedActorCount() const
				{
					std::lock_guard guard{ _mutex };
					return _actors.size();
				}

				std::size_t LiveChannelCount() const
				{
					std::lock_guard guard{ _mutex };
					return _channels.size();
				}

			private:
				template <class Backend>
				static bool CaptureBaseline(ActorId a_id, ActorPtr a_actor, ControllerPtr& a_controller,
					Value& a_previous, Backend& a_backend)
				{
					a_previous = a_backend.readActive(a_controller);
					if (!a_previous.empty()) return true;
					a_backend.refreshBaseline(a_actor);
					a_controller = a_backend.controllerFor(a_actor);
					a_previous = a_controller ? a_backend.readActive(a_controller) : Value{};
					if (a_previous.empty()) {
						a_backend.onMissingBaseline(a_id);
						return false;
					}
					a_backend.onResolvedBaseline(a_id, a_previous);
					return true;
				}

				struct Winner
				{
					Value        desired{};
					std::int32_t scene{};
				};

				static std::optional<Winner> EffectiveWinner(const ActorTrack& a_track)
				{
					if (a_track.authored) return Winner{ a_track.authored->desired, a_track.authored->scene };
					if (a_track.claims.empty()) return std::nullopt;
					const ProgrammaticClaim* best = &a_track.claims.front();
					for (std::size_t i = 1; i < a_track.claims.size(); ++i) {
						const auto& c = a_track.claims[i];
						if (c.priority > best->priority ||
							(c.priority == best->priority && c.channel > best->channel)) {
							best = &c;
						}
					}
					return Winner{ best->desired, best->scene };
				}

				void RemoveChannelClaimLocked(ActorId a_actorId, std::uint64_t a_channel)
				{
					if (const auto it = _actors.find(a_actorId); it != _actors.end()) {
						std::erase_if(it->second.claims, [&](const ProgrammaticClaim& c) { return c.channel == a_channel; });
					}
				}

				template <class Backend>
				void ReconcileLocked(ActorId a_actorId, Backend& a_backend)
				{
					const auto it = _actors.find(a_actorId);
					if (it == _actors.end()) return;
					const auto winner = EffectiveWinner(it->second);
					if (!winner) {
						auto track = std::move(it->second);
						_actors.erase(it);
						a_backend.restore(a_actorId, track);
						return;
					}
					auto& track = it->second;
					if (track.yielded) return;
					if (winner->desired == track.applied) {
						track.lastScene = winner->scene;
						return;
					}
					auto  actor = a_backend.lookupActor(a_actorId);
					auto* controller = actor == track.identity ? a_backend.controllerFor(actor) : nullptr;
					if (!Owns(track, controller, a_backend.readActive)) {
						track.yielded = true;
						return;
					}
					if (a_backend.apply(actor, controller, winner->desired)) {
						track.applied = winner->desired;
						track.lastScene = winner->scene;
					}
				}

				mutable std::mutex                      _mutex;
				std::unordered_map<ActorId, ActorTrack> _actors;
				std::unordered_map<std::uint64_t, ChannelEntry> _channels;
				std::uint64_t                           _nextChannel{ 1 };
			};
		}
	}
}
