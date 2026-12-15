#pragma once

#include "Animation/Scene.h"

#include <cstddef>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Detail
{
	using ContactLandmarks = std::unordered_map<std::string, Animation::ContactMarker>;

	ContactLandmarks ParseLandmarks(const nlohmann::json& a_value, const std::string& a_subject);

	Animation::ContactAlignmentSpec ParseContactAlignment(
		const nlohmann::json&   a_value,
		std::size_t             a_actorCount,
		const std::string&      a_subject,
		const ContactLandmarks& a_landmarks);

	Animation::HandContactSpec ParseHandContact(
		const nlohmann::json& a_value,
		std::size_t           a_actorCount,
		const std::string&    a_subject,
		bool               a_clearanceOnly = false);
}
