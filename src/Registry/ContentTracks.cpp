#include "Registry/ContentTracks.h"
#include "Registry/ContentParseHelpers.h"

#include "Util/JsonField.h"
#include "Util/StringUtil.h"

#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace OSF::Registry::Detail
{
	using json = nlohmann::json;
	using Util::ToLower;

	namespace
	{
		// Strict subset of action keys: timing, `type`, `prop` and `role` are never inheritable.
		constexpr std::array<const char*, 5> kPropTemplateKeys{
			"source", "attachmentNode", "position", "rotation", "scale"
		};

		EdgeWhen ParseWhen(const std::string& a_when, std::string& a_trigger)
		{
			if (a_when == "end") {
				return EdgeWhen::kEnd;
			}
			if (a_when == "loops") {
				return EdgeWhen::kLoops;
			}
			if (a_when == "timer") {
				return EdgeWhen::kTimer;
			}
			if (a_when == "advance") {
				return EdgeWhen::kAdvance;
			}
			if (a_when.rfind("trigger:", 0) == 0) {
				a_trigger = a_when.substr(8);
				return EdgeWhen::kTrigger;
			}
			throw std::runtime_error("unknown edge 'when' value '" + a_when + "' (cond:<expr> is deferred)");
		}

		std::optional<ActionKind> ParseBuiltinAction(std::string_view a_type)
		{
			static constexpr std::pair<std::string_view, ActionKind> kBuiltins[]{
				{ "osf.control.lock", ActionKind::kControlLock },
				{ "osf.control.release", ActionKind::kControlRelease },
				{ "osf.equipment.hide", ActionKind::kEquipmentHide },
				{ "osf.equipment.restore", ActionKind::kEquipmentRestore },
				{ "osf.equipment.equip", ActionKind::kEquipmentEquip },
				{ "osf.equipment.unequip", ActionKind::kEquipmentUnequip },
				{ "osf.weapon.sheathe", ActionKind::kWeaponSheathe },
				{ "osf.weapon.restore", ActionKind::kWeaponRestore },
				{ "osf.fade.out", ActionKind::kFadeOut },
				{ "osf.fade.in", ActionKind::kFadeIn },
				{ "osf.voice.play", ActionKind::kVoicePlay },
				{ "osf.prop.attach", ActionKind::kPropAttach },
				{ "osf.prop.destroy", ActionKind::kPropDestroy },
			};
			for (const auto& [name, kind] : kBuiltins) {
				if (name == a_type) {
					return kind;
				}
			}
			return std::nullopt;
		}

		SoundEmitter ParseSoundEmitter(
			const json&        a_entry,
			SoundEmitter       a_default,
			const std::string& a_nodeId,
			std::string_view   a_label)
		{
			const auto it = a_entry.find("emitter");
			if (it == a_entry.end()) {
				return a_default;
			}
			if (!it->is_string()) {
				throw std::runtime_error("node '" + a_nodeId + "': " + std::string(a_label) +
					" 'emitter' must be a string");
			}
			const auto value = ToLower(it->get<std::string>());
			if (value == "listener") {
				return SoundEmitter::kListener;
			}
			if (value == "role") {
				return SoundEmitter::kRole;
			}
			throw std::runtime_error("node '" + a_nodeId + "': " + std::string(a_label) +
				" has unknown 'emitter' value '" + value + "' (expected 'listener' or 'role')");
		}

		// `at` (anchor or fraction in [0,1)) XOR `atFrame`; an `atFrame` entry is kFraction carrying `frame`.
		// Without a_atRequired a missing position defaults to enter.
		template <class Entry>
		void ParseTrackTiming(
			const json&        a_entry,
			Entry&             a_out,
			const std::string& a_nodeId,
			const std::string& a_subject,
			bool               a_atRequired)
		{
			using Pos = decltype(a_out.pos);
			const auto atIt = a_entry.find("at");
			const auto frameIt = a_entry.find("atFrame");
			if (atIt != a_entry.end() && frameIt != a_entry.end()) {
				throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " sets both 'at' and 'atFrame' (pick one)");
			}
			if (a_atRequired && atIt == a_entry.end() && frameIt == a_entry.end()) {
				throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " is missing 'at'");
			}
			const auto repeat = ToLower(a_entry.value("repeat", "none"));
			if (repeat != "none" && repeat != "loop") {
				throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " has unknown repeat '" + repeat + "'");
			}
			a_out.everyLoop = (repeat == "loop");
			if (frameIt != a_entry.end()) {
				// Absolute position; a frame past the clip end can't be checked here and just never fires.
				if (!frameIt->is_number()) {
					throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " 'atFrame' must be a whole frame number");
				}
				const double frame = frameIt->get<double>();
				if (!std::isfinite(frame) || frame < 0.0 || frame != std::floor(frame)) {
					throw std::runtime_error("node '" + a_nodeId + "': " + a_subject +
						" 'atFrame' must be a whole frame number >= 0 (frame 0 is the clip start)");
				}
				a_out.pos = Pos::kFraction;
				a_out.frame = static_cast<float>(frame);
				return;
			}
			if (atIt == a_entry.end() || atIt->is_string()) {
				const std::string at = (atIt != a_entry.end()) ? ToLower(atIt->get<std::string>()) : "enter";
				if (at == "enter") {
					a_out.pos = Pos::kEnter;
				} else if (at == "exit") {
					a_out.pos = Pos::kExit;
				} else if (at == "end") {
					a_out.pos = Pos::kEnd;
				} else {
					throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " has unknown anchor 'at':'" + at + "'");
				}
				if (a_out.everyLoop) {
					throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " named anchor cannot use repeat:loop");
				}
			} else if (atIt->is_number()) {
				a_out.pos = Pos::kFraction;
				a_out.fraction = atIt->get<float>();
				if (a_out.fraction < 0.0f || a_out.fraction >= 1.0f) {
					throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " numeric 'at' must be in [0,1) (use 'end' for 1.0)");
				}
			} else {
				throw std::runtime_error("node '" + a_nodeId + "': " + a_subject + " 'at' must be a number or enter/exit/end (use 'atFrame' for a frame index)");
			}
		}

		std::optional<std::size_t> ReadTrackStage(const json& a_entry, const NodeDef& a_node, TrackPos a_pos)
		{
			const auto it = a_entry.find("stage");
			if (it == a_entry.end()) return std::nullopt;
			if (a_pos == TrackPos::kEnter || a_pos == TrackPos::kExit) {
				throw std::runtime_error("node '" + a_node.id + "': 'stage' applies only to timed marks");
			}
			if (!it->is_number_integer() || it->get<std::uint64_t>() >= a_node.stages.size()) {
				throw std::runtime_error("node '" + a_node.id + "': 'stage' must index a stage in this node (zero based)");
			}
			return it->get<std::size_t>();
		}

		Props::Source ParsePropSource(const json& a_source, const std::string& a_subject)
		{
			if (!a_source.is_object()) {
				throw std::runtime_error(a_subject + " field 'source' must be an object");
			}
			const bool hasForm = a_source.contains("form");
			const bool hasEquipped = a_source.contains("equippedArmor");
			if (hasForm == hasEquipped) {
				throw std::runtime_error(a_subject +
					" source must contain exactly one of 'form' or 'equippedArmor'");
			}

			Props::Source result;
			if (hasForm) {
				const auto& form = a_source.at("form");
				if (!form.is_string() || form.get<std::string>().empty()) {
					throw std::runtime_error(a_subject + " source.form must be a non-empty form ref");
				}
				result.kind = Props::SourceKind::kForm;
				result.form = form.get<std::string>();
				return result;
			}

			const auto& equipped = a_source.at("equippedArmor");
			if (!equipped.is_object() || !equipped.contains("keyword")) {
				throw std::runtime_error(a_subject + " source.equippedArmor requires 'keyword'");
			}
			const Util::JsonView armor{ equipped, a_subject, Util::JsonJoin::kSpace };
			result.keywords = armor.StringOrList("keyword",
				{ .field = "source.equippedArmor.keyword", .expected = "a string or array" },
				{ .field = "equippedArmor.keyword entries" }, /*nonEmptyItems*/ true);
			if (result.keywords.empty()) {
				throw std::runtime_error(a_subject + " source.equippedArmor.keyword cannot be empty");
			}
			result.kind = Props::SourceKind::kEquippedArmor;
			return result;
		}

		// Separate so a partial `props` template can validate `scale` without an attachment node.
		float ParsePropScale(const json& a_owner, const std::string& a_subject)
		{
			const float scale = a_owner.value("scale", 1.0f);
			if (!std::isfinite(scale) || scale <= 0.0f || scale > 10.0f) {
				throw std::runtime_error(a_subject + " scale must be finite and in (0,10]");
			}
			return scale;
		}

		Props::Attachment ParsePropAttachment(const json& a_owner, const std::string& a_subject)
		{
			Props::Attachment result;
			if (a_owner.contains("node")) {
				throw std::runtime_error(a_subject + " retired key 'node'; use 'attachmentNode'");
			}
			const auto node = a_owner.find("attachmentNode");
			if (node == a_owner.end() || !node->is_string() || node->get<std::string>().empty()) {
				throw std::runtime_error(a_subject + " requires a non-empty 'attachmentNode'");
			}
			result.targetNode = node->get<std::string>();
			result.position = ParseVector3(a_owner, "position", a_subject);
			result.rotation = ParseVector3(a_owner, "rotation", a_subject);
			result.scale = ParsePropScale(a_owner, a_subject);
			return result;
		}

		std::string DescribePropRegistry(const PropRegistry& a_props)
		{
			if (a_props.empty()) {
				return "this file's top-level 'props' registry is empty";
			}
			constexpr std::size_t kMaxListed = 8;
			std::string listed = "defined: ";
			std::size_t shown = 0;
			for (const auto& [id, templ] : a_props) {
				if (shown == kMaxListed) {
					listed += ", ...";
					break;
				}
				if (shown++ != 0) {
					listed += ", ";
				}
				listed += "'" + id + "'";
			}
			return listed;
		}

		// Template = `use`, else the action's `prop` id. Returns a_action when no template applies, else
		// a_merged_out. Shallow key-level merge (action wins); `source` is never deep-merged since it is
		// exactly-one-of `form`/`equippedArmor`. No validation here.
		const json& ResolvePropAttach(
			const json&         a_action,
			const PropRegistry& a_props,
			const std::string&  a_prop,
			const std::string&  a_subject,
			json&               a_mergedOut)
		{
			const auto useIt = a_action.find("use");
			const bool hasUse = useIt != a_action.end();
			// Stricter than a node's `use`: a silently dropped template reference must not happen.
			if (hasUse && (!useIt->is_string() || useIt->get_ref<const std::string&>().empty())) {
				throw std::runtime_error(a_subject +
					" 'use' must be a non-empty string naming a top-level 'props' definition");
			}
			const std::string& templateId = hasUse ? useIt->get_ref<const std::string&>() : a_prop;

			const auto templ = a_props.find(templateId);  // case-sensitive
			if (templ == a_props.end()) {
				if (hasUse) {
					throw std::runtime_error(a_subject + " prop template '" + templateId +
						"' is not defined in this file's top-level 'props' registry (" +
						DescribePropRegistry(a_props) + ")");
				}
				// Bare `prop` with no template: fully inline attach.
				return a_action;
			}

			a_mergedOut = a_action;
			for (const char* const key : kPropTemplateKeys) {
				if (a_mergedOut.contains(key)) {
					continue;
				}
				if (const auto it = templ->second.find(key); it != templ->second.end()) {
					a_mergedOut[key] = *it;
				}
			}
			return a_mergedOut;
		}

		// Sound ladder { role?, spec, repeat?, at }: each hit appends its tag(s) to the base spec.
		//   grouped: "at": { "low": [0.1, 0.3], "loud": [0.8] }
		//   array:   0.5 | [0.5, "loud", ...] | { at, tags?, spec?, role?, repeat? } (spec replaces base)
		void ExpandSoundLadder(const json& a_lane, NodeDef& a_nodeOut)
		{
			const std::string  baseSpec = a_lane.value("spec", a_lane.value("sound", a_lane.value("pool", std::string{})));
			const std::string  laneRole = a_lane.value("role", std::string{});
			const std::string  laneRepeat = ToLower(a_lane.value("repeat", "none"));
			const SoundEmitter laneEmitter = ParseSoundEmitter(a_lane, SoundEmitter::kListener,
				a_nodeOut.id, "sound ladder");

			// With `atFrame`, every bare position is a clip frame; per-hit objects pick their own key.
			const bool        laneFrames = a_lane.contains("atFrame");
			const char* const laneKey = laneFrames ? "atFrame" : "at";

			const auto emit = [&](const std::string& a_spec, const json& a_at, const std::string& a_repeat,
				const std::string& a_role, SoundEmitter a_emitter, const char* a_key, const json& a_stageSource) {
				if (a_spec.empty()) {
					throw std::runtime_error("node '" + a_nodeOut.id + "': a sound mark has no spec (set the lane 'spec' or a per-mark 'spec')");
				}
				SoundEntry se;
				se.spec = a_spec;
				se.role = a_role;
				se.emitter = a_emitter;
				json timing = json::object();
				timing[a_key] = a_at;
				timing["repeat"] = a_repeat;
				ParseTrackTiming(timing, se, a_nodeOut.id, "sound '" + se.spec + "'", /*a_atRequired*/ true);
				se.stage = ReadTrackStage(a_stageSource, a_nodeOut, se.pos);
				a_nodeOut.sounds.push_back(std::move(se));
			};

			if (laneFrames && a_lane.contains("at")) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': a sound ladder sets both 'at' and 'atFrame' (pick one)");
			}
			const auto positionsIt = a_lane.find(laneKey);
			if (positionsIt == a_lane.end()) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': a sound ladder needs 'at' (an array or tag-keyed object of positions)");
			}
			const json& positions = *positionsIt;

			if (positions.is_object()) {
				if (positions.empty()) {
					throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder '" + laneKey + "' object is empty");
				}
				for (auto it = positions.begin(); it != positions.end(); ++it) {
					if (!it.value().is_array()) {
						throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder '" + laneKey + "' group '" + it.key() + "' must be an array of positions");
					}
					std::string spec = baseSpec;
					if (!it.key().empty()) {
						spec += "," + it.key();
					}
					for (const auto& at : it.value()) {
						emit(spec, at, laneRepeat, laneRole, laneEmitter, laneKey, a_lane);
					}
				}
				return;
			}
			if (!positions.is_array() || positions.empty()) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder '" + laneKey + "' must be a non-empty array or an object keyed by tag");
			}
			for (const auto& m : positions) {
				if (m.is_number() || m.is_string()) {
					emit(baseSpec, m, laneRepeat, laneRole, laneEmitter, laneKey, a_lane);
				} else if (m.is_array()) {
					if (m.empty()) {
						throw std::runtime_error("node '" + a_nodeOut.id + "': an empty sound ladder position");
					}
					std::string spec = baseSpec;
					for (std::size_t i = 1; i < m.size(); ++i) {
						if (!m[i].is_string()) {
							throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder tags must be strings");
						}
						spec += "," + m[i].get<std::string>();
					}
					emit(spec, m[0], laneRepeat, laneRole, laneEmitter, laneKey, a_lane);
				} else if (m.is_object()) {
					std::string spec = baseSpec;
					if (auto it = m.find("spec"); it != m.end()) {
						if (!it->is_string()) {
							throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder 'spec' must be a string");
						}
						spec = it->get<std::string>();
					}
					if (auto it = m.find("tags"); it != m.end()) {
						if (it->is_string()) {
							spec += "," + it->get<std::string>();
						} else if (it->is_array()) {
							for (const auto& tag : *it) {
								if (!tag.is_string()) {
									throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder 'tags' entries must be strings");
								}
								spec += "," + tag.get<std::string>();
							}
						} else {
							throw std::runtime_error("node '" + a_nodeOut.id + "': sound ladder 'tags' must be a string or an array of strings");
						}
					}
					// emit() rebuilds a single-key timing object, so ParseTrackTiming can't catch both keys here.
					if (m.contains("at") && m.contains("atFrame")) {
						throw std::runtime_error("node '" + a_nodeOut.id +
							"': a sound ladder hit sets both 'at' and 'atFrame' (pick one)");
					}
					const char* const hitKey = m.contains("atFrame") ? "atFrame" : m.contains("at") ? "at" : laneKey;
					const json        at = m.contains(hitKey) ? m.at(hitKey) : json();
					emit(spec, at, ToLower(m.value("repeat", laneRepeat)), m.value("role", laneRole),
						ParseSoundEmitter(m, laneEmitter, a_nodeOut.id, "sound ladder mark"), hitKey,
						m.contains("stage") ? m : a_lane);
				} else {
					throw std::runtime_error("node '" + a_nodeOut.id + "': a sound ladder hit must be a number, [at, tags...] array, or { at, ... } object");
				}
			}
		}

		std::string JoinCueName(const std::string& a_base, const std::string& a_suffix)
		{
			if (a_base.empty()) return a_suffix;
			if (a_suffix.empty()) return a_base;
			const char tail = a_base.back();
			if (tail == '.' || tail == ':' || tail == '_' || tail == '/') {
				return a_base + a_suffix;
			}
			return a_base + "." + a_suffix;
		}

		std::optional<bool> ParseCueDelivery(const json& a_obj, const std::string& a_nodeId)
		{
			const auto it = a_obj.find("delivery");
			if (it == a_obj.end()) return std::nullopt;
			if (!it->is_string() || (*it != "both" && *it != "native")) {
				throw std::runtime_error("node '" + a_nodeId + "': cue 'delivery' must be 'both' or 'native'");
			}
			return *it == "native";
		}

		std::string ParseCueRole(const json& a_obj, const std::string& a_fallback, const std::string& a_nodeId, const std::string& a_label)
		{
			const auto it = a_obj.find("role");
			if (it == a_obj.end()) return a_fallback;
			if (!it->is_string()) {
				throw std::runtime_error("node '" + a_nodeId + "': cue '" + a_label + "' role must be a string");
			}
			return it->get<std::string>();
		}

		// Cue ladder { id? | request?, role?, delivery?, repeat?, stage?, at | atFrame }:
		//   grouped: "at": { "light": [0.1, 0.3], "heavy": [0.8] }
		//   array:   0.5 | [0.5, "heavy", ...] | { at|atFrame, id?|request?, suffix?, role?, delivery?, repeat?, stage? }
		void ExpandCueLadder(const json& a_lane, NodeDef& a_node)
		{
			bool        laneIsRequest = false;
			std::string baseName;
			const auto  reqIt = a_lane.find("request");
			const auto  idIt = a_lane.find("id");
			if (reqIt != a_lane.end()) {
				if (idIt != a_lane.end() || !reqIt->is_string() || reqIt->get_ref<const std::string&>().empty()) {
					throw std::runtime_error("node '" + a_node.id + "': a performance cue ladder needs a nonempty 'request' in place of 'id'");
				}
				laneIsRequest = true;
				baseName = reqIt->get_ref<const std::string&>();
			} else if (idIt != a_lane.end()) {
				if (!idIt->is_string()) {
					throw std::runtime_error("node '" + a_node.id + "': cue ladder 'id' must be a string");
				}
				baseName = idIt->get_ref<const std::string&>();
			}

			const std::string         laneRole = ParseCueRole(a_lane, {}, a_node.id, baseName.empty() ? "ladder" : baseName);
			const std::optional<bool> laneDelivery = ParseCueDelivery(a_lane, a_node.id);
			const std::string         laneRepeat = ToLower(a_lane.value("repeat", "none"));

			const bool        laneFrames = a_lane.contains("atFrame");
			const char* const laneKey = laneFrames ? "atFrame" : "at";
			if (laneFrames && a_lane.contains("at")) {
				throw std::runtime_error("node '" + a_node.id + "': a cue ladder sets both 'at' and 'atFrame' (pick one)");
			}
			const auto positionsIt = a_lane.find(laneKey);
			if (positionsIt == a_lane.end()) {
				throw std::runtime_error("node '" + a_node.id + "': a cue ladder needs 'at' or 'atFrame' (an array or keyed object of positions)");
			}
			const json& positions = *positionsIt;

			const auto emit = [&](const std::string& a_name, bool a_isRequest, const json& a_at, const std::string& a_repeat,
				const std::string& a_role, std::optional<bool> a_delivery, const char* a_key, const json& a_stageSource) {
				if (a_name.empty()) {
					throw std::runtime_error("node '" + a_node.id + "': a cue ladder mark has no 'id' or 'request'");
				}
				CueEntry ce;
				ce.id = a_isRequest ? ("osf.performance." + a_name) : a_name;
				ce.nativeOnly = a_delivery.value_or(a_isRequest);
				ce.role = a_role;
				if (a_isRequest && ce.role.empty()) {
					throw std::runtime_error("node '" + a_node.id + "': performance cue '" + ce.id + "' requires a bound role");
				}
				json timing = json::object();
				timing[a_key] = a_at;
				timing["repeat"] = a_repeat;
				ParseTrackTiming(timing, ce, a_node.id, "cue '" + ce.id + "'", /*a_atRequired*/ true);
				ce.stage = ReadTrackStage(a_stageSource, a_node, ce.pos);
				a_node.cues.push_back(std::move(ce));
			};

			if (positions.is_object()) {
				if (positions.empty()) {
					throw std::runtime_error("node '" + a_node.id + "': cue ladder '" + laneKey + "' object is empty");
				}
				for (auto it = positions.begin(); it != positions.end(); ++it) {
					if (!it.value().is_array()) {
						throw std::runtime_error("node '" + a_node.id + "': cue ladder '" + laneKey + "' group '" + it.key() + "' must be an array of positions");
					}
					const std::string name = JoinCueName(baseName, it.key());
					for (const auto& at : it.value()) {
						emit(name, laneIsRequest, at, laneRepeat, laneRole, laneDelivery, laneKey, a_lane);
					}
				}
				return;
			}
			if (!positions.is_array() || positions.empty()) {
				throw std::runtime_error("node '" + a_node.id + "': cue ladder '" + laneKey + "' must be a non-empty array or an object keyed by cue name/suffix");
			}
			for (const auto& m : positions) {
				if (m.is_number() || m.is_string()) {
					emit(baseName, laneIsRequest, m, laneRepeat, laneRole, laneDelivery, laneKey, a_lane);
				} else if (m.is_array()) {
					if (m.empty()) {
						throw std::runtime_error("node '" + a_node.id + "': an empty cue ladder position");
					}
					std::string name = baseName;
					for (std::size_t i = 1; i < m.size(); ++i) {
						if (!m[i].is_string()) {
							throw std::runtime_error("node '" + a_node.id + "': cue ladder suffixes must be strings");
						}
						name = JoinCueName(name, m[i].get_ref<const std::string&>());
					}
					emit(name, laneIsRequest, m[0], laneRepeat, laneRole, laneDelivery, laneKey, a_lane);
				} else if (m.is_object()) {
					std::string name = baseName;
					bool        isRequest = laneIsRequest;
					const auto  mReq = m.find("request");
					const auto  mId = m.find("id");
					if (mReq != m.end()) {
						if (mId != m.end() || !mReq->is_string() || mReq->get_ref<const std::string&>().empty()) {
							throw std::runtime_error("node '" + a_node.id + "': cue ladder hit 'request' must be a non-empty string without 'id'");
						}
						isRequest = true;
						name = mReq->get_ref<const std::string&>();
					} else if (mId != m.end()) {
						if (!mId->is_string()) {
							throw std::runtime_error("node '" + a_node.id + "': cue ladder hit 'id' must be a string");
						}
						isRequest = false;
						name = mId->get_ref<const std::string&>();
					}
					if (const auto suf = m.find("suffix"); suf != m.end()) {
						if (suf->is_string()) {
							name = JoinCueName(name, suf->get_ref<const std::string&>());
						} else if (suf->is_array()) {
							for (const auto& part : *suf) {
								if (!part.is_string()) {
									throw std::runtime_error("node '" + a_node.id + "': cue ladder 'suffix' entries must be strings");
								}
								name = JoinCueName(name, part.get_ref<const std::string&>());
							}
						} else {
							throw std::runtime_error("node '" + a_node.id + "': cue ladder 'suffix' must be a string or array of strings");
						}
					}
					if (m.contains("at") && m.contains("atFrame")) {
						throw std::runtime_error("node '" + a_node.id + "': a cue ladder hit sets both 'at' and 'atFrame' (pick one)");
					}
					const char* const         hitKey = m.contains("atFrame") ? "atFrame" : m.contains("at") ? "at" : laneKey;
					const json                at = m.contains(hitKey) ? m.at(hitKey) : json();
					const auto                hitDelivery = ParseCueDelivery(m, a_node.id);
					const std::optional<bool> delivery = hitDelivery.has_value() ? hitDelivery : (isRequest == laneIsRequest ? laneDelivery : std::nullopt);
					const std::string         role = ParseCueRole(m, laneRole, a_node.id, name.empty() ? "ladder" : name);
					emit(name, isRequest, at, ToLower(m.value("repeat", laneRepeat)), role, delivery, hitKey,
						m.contains("stage") ? m : a_lane);
				} else {
					throw std::runtime_error("node '" + a_node.id + "': a cue ladder hit must be a number, [at, suffix...] array, or { at, ... } object");
				}
			}
		}
	}

	void ValidatePropTemplate(const json& a_templ, const std::string& a_subject)
	{
		Util::JsonView{ a_templ, a_subject, Util::JsonJoin::kSpace }.RejectUnknownKeys(
			kPropTemplateKeys, "has unknown key",
			" (a prop template holds only 'source', 'attachmentNode', 'position', 'rotation', 'scale')");
		if (const auto it = a_templ.find("source"); it != a_templ.end()) {
			(void)ParsePropSource(*it, a_subject);
		}
		const auto node = a_templ.find("attachmentNode");
		if (node != a_templ.end() && (!node->is_string() || node->get_ref<const std::string&>().empty())) {
			throw std::runtime_error(a_subject + " attachment node must be a non-empty string");
		}
		(void)ParseVector3(a_templ, "position", a_subject);
		(void)ParseVector3(a_templ, "rotation", a_subject);
		(void)ParsePropScale(a_templ, a_subject);
	}

	SceneEdge ParseEdge(const json& a_edge, const std::string& a_nodeId)
	{
		SceneEdge e;
		e.to = a_edge.value("to", std::string{});
		if (e.to.empty()) {
			throw std::runtime_error("node '" + a_nodeId + "': an edge is missing 'to'");
		}
		e.when = ParseWhen(ToLower(a_edge.value("when", "advance")), e.trigger);
		e.id = a_edge.value("id", std::string{});
		e.label = a_edge.value("label", std::string{});
		e.labelKey = a_edge.value("labelKey", std::string{});
		e.isDefault = a_edge.value("default", false);
		Util::JsonView{ a_edge, "node '" + a_nodeId + "' edge" }.Read("covered", e.covered);
		e.priority = a_edge.value("priority", 0);
		// Advance edges feed GetSceneEdge* menus.
		if (e.when == EdgeWhen::kAdvance && (e.id.empty() || e.label.empty())) {
			throw std::runtime_error("node '" + a_nodeId + "': a branchable (advance) edge requires 'id' and 'label'");
		}
		return e;
	}

	void ParseCueTrack(const json& a_entries, NodeDef& a_node)
	{
		if (a_entries.is_object()) {
			ExpandCueLadder(a_entries, a_node);
			return;
		}
		if (!a_entries.is_array()) {
			throw std::runtime_error("node '" + a_node.id + "': 'cue' track must be an array of entries or a ladder object");
		}
		for (const auto& c : a_entries) {
			if (c.is_object()) {
				auto it = c.find("at");
				if (it == c.end()) {
					it = c.find("atFrame");
				}
				if (it != c.end() && (it->is_array() || it->is_object())) {
					ExpandCueLadder(c, a_node);
					continue;
				}
			}
			CueEntry ce;
			const auto request = c.find("request");
			if (request != c.end()) {
				if (c.contains("id") || !request->is_string() || request->get_ref<const std::string&>().empty()) {
					throw std::runtime_error("node '" + a_node.id + "': a performance cue needs a nonempty 'request' in place of 'id'");
				}
				ce.id = "osf.performance." + request->get_ref<const std::string&>();
				ce.nativeOnly = true;
			} else {
				ce.id = c.value("id", std::string{});
				if (ce.id.empty()) {
					throw std::runtime_error("node '" + a_node.id + "': a cue track entry is missing 'id' or 'request'");
				}
			}
			if (const auto delivery = c.find("delivery"); delivery != c.end()) {
				if (!delivery->is_string() || (*delivery != "both" && *delivery != "native")) {
					throw std::runtime_error("node '" + a_node.id + "': cue 'delivery' must be 'both' or 'native'");
				}
				ce.nativeOnly = *delivery == "native";
			}
			if (const auto role = c.find("role"); role != c.end()) {
				if (!role->is_string()) {
					throw std::runtime_error("node '" + a_node.id + "': cue '" + ce.id + "' role must be a string");
				}
				ce.role = role->get<std::string>();
			}
			if (request != c.end() && ce.role.empty()) {
				throw std::runtime_error("node '" + a_node.id + "': performance cue '" + ce.id + "' requires a bound role");
			}
			ParseTrackTiming(c, ce, a_node.id, "cue '" + ce.id + "'", /*a_atRequired*/ true);
			ce.stage = ReadTrackStage(c, a_node, ce.pos);
			a_node.cues.push_back(std::move(ce));
		}
	}

	void ParseActionTrack(const json& a_entries, NodeDef& a_nodeOut, const PropRegistry& a_props)
	{
		if (!a_entries.is_array()) {
			throw std::runtime_error("node '" + a_nodeOut.id + "': 'action' track must be an array");
		}
		for (const auto& a : a_entries) {
			ActionEntry ae;
			ae.type = a.value("type", std::string{});
			if (ae.type.empty()) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': an action track entry is missing 'type'");
			}
			ae.role = a.value("role", std::string{});
			ae.hold = a.value("hold", false);
			ae.duration = a.value("duration", 0.0f);
			ae.set = a.value("set", std::string{});
			ae.item = a.value("item", std::string{});
			ae.prop = a.value("prop", std::string{});
			const auto typeLower = ToLower(ae.type);
			if (typeLower.rfind("osf.", 0) == 0) {
				const auto kind = ParseBuiltinAction(typeLower);
				if (!kind) {
					throw std::runtime_error("node '" + a_nodeOut.id + "': unknown built-in action '" + ae.type + "'");
				}
				ae.kind = *kind;
				// `role` is optional (empty = first participant); named roles are checked in ValidateRoleRefs.
				if (ae.kind == ActionKind::kVoicePlay) {
					ae.emitter = ParseSoundEmitter(a, SoundEmitter::kListener, a_nodeOut.id,
						"action '" + ae.type + "'");
					if (ae.set.empty()) {
						throw std::runtime_error("node '" + a_nodeOut.id + "': action 'osf.voice.play' requires 'set'");
					}
				}
				if (ae.kind == ActionKind::kEquipmentEquip && ae.item.empty()) {
					throw std::runtime_error("node '" + a_nodeOut.id + "': action 'osf.equipment.equip' requires 'item'");
				}
				if ((ae.kind == ActionKind::kPropAttach ||
				     ae.kind == ActionKind::kPropDestroy) && ae.prop.empty()) {
					throw std::runtime_error("node '" + a_nodeOut.id + "': action '" +
						ae.type + "' requires a non-empty 'prop'");
				}
				if (ae.kind == ActionKind::kPropAttach) {
					const std::string subject = "node '" + a_nodeOut.id + "': action 'osf.prop.attach'";
					json merged;
					const json& attach = ResolvePropAttach(a, a_props, ae.prop, subject, merged);
					const auto source = attach.find("source");
					if (source == attach.end()) {
						// Merged result = a template matched but is partial; don't report "no matching entry".
						if (&attach != &a) {
							const std::string templateId = a.contains("use") ? a["use"].get<std::string>() : ae.prop;
							throw std::runtime_error(subject + " prop template '" + templateId +
								"' supplies no 'source' and the action authors none");
						}
						// With a registry, the likeliest cause is a typo'd `prop` id.
						if (a_props.empty()) {
							throw std::runtime_error(subject + " requires 'source'");
						}
						throw std::runtime_error(subject + " prop '" + ae.prop +
							"' has no inline 'source' and no matching entry in this file's top-level "
							"'props' registry (" + DescribePropRegistry(a_props) + ")");
					}
					ae.propSource = ParsePropSource(*source, subject);
					ae.propAttachment = ParsePropAttachment(attach, subject);
				} else if (a.contains("use")) {
					// Rejected elsewhere so a mistyped `type` doesn't silently drop it.
					throw std::runtime_error("node '" + a_nodeOut.id + "': action '" + ae.type +
						"': 'use' is only meaningful on 'osf.prop.attach'");
				}
			} else if (a.value("required", false)) {
				// `required` is reserved; custom actions are best-effort.
				throw std::runtime_error("node '" + a_nodeOut.id + "': custom action '" + ae.type + "' cannot be 'required'");
			}
			ParseTrackTiming(a, ae, a_nodeOut.id, "action '" + ae.type + "'", /*a_atRequired*/ false);
			a_nodeOut.actions.push_back(std::move(ae));
		}
	}

	void ParseSoundTrack(const json& a_entries, NodeDef& a_nodeOut)
	{
		if (a_entries.is_object()) {
			ExpandSoundLadder(a_entries, a_nodeOut);
			return;
		}
		if (!a_entries.is_array()) {
			throw std::runtime_error("node '" + a_nodeOut.id + "': 'sound' track must be an array of entries or a { spec, at } ladder object");
		}
		for (const auto& s : a_entries) {
			// An array/object `at` makes the element a ladder; a scalar `at` is a flat entry.
			if (s.is_object()) {
				auto it = s.find("at");
				if (it == s.end()) {
					it = s.find("atFrame");
				}
				if (it != s.end() && (it->is_array() || it->is_object())) {
					ExpandSoundLadder(s, a_nodeOut);
					continue;
				}
			}
			SoundEntry se;
			// `sound`/`pool` are aliases of `spec`.
			se.spec = s.value("spec", s.value("sound", s.value("pool", std::string{})));
			if (se.spec.empty()) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': a sound track entry is missing 'spec'/'sound'/'pool'");
			}
			se.role = s.value("role", std::string{});
			se.emitter = ParseSoundEmitter(s, SoundEmitter::kListener, a_nodeOut.id,
				"sound '" + se.spec + "'");
			ParseTrackTiming(s, se, a_nodeOut.id, "sound '" + se.spec + "'", /*a_atRequired*/ false);
			se.stage = ReadTrackStage(s, a_nodeOut, se.pos);
			a_nodeOut.sounds.push_back(std::move(se));
		}
	}

	void ParseCameraTrack(const json& a_entries, NodeDef& a_nodeOut)
	{
		if (!a_entries.is_array()) {
			throw std::runtime_error("node '" + a_nodeOut.id + "': 'camera' track must be an array");
		}
		for (const auto& c : a_entries) {
			CameraEntry ce;
			const std::string stateName = c.value("state", std::string{});
			if (stateName.empty()) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': a camera track entry is missing 'state'");
			}
			const auto state = ParseCameraState(stateName);
			if (!state || *state == CameraState::kNone) {
				throw std::runtime_error("node '" + a_nodeOut.id + "': unknown camera state '" + stateName +
					"' (supported: 'thirdperson_hold', 'freefly', 'vanity_orbit', 'scene_orbit')");
			}
			ce.state = *state;
			ParseTrackTiming(c, ce, a_nodeOut.id, "camera '" + stateName + "'", /*a_atRequired*/ false);
			ce.distance = c.value("distance", 0.0f);
			if (ce.distance != 0.0f && ce.state != CameraState::kThirdPersonHold) {
				REX::DEBUG("[Registry] node '{}': camera 'distance' is only honored for 'thirdperson_hold' — state '{}' ignores it",
					a_nodeOut.id, stateName);
			}
			a_nodeOut.cameras.push_back(std::move(ce));
		}
	}
}
