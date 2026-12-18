#pragma once

#include "Animation/Scene.h"
#include "Util/Math.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Detail
{
	// Authored heading is degrees; runtime uses radians.
	inline Animation::ParticipantPlacement ParseOffsetField(
		const nlohmann::json& a_json, std::string_view a_subject = "offset")
	{
		Animation::ParticipantPlacement p{};
		const auto readFinite = [&](const nlohmann::json& a_val, std::string_view a_key) -> double {
			if (!a_val.is_number()) {
				throw std::runtime_error(std::string(a_subject) + " field '" + std::string(a_key) + "' must be a finite number");
			}
			const double raw = a_val.get<double>();
			if (!std::isfinite(raw) || !std::isfinite(static_cast<float>(raw))) {
				throw std::runtime_error(std::string(a_subject) + " field '" + std::string(a_key) + "' must be a finite number");
			}
			return raw;
		};
		for (const auto& [key, val] : a_json.items()) {
			if (key == "x") {
				p.x = static_cast<float>(readFinite(val, key));
			} else if (key == "y") {
				p.y = static_cast<float>(readFinite(val, key));
			} else if (key == "z") {
				p.z = static_cast<float>(readFinite(val, key));
			} else if (key == "heading") {
				const double deg = readFinite(val, key);
				const float  rad = static_cast<float>(deg * Util::kDegToRad);
				if (!std::isfinite(rad)) {
					throw std::runtime_error(std::string(a_subject) + " field 'heading' must be a finite number");
				}
				p.heading = rad;
			} else {
				throw std::runtime_error(std::string(a_subject) + " has unknown field '" + key + "' (expected x, y, z, heading)");
			}
		}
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
