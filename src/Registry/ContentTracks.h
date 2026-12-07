#pragma once

#include "Registry/ContentRegistry.h"

#include <map>
#include <string>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Detail
{
	// A file's top-level `props`, kept as raw JSON: templates may be partial, so only the merged
	// action is validatable. File-local only.
	using PropRegistry = std::map<std::string, nlohmann::json>;

	void ValidatePropTemplate(const nlohmann::json& a_templ, const std::string& a_subject);

	SceneEdge ParseEdge(const nlohmann::json& a_edge, const std::string& a_nodeId);
	void      ParseCueTrack(const nlohmann::json& a_entries, NodeDef& a_node);
	void      ParseActionTrack(const nlohmann::json& a_entries, NodeDef& a_node, const PropRegistry& a_props);
	void      ParseSoundTrack(const nlohmann::json& a_entries, NodeDef& a_node);
	void      ParseCameraTrack(const nlohmann::json& a_entries, NodeDef& a_node);
}
