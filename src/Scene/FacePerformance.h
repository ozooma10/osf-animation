#pragma once

namespace OSF::Scene
{
	struct SceneEvent;

	namespace FacePerformance
	{
		void Initialize(bool a_verifiedRuntime);
		void OnEvent(const SceneEvent& a_event);
		void WorldReset();
	}
}
