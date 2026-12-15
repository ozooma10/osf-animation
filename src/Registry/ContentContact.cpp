#include "Registry/ContentContact.h"
#include "Registry/ContentParseHelpers.h"

#include "Util/JsonField.h"
#include "Util/Math.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace OSF::Registry::Detail
{
	using json = nlohmann::json;
	using Util::ToLower;

	namespace
	{
		std::string ContactBoneName(const json& a_name, const std::string& a_subject)
		{
			if (a_name.is_string()) {
				const auto& text = a_name.get_ref<const std::string&>();
				if (text.find_first_not_of(' ') != std::string::npos &&
					std::ranges::none_of(text, [](unsigned char c) { return c < 32 || c == 127; })) {
					return text;
				}
			}
			throw std::runtime_error(a_subject + " bone names must be nonempty strings without control characters");
		}

		bool ValidLandmarkId(std::string_view a_id)
		{
			return !a_id.empty() && a_id.size() <= 127 && std::ranges::all_of(a_id, [](char c) {
				return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
			});
		}

		Animation::ContactMarker ParseContactMarker(
			const json&             a_value,
			std::size_t             a_actorCount,
			const std::string&      a_subject,
			const ContactLandmarks& a_landmarks,
			bool                    a_fromClips)
		{
			if (!a_value.is_object()) {
				throw std::runtime_error(a_subject + " must be a marker object");
			}
			const Util::JsonView view{ a_value, a_subject };
			constexpr const char* keys[]{ "role", "bone", "offset", "midpointBones" };
			constexpr const char* namedKeys[]{ "role", "landmark" };
			if (a_fromClips) {
				view.RejectUnknownKeys(namedKeys);
			} else {
				view.RejectUnknownKeys(keys);
			}
			const auto* role = view.Find("role");
			if (!role || !role->is_number_integer() || *role < 0 || *role >= a_actorCount) {
				throw std::runtime_error(a_subject + " role must be a zero-based index into this stage's cast");
			}
			if (a_fromClips) {
				const auto* id = view.Find("landmark");
				if (!id || !id->is_string()) {
					throw std::runtime_error(a_subject + " requires a named source landmark");
				}
				const auto it = a_landmarks.find(id->get_ref<const std::string&>());
				if (it == a_landmarks.end()) {
					throw std::runtime_error(a_subject + " references an undefined contact landmark");
				}
				auto marker = it->second;
				marker.role = role->get<std::size_t>();
				return marker;
			}
			if (!a_value.contains("bone") || !a_value.contains("offset")) {
				throw std::runtime_error(a_subject + " requires 'bone' and 'offset'");
			}
			Animation::ContactMarker marker;
			marker.role = role->get<std::size_t>();
			marker.bone = ContactBoneName(a_value.at("bone"), a_subject);
			const auto offset = ParseVector3(a_value, "offset", a_subject);
			marker.offset = { offset[0], offset[1], offset[2] };
			if (const auto* pair = view.Find("midpointBones")) {
				if (!pair->is_array() || pair->size() != 2) {
					throw std::runtime_error(a_subject + " midpointBones requires two bone names");
				}
				marker.midpointBones = { ContactBoneName((*pair)[0], a_subject), ContactBoneName((*pair)[1], a_subject) };
				if (ToLower(marker.midpointBones[0]) == ToLower(marker.midpointBones[1])) {
					throw std::runtime_error(a_subject + " midpointBones must name two distinct bones");
				}
			}
			return marker;
		}
	}

	ContactLandmarks ParseLandmarks(const json& a_value, const std::string& a_subject)
	{
		if (!a_value.is_object() || a_value.empty() || a_value.size() > 128) {
			throw std::runtime_error(a_subject + " contactLandmarks must define 1 to 128 named source points");
		}
		ContactLandmarks result;
		for (const auto& [id, point] : a_value.items()) {
			if (!ValidLandmarkId(id) || !point.is_object() || !point.contains("bone") || !point.contains("offset")) {
				throw std::runtime_error(a_subject + " invalid source landmark '" + id + "'");
			}
			constexpr const char* keys[]{ "bone", "offset" };
			Util::JsonView{ point, a_subject }.RejectUnknownKeys(keys);
			Animation::ContactMarker marker;
			marker.bone = ContactBoneName(point.at("bone"), a_subject);
			const auto offset = ParseVector3(point, "offset", a_subject);
			marker.offset = { offset[0], offset[1], offset[2] };
			marker.landmark = id;
			result.emplace(id, std::move(marker));
		}
		return result;
	}

	Animation::ContactAlignmentSpec ParseContactAlignment(
		const json&             a_value,
		std::size_t             a_actorCount,
		const std::string&      a_subject,
		const ContactLandmarks& a_landmarks)
	{
		if (!a_value.is_object()) {
			throw std::runtime_error(a_subject + " must be an object");
		}
		const Util::JsonView view{ a_value, a_subject };
		constexpr const char* keys[]{
			"reference", "moving", "window", "targetOffset", "maxDistance",
			"targetSamples", "plantedFeet", "target", "movingAxisBase", "movingSupportBones"
		};
		view.RejectUnknownKeys(keys);
		const bool fromClips = a_value.contains("target");
		if (fromClips && (a_value.at("target") != "clips" || a_value.contains("targetOffset") || a_value.contains("targetSamples"))) {
			throw std::runtime_error(a_subject + " target must be 'clips' and excludes targetOffset and targetSamples");
		}
		if (!fromClips && !a_value.contains("targetOffset")) {
			throw std::runtime_error(a_subject + " requires targetOffset or target");
		}
		for (const auto* key : { "reference", "moving", "window", "maxDistance" }) {
			if (!a_value.contains(key)) {
				throw std::runtime_error(a_subject + " requires '" + key + "'");
			}
		}
		Animation::ContactAlignmentSpec spec;
		spec.reference = ParseContactMarker(a_value.at("reference"), a_actorCount, a_subject + " reference", a_landmarks, fromClips);
		spec.moving = ParseContactMarker(a_value.at("moving"), a_actorCount, a_subject + " moving", a_landmarks, fromClips);
		if (const auto* base = view.Find("movingAxisBase")) {
			if (!fromClips || !base->is_string() || *base == spec.moving.landmark) {
				throw std::runtime_error(a_subject + " movingAxisBase requires a distinct named landmark with target 'clips'");
			}
			const auto it = a_landmarks.find(base->get_ref<const std::string&>());
			if (it == a_landmarks.end()) {
				throw std::runtime_error(a_subject + " references an undefined movingAxisBase");
			}
			spec.movingAxisBase = it->second;
			spec.movingAxisBase->role = spec.moving.role;
		}
		if (const auto* supports = view.Find("movingSupportBones")) {
			if (!spec.movingAxisBase || !supports->is_array() || supports->empty() || supports->size() > 8) {
				throw std::runtime_error(a_subject + " movingSupportBones requires a segment and one to eight distinct bones");
			}
			std::unordered_set<std::string> seen;
			for (const auto& entry : *supports) {
				auto bone = ContactBoneName(entry, a_subject);
				if (!seen.insert(ToLower(bone)).second) {
					throw std::runtime_error(a_subject + " duplicate moving support bone");
				}
				spec.movingSupportBones.push_back(std::move(bone));
			}
		}
		if (spec.reference.role == spec.moving.role) {
			throw std::runtime_error(a_subject + " requires two different roles");
		}
		const auto& window = a_value.at("window");
		if (!window.is_array() || window.size() != 2 || !window[0].is_number() || !window[1].is_number()) {
			throw std::runtime_error(a_subject + " window requires two numbers");
		}
		spec.start = window[0].get<float>();
		spec.end = window[1].get<float>();
		if (!(0.0f <= spec.start && spec.start < spec.end && spec.end <= 1.0f)) {
			throw std::runtime_error(a_subject + " window must satisfy 0 <= start < end <= 1");
		}
		if (!fromClips) {
			const auto target = ParseVector3(a_value, "targetOffset", a_subject);
			spec.targetOffset = { target[0], target[1], target[2] };
		}
		if (const auto* samples = view.Find("targetSamples")) {
			if (!samples->is_array() || samples->size() < 2 || samples->size() > 65) {
				throw std::runtime_error(a_subject + " targetSamples requires between 2 and 65 anchor-space vectors");
			}
			spec.targetSamples.reserve(samples->size());
			for (const auto& sample : *samples) {
				const auto point = ReadVector3(sample, "targetSamples", a_subject);
				spec.targetSamples.emplace_back(point[0], point[1], point[2]);
			}
		}
		if (const auto* feet = view.Find("plantedFeet")) {
			if (!feet->is_array() || feet->empty() || feet->size() > 2) {
				throw std::runtime_error(a_subject + " plantedFeet requires one or two leg chains");
			}
			std::unordered_set<std::string> bones;
			constexpr const char* chainKeys[]{ "thigh", "calf", "foot" };
			for (const auto& foot : *feet) {
				const auto chainSubject = a_subject + " plantedFeet[" + std::to_string(spec.plantedFeet.size()) + "]";
				if (!foot.is_object()) {
					throw std::runtime_error(chainSubject + " must be a leg-chain object");
				}
				const Util::JsonView chain{ foot, chainSubject };
				chain.RejectUnknownKeys(chainKeys);
				const auto readBone = [&](const char* key) {
					const auto* name = chain.Find(key);
					if (!name) {
						throw std::runtime_error(chainSubject + " requires '" + key + "'");
					}
					auto bone = ContactBoneName(*name, chainSubject);
					if (!bones.insert(ToLower(bone)).second) {
						throw std::runtime_error(chainSubject + " reuses a planted joint: " + bone);
					}
					return bone;
				};
				spec.plantedFeet.push_back({ readBone("thigh"), readBone("calf"), readBone("foot") });
			}
		}
		const auto& limit = a_value.at("maxDistance");
		if (!limit.is_number() || !std::isfinite(limit.get<float>()) || limit.get<float>() < 0.0f) {
			throw std::runtime_error(a_subject + " maxDistance must be a finite nonnegative number");
		}
		spec.maxDistance = limit.get<float>();
		return spec;
	}

	Animation::HandContactSpec ParseHandContact(
		const json&        a_value,
		std::size_t        a_actorCount,
		const std::string& a_subject,
		bool               a_clearanceOnly)
	{
		if (!a_value.is_object()) {
			throw std::runtime_error(a_subject + " requires an object");
		}
		constexpr const char* keys[]{
			"handRole", "surfaceRole", "chain", "surfaceBone", "palm", "palmNormal",
			"center", "normal", "patchRadius", "fallbackDepth", "clearance",
			"maxDistance", "window", "handProbes", "digits"
		};
		Util::JsonView{ a_value, a_subject }.RejectUnknownKeys(keys);
		Animation::HandContactSpec spec;
		auto role = [&](const char* key) -> std::size_t {
			const auto& n = a_value.at(key);
			if (!n.is_number_integer() || n < 0 || n >= a_actorCount) {
				throw std::runtime_error(a_subject + " invalid " + key);
			}
			return n.get<std::size_t>();
		};
		spec.handRole = role("handRole");
		spec.surfaceRole = role("surfaceRole");
		if (spec.handRole == spec.surfaceRole) {
			throw std::runtime_error(a_subject + " needs distinct participants");
		}
		const auto& chain = a_value.at("chain");
		if (!chain.is_array() || chain.size() != 3) {
			throw std::runtime_error(a_subject + " needs three arm joints");
		}
		std::unordered_set<std::string> seen;
		for (std::size_t i = 0; i < 3; ++i) {
			spec.chain[i] = ContactBoneName(chain[i], a_subject);
			if (!seen.insert(ToLower(spec.chain[i])).second) {
				throw std::runtime_error(a_subject + " repeated arm joint");
			}
		}
		spec.surfaceBone = ContactBoneName(a_value.at("surfaceBone"), a_subject);
		auto vector = [&](const char* key, bool unit = false) {
			const auto  p = ReadVector3(a_value.at(key), key, a_subject);
			const float length = std::hypot(p[0], p[1], p[2]);
			if (!std::isfinite(length) || (unit && length < 1e-5f)) {
				throw std::runtime_error(a_subject + " invalid " + key);
			}
			const float k = unit ? 1.0f / length : 1.0f;
			return RE::NiPoint3{ p[0] * k, p[1] * k, p[2] * k };
		};
		spec.palm = vector("palm");
		spec.clearanceOnly = a_clearanceOnly;
		if (a_clearanceOnly) {
			if (!a_value.contains("handProbes") || a_value.contains("digits") || a_value.contains("palmNormal"))
				throw std::runtime_error(a_subject + " needs handProbes and preserves authored wrist and finger rotations");
		} else {
			spec.palmNormal = vector("palmNormal", true);
		}
		auto probes = [&](const json& points, const char* key, std::size_t limit, std::vector<RE::NiPoint3>& out) {
			if (!points.is_array() || points.empty() || points.size() > limit) {
				throw std::runtime_error(a_subject + " expects 1 to " + std::to_string(limit) + " " + key);
			}
			for (const auto& point : points) {
				const auto  p = ReadVector3(point, key, a_subject);
				const float dist = std::hypot(p[0], p[1], p[2]);
				if (!std::isfinite(dist) || dist > 2.0f) {
					throw std::runtime_error(a_subject + " invalid hand probe");
				}
				out.emplace_back(p[0], p[1], p[2]);
			}
		};
		if (auto it = a_value.find("handProbes"); it != a_value.end()) {
			probes(*it, "handProbes", 64, spec.handProbes);
		}
		if (auto it = a_value.find("digits"); it != a_value.end()) {
			if (!it->is_array() || it->empty() || it->size() > Animation::kMaxHandDigits) {
				throw std::runtime_error(a_subject + " expects 1 to " + std::to_string(Animation::kMaxHandDigits) + " digits");
			}
			for (const auto& entry : *it) {
				if (!entry.is_object()) {
					throw std::runtime_error(a_subject + " digit requires an object");
				}
				constexpr const char* digitKeys[]{ "chain", "curl", "probes" };
				Util::JsonView{ entry, a_subject + " digit" }.RejectUnknownKeys(digitKeys);
				const auto& joints = entry.at("chain");
				const auto& curl = entry.at("curl");
				if (!joints.is_array() || joints.size() != 3 || !curl.is_array() || curl.size() != 3) {
					throw std::runtime_error(a_subject + " digit needs three joints and three curl angles");
				}
				auto& digit = spec.digits.emplace_back();
				float total = 0.0f;
				for (std::size_t i = 0; i < 3; ++i) {
					digit.chain[i] = ContactBoneName(joints[i], a_subject);
					if (!seen.insert(ToLower(digit.chain[i])).second) {
						throw std::runtime_error(a_subject + " repeated digit joint");
					}
					// Degrees of flexion at full closure, from knuckle to tip.
					if (!curl[i].is_number() || !(curl[i].get<float>() >= 0.0f && curl[i].get<float>() <= 120.0f)) {
						throw std::runtime_error(a_subject + " invalid digit curl");
					}
					total += digit.curl[i] = curl[i].get<float>() * Util::kDegToRadF;
				}
				if (total <= 0.0f) {
					throw std::runtime_error(a_subject + " digit cannot close");
				}
				probes(entry.at("probes"), "digit probes", Animation::kMaxDigitProbes, digit.probes);
			}
		}
		spec.center = vector("center");
		spec.normal = vector("normal", true);
		auto distance = [&](const char* key) {
			const auto& v = a_value.at(key);
			if (!v.is_number() || !std::isfinite(v.get<float>()) || v < 0 || v > 2) {
				throw std::runtime_error(a_subject + " invalid " + key);
			}
			return v.get<float>();
		};
		spec.patchRadius = distance("patchRadius");
		spec.fallbackDepth = distance("fallbackDepth");
		spec.clearance = distance("clearance");
		spec.maxDistance = distance("maxDistance");
		if (spec.patchRadius <= 0.0f || spec.maxDistance <= 0.0f) {
			throw std::runtime_error(a_subject + " empty contact extent");
		}
		if (a_value.contains("window")) {
			const auto& w = a_value.at("window");
			if (!w.is_array() || w.size() != 2 || !w[0].is_number() || !w[1].is_number() || !(0 <= w[0] && w[0] < w[1] && w[1] <= 1)) {
				throw std::runtime_error(a_subject + " invalid window");
			}
			spec.start = w[0].get<float>();
			spec.end = w[1].get<float>();
		}
		return spec;
	}
}
