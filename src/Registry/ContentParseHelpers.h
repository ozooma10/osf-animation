#pragma once

#include "Animation/Scene.h"
#include "Util/Math.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Detail
{
	// Authored heading is degrees; runtime uses radians.
	inline Animation::ParticipantPlacement ParseOffsetField(const nlohmann::json& a_json)
	{
		Animation::ParticipantPlacement p{};
		p.x = a_json.value("x", 0.0f);
		p.y = a_json.value("y", 0.0f);
		p.z = a_json.value("z", 0.0f);
		p.heading = static_cast<float>(a_json.value("heading", 0.0) * Util::kDegToRad);
		return p;
	}

	inline std::array<float, 3> ReadVector3(
		const nlohmann::json& a_value, const char* a_field, const std::string& a_subject)
	{
		std::array<float, 3> result{};
		if (!a_value.is_array() || a_value.size() != result.size()) {
			throw std::runtime_error(a_subject + " field '" +
				a_field + "' must be an array of exactly three finite numbers");
		}
		for (std::size_t i = 0; i < result.size(); ++i) {
			if (!a_value[i].is_number()) {
				throw std::runtime_error(a_subject + " field '" +
					a_field + "' must be an array of exactly three finite numbers");
			}
			result[i] = a_value[i].get<float>();
			if (!std::isfinite(result[i])) {
				throw std::runtime_error(a_subject + " field '" +
					a_field + "' must contain only finite numbers");
			}
		}
		return result;
	}

	inline std::array<float, 3> ParseVector3(
		const nlohmann::json& a_owner, const char* a_field, const std::string& a_subject)
	{
		const auto it = a_owner.find(a_field);
		return it == a_owner.end() ? std::array<float, 3>{} : ReadVector3(*it, a_field, a_subject);
	}
}
