#pragma once

#include "Registry/ContentRegistry.h"

namespace OSF::Scene
{
	struct AdvanceTarget
	{
		enum Kind { None, NextSegment, DefaultEdge, Stop, Finish };
		Kind kind = None;
		const Registry::SceneEdge* edge = nullptr;  // borrowed from the input node
	};

	inline AdvanceTarget SelectAdvanceTarget(const Registry::NodeDef* node, std::int32_t stage,
		std::int32_t stageCount, bool singleStage)
	{
		if (stage < 0 || stage >= stageCount) return {};
		// Published 1.4 Advance follows only a default edge, regardless of the local timeline.
		if (!node || node->legacyScene.empty()) {
			if (singleStage) return { AdvanceTarget::Stop };
			if (stage < stageCount - 1) return { AdvanceTarget::NextSegment };
			if (!node || node->edges.empty()) return { AdvanceTarget::Finish };
		}
		for (const auto& edge : node->edges) {
			if (edge.when == Registry::EdgeWhen::kAdvance && edge.isDefault)
				return { AdvanceTarget::DefaultEdge, &edge };
		}
		return {};
	}
}
