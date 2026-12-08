#pragma once

#include <mutex>

namespace OSF::Scene
{
	struct SceneEvent;

	namespace FacePerformance
	{
		void Initialize(bool a_verifiedRuntime);
		void OnEvent(const SceneEvent& a_event);
		// SaveLoadEvent begin on the main thread, before a load can discard the current actors.
		void ReleaseBeforeLoad();
		void WorldReset();

		namespace detail
		{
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
		}
	}
}
