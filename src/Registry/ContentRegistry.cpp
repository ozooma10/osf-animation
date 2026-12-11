#include "Registry/ContentRegistry.h"
#include "Profiling/Profile.h"
#include "Registry/ContentContact.h"
#include "Registry/ContentParseHelpers.h"
#include "Registry/ContentRegistryClips.h"
#include "Registry/ContentRoles.h"
#include "Registry/ContentTracks.h"
#include "Registry/LegacyContent14.h"

#include "Input/InputTypes.h"
#include "Util/ClipPath.h"
#include "Util/FormRef.h"
#include "Util/JsonField.h"
#include "Util/RegistryFiles.h"
#include "Util/Species.h"
#include "Util/StringUtil.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace OSF::Registry
{
	using OSF::Util::ToLower;

	namespace
	{
		using json = nlohmann::json;
		using ContentRegistryClips::ClipInstalledCache;
		using ContentRegistryClips::ClipLibraryRegistration;
		using ContentRegistryClips::PendingImportProblem;
		using ContentRegistryClips::ProblemSink;
		using ContentRegistryClips::AccumulateFileStats;
		using ContentRegistryClips::AddRegisteredClipEntries;
		using ContentRegistryClips::ClipSpecInstalled;
		using ContentRegistryClips::SweepClipAvailability;
		using Detail::ContactLandmarks;
		using Detail::PendingRole;
		using Detail::PropRegistry;
		using Detail::RoleNameKind;
		using Detail::RoleRegistry;
		using Detail::RoleTemplate;

		constexpr std::size_t kMaxNodesPerFile = 4096;
		constexpr std::size_t kMaxRolesPerFile = 512;
		constexpr std::size_t kMaxPropsPerFile = 512;
		constexpr std::size_t kMaxClipLibraryEntriesPerFile = 65536;
		constexpr std::size_t kMaxStagesPerNode = 16384;
		constexpr std::size_t kMaxClipsPerNode = 65536;
		constexpr std::size_t kMaxNodesTotal = 131072;
		constexpr std::size_t kMaxStagesTotal = 262144;
		constexpr std::size_t kMaxClipsTotal = 1048576;
		constexpr std::size_t kMaxClipLibraryEntriesTotal = 262144;

		struct NodeLoadBudget
		{
			std::size_t nodes = 0;
			std::size_t stages = 0;
			std::size_t clips = 0;
			std::size_t clipLibraryEntries = 0;
		};

		std::string NormalizeClipRoot(std::string_view a_root, const std::string& a_subject)
		{
			std::string root = ToLower(std::string(a_root));
			if (root.empty()) {
				return {};
			}
			if (root == "naf") {
				return root;
			}
			// Otherwise a Data-relative prefix for relative clip files.
			std::replace(root.begin(), root.end(), '\\', '/');
			while (!root.empty() && root.back() == '/') {
				root.pop_back();
			}
			if (root.find(':') != std::string::npos) {
				throw std::runtime_error(a_subject + ": clipRoot '" + std::string(a_root) + "' may not contain ':' (use 'NAF' or a Data-relative folder)");
			}
			return root;
		}

		void ApplyClipRoot(StageClip& a_clip, std::string_view a_clipRoot)
		{
			if (a_clipRoot.empty() || a_clip.file.empty()) {
				return;
			}
			const auto lower = ToLower(a_clip.file);
			if (lower.starts_with("naf:") || lower.starts_with("naf/") || lower.starts_with("naf\\") ||
				std::filesystem::path{ a_clip.file }.is_absolute()) {
				return;
			}
			if (a_clipRoot == "naf") {
				a_clip.file = "naf:" + a_clip.file;
			} else {
				a_clip.file = std::string(a_clipRoot) + "/" + a_clip.file;
			}
		}

		StageClip ParseStageClip(const json& a_clip, std::string_view a_clipRoot, const std::string& a_subject)
		{
			StageClip clip;
			if (a_clip.is_string()) {
				auto [file, animId] = Util::SplitRuntimeClipSpec(a_clip.get<std::string>());
				clip.file = std::move(file);
				clip.animId = std::move(animId);
			} else if (a_clip.is_object()) {
				const auto fit = a_clip.find("file");
				if (fit == a_clip.end() || !fit->is_string()) {
					throw std::runtime_error(a_subject + ": clip 'file' must be a string");
				}
				auto [file, animId] = Util::SplitRuntimeClipSpec(fit->get<std::string>());
				clip.file = std::move(file);
				clip.animId = std::move(animId);
				if (auto ait = a_clip.find("anim"); ait != a_clip.end()) {
					if (!ait->is_string()) {
						throw std::runtime_error(a_subject + ": clip 'anim' must be a string");
					}
					clip.animId = ait->get<std::string>();
				}
				if (auto oit = a_clip.find("offset"); oit != a_clip.end()) {
					if (!oit->is_object()) {
						throw std::runtime_error(a_subject + ": clip 'offset' must be an { x, y, z, heading } object");
					}
					clip.offset = Detail::ParseOffsetField(*oit);
				}
				if (auto mit = a_clip.find("mask"); mit != a_clip.end()) {
					if (!mit->is_string()) {
						throw std::runtime_error(a_subject + ": clip 'mask' must be a string");
					}
					const auto* mask = Animation::BoneMask::Find(mit->get<std::string>());
					if (!mask) {
						throw std::runtime_error(a_subject + ": clip has unknown 'mask' value '" +
							mit->get<std::string>() + "' (known: " + Animation::BoneMask::KnownList() + ")");
					}
					clip.mask = mask->id;
				}
				if (auto pit = a_clip.find("preserveBones"); pit != a_clip.end()) {
					clip.preserveBones = Detail::ParsePreserveBones(*pit, a_subject + ": clip");
				}
				// Pre-measured duration spares the duration scan an archive walk.
				if (auto sit = a_clip.find("sec"); sit != a_clip.end()) {
					if (!sit->is_number() || sit->get<float>() <= 0.0f) {
						throw std::runtime_error(a_subject + ": clip 'sec' must be a positive number");
					}
					clip.sec = sit->get<float>();
				}
			} else {
				throw std::runtime_error(a_subject + ": a clip must be a file string or a { file, anim?, offset?, mask?, preserveBones?, sec? } object");
			}
			if (clip.file.empty()) {
				throw std::runtime_error(a_subject + ": empty clip file");
			}
			ApplyClipRoot(clip, a_clipRoot);
			return clip;
		}

		std::string ParseCatalogFolder(const json& a_value, std::string_view a_subject)
		{
			if (!a_value.is_string()) {
				throw std::runtime_error(std::string(a_subject) + ": 'folder' must be a string");
			}
			const auto raw = a_value.get<std::string>();
			if (raw.empty() || raw.front() == '/' || raw.back() == '/' || raw.find('\\') != std::string::npos) {
				throw std::runtime_error(std::string(a_subject) +
					": 'folder' must be a non-empty relative path using '/' separators");
			}
			std::string normalized;
			std::size_t begin = 0;
			while (begin <= raw.size()) {
				const auto end = raw.find('/', begin);
				auto segment = raw.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
				const auto first = segment.find_first_not_of(" \t\r\n");
				const auto last = segment.find_last_not_of(" \t\r\n");
				if (first == std::string::npos) {
					throw std::runtime_error(std::string(a_subject) + ": 'folder' contains an empty segment");
				}
				segment = segment.substr(first, last - first + 1);
				if (segment == "." || segment == "..") {
					throw std::runtime_error(std::string(a_subject) + ": 'folder' may not contain '.' or '..' segments");
				}
				if (!normalized.empty()) {
					normalized += '/';
				}
				normalized += segment;
				if (end == std::string::npos) {
					break;
				}
				begin = end + 1;
			}
			return normalized;
		}

		std::vector<ClipLibraryRegistration> ParseClipLibrary(
			const json&                  a_json,
			const std::filesystem::path& a_file,
			std::string_view             a_pack,
			std::string_view             a_clipRoot,
			std::string_view             a_folderDefault)
		{
			std::vector<ClipLibraryRegistration> out;
			const auto it = a_json.find("clipLibrary");
			if (it == a_json.end()) {
				return out;
			}
			const std::string fileName = a_file.filename().string();
			if (!it->is_array()) {
				throw std::runtime_error("'" + fileName + "': 'clipLibrary' must be an array");
			}
			if (it->size() > kMaxClipLibraryEntriesPerFile) {
				throw std::runtime_error("'" + fileName + "': 'clipLibrary' exceeds the " +
					std::to_string(kMaxClipLibraryEntriesPerFile) + "-entry limit");
			}
			out.reserve(it->size());
			for (std::size_t i = 0; i < it->size(); ++i) {
				const auto& entry = (*it)[i];
				const std::string subject = "'" + fileName + "': clipLibrary[" + std::to_string(i) + "]";

				ClipLibraryRegistration reg;
				reg.clip = ParseStageClip(entry, a_clipRoot, subject);
				reg.sourceFile = a_file;
				reg.pack = a_pack;
				reg.folder = a_folderDefault;

				if (entry.is_object()) {
					const Util::JsonView view{ entry, subject };
					view.ReadNonEmpty("name", reg.name);
					if (const auto* folder = view.Find("folder")) {
						reg.folder = ParseCatalogFolder(*folder, subject);
					}
					reg.tags = view.ReadList("tags",
						{ .expected = "an array of strings" },
						{ .whole = "every tag must be a non-empty string" }, /*nonEmptyItems*/ true);
				}
				out.push_back(std::move(reg));
			}
			return out;
		}

		// a_out holds the inherited grant; `disable` removes from it, so scene and file lists compose.
		void ApplySceneControls(
			const json&        a_value,
			SceneControls&     a_out,
			const std::string& a_ctx,
			std::string_view   a_key = "sceneControls")
		{
			if (a_value.is_boolean()) {
				a_out.enabled = a_value.get<bool>();
				return;
			}
			if (!a_value.is_object()) {
				throw std::runtime_error(a_ctx + ": '" + std::string(a_key) + "' must be a boolean or an object");
			}
			const std::string prefix = "'" + std::string(a_key) + ".";
			const std::string enabledField = prefix + "enabled'";
			const std::string disableField = prefix + "disable'";
			const std::string disableEntries = disableField + " entries";
			const std::string lockedField = prefix + "locked'";

			const Util::JsonView controls{ a_value, a_ctx };
			controls.Read("enabled", a_out.enabled, { .field = enabledField });
			for (const auto& name : controls.ReadList("disable",
				{ .field = disableField }, { .field = disableEntries })) {
				const auto bit = Input::CapabilityBit(name);
				if (bit == 0) {
					REX::WARN("[Registry] {}: unknown {} capability '{}' — ignored (typo, or a newer OSF Animation?)", a_ctx, a_key, name);
				}
				a_out.capabilities &= ~bit;
			}
			controls.Read("locked", a_out.locked, { .field = lockedField });
		}

		const json* ReadContentKey(
			const json&        a_object,
			std::string_view   a_key,
			std::string_view   a_retired,
			const std::string& a_ctx)
		{
			if (a_object.contains(std::string{ a_retired })) {
				throw std::runtime_error(a_ctx + ": retired key '" + std::string(a_retired) +
					"'; use '" + std::string(a_key) + "'");
			}
			const auto value = a_object.find(std::string{ a_key });
			return value != a_object.end() ? &*value : nullptr;
		}

		bool ReadContentBool(
			const json&        a_object,
			std::string_view   a_key,
			std::string_view   a_retired,
			bool               a_default,
			const std::string& a_ctx)
		{
			const json* value = ReadContentKey(a_object, a_key, a_retired, a_ctx);
			if (!value) {
				return a_default;
			}
			if (!value->is_boolean()) {
				throw std::runtime_error(a_ctx + ": '" + std::string(a_key) + "' must be true or false");
			}
			return value->get<bool>();
		}

		Animation::WorldPlacementMode ReadWorldPlacement(
			const json&                   a_object,
			Animation::WorldPlacementMode a_default,
			const std::string&            a_ctx)
		{
			const json* value = ReadContentKey(a_object, "placement", "inPlace", a_ctx);
			if (!value) {
				return a_default;
			}
			if (!value->is_string()) {
				throw std::runtime_error(a_ctx + ": 'placement' must be 'anchorAndPin' or 'followActor'");
			}
			const auto placement = value->get<std::string>();
			if (placement == "anchorAndPin") return Animation::WorldPlacementMode::kAnchorAndPin;
			if (placement == "followActor") return Animation::WorldPlacementMode::kFollowActor;
			throw std::runtime_error(a_ctx + ": unknown 'placement' value '" + placement +
				"' (expected 'anchorAndPin' or 'followActor')");
		}

		// File-level keys a scene inherits when it omits its own (`roles`, `anchor`, `camera`, `clipRoot` are threaded separately).
		struct ContentFileDefaults
		{
			std::string                   name;
			bool                          playerInputLock = true;
			bool                          fade = false;
			bool                          unlisted = false;
			Animation::WorldPlacementMode worldPlacement = Animation::WorldPlacementMode::kAnchorAndPin;
			SceneControls                 sceneControls{};
			std::int32_t                  priority = 0;
			std::int32_t                  weight = 1;
			std::vector<std::string>      tags;  // unioned with a scene's own tags
		};

		// Shared file- and node-level metadata reader (rejects retired policy keys, reads common fields).
		void ReadCommonMeta(
			const json&                a_json,
			const std::string&         a_ctx,
			const ContentFileDefaults& a_base,
			bool                       a_strictPriority,
			std::string&               a_outName,
			const std::string&         a_nameFallback,
			std::int32_t&              a_outPriority,
			std::int32_t&              a_outWeight,
			bool&                      a_outUnlisted,
			bool&                      a_outPlayerInputLock,
			bool&                      a_outFade,
			Animation::WorldPlacementMode& a_outPlacement,
			SceneControls&             a_outControls)
		{
			if (a_json.contains("allowManualHold")) {
				throw std::runtime_error(a_ctx + ": retired key 'allowManualHold'; holding is caller navigation policy");
			}
			for (const char* key : { "hideApparel", "stripActors", "clearHeldItems" }) {
				if (a_json.contains(key)) {
					throw std::runtime_error(a_ctx + ": retired automatic equipment policy; move to Intimacy preparation");
				}
			}

			const Util::JsonView view{ a_json, a_ctx };
			a_outName = a_json.value("name", a_nameFallback);
			if (a_strictPriority) {
				if (const auto it = a_json.find("priority"); it != a_json.end()) {
					if (!it->is_number_integer()) {
						throw std::runtime_error(a_ctx + ": 'priority' must be an integer");
					}
					a_outPriority = it->get<std::int32_t>();
				} else {
					a_outPriority = a_base.priority;
				}
			} else {
				// Node priority stays on value(): it truncates floats (3.7 -> 3) where ReadInt would reject.
				a_outPriority = a_json.value("priority", a_base.priority);
			}
			a_outWeight = a_base.weight;
			view.ReadInt("weight", a_outWeight, 1, 1000000);
			a_outUnlisted = a_base.unlisted;
			view.Read("unlisted", a_outUnlisted);
			a_outPlayerInputLock = ReadContentBool(a_json, "playerInputLock", "lockPlayer", a_base.playerInputLock, a_ctx);
			a_outFade = a_base.fade;
			view.Read("fade", a_outFade);
			a_outPlacement = ReadWorldPlacement(a_json, a_base.worldPlacement, a_ctx);
			a_outControls = a_base.sceneControls;
			if (const json* controls = ReadContentKey(a_json, "sceneControls", "playerControl", a_ctx)) {
				ApplySceneControls(*controls, a_outControls, a_ctx, "sceneControls");
			}
		}

		void ParseNodeMeta(const json& a_json, NodeDef& a_def, const ContentFileDefaults& a_defaults)
		{
			const std::string& fallbackName = a_defaults.name.empty() ? a_def.id : a_defaults.name;
			ReadCommonMeta(
				a_json, "scene '" + a_def.id + "'", a_defaults, /*a_strictPriority*/ false,
				a_def.name, fallbackName, a_def.priority, a_def.weight, a_def.unlisted,
				a_def.playerInputLock, a_def.fade, a_def.worldPlacement, a_def.sceneControls);
		}

		void ValidateNodeId(const std::string& a_id)
		{
			if (a_id.empty() || a_id.size() > 512 || a_id.front() == '$' || a_id.find('\0') != std::string::npos) {
				throw std::runtime_error("node id must be non-empty, at most 512 bytes, and not start with '$' or contain NUL");
			}
		}

		void ParseLoopCount(
			const json&        a_value,
			const std::string& a_subject,
			std::int32_t&      a_default,
			std::string&       a_global)
		{
			const auto readCount = [&](const json& value, std::string_view field) {
				if (!value.is_number_integer() || value < 0 || value > std::numeric_limits<std::int32_t>::max()) {
					throw std::runtime_error(a_subject + ": '" + std::string(field) + "' must be an integer in [0, 2147483647]");
				}
				return value.get<std::int32_t>();
			};
			if (!a_value.is_object()) {
				a_default = readCount(a_value, "loops");
				return;
			}
			const Util::JsonView binding{ a_value, a_subject + " loops" };
			constexpr const char* keys[]{ "global", "default" };
			binding.RejectUnknownKeys(keys);
			if (!binding.ReadNonEmpty("global", a_global) || a_global.find('\0') != std::string::npos ||
				!Util::ParseFormRef(a_global)) {
				throw std::runtime_error(a_subject + ": loops 'global' must be a form reference (Plugin.esm|0xLocalID)");
			}
			const auto* fallback = binding.Find("default");
			if (!fallback) {
				throw std::runtime_error(a_subject + ": loops global requires a 'default' count");
			}
			a_default = readCount(*fallback, "loops.default");
		}

		// a_ioActorCount is authoritative when a_fixed; otherwise the first stage's clip count sets it.
		std::vector<StageDef> ParseOsfStageList(
			const json&             a_stages,
			const std::string&      a_subject,
			size_t&                 a_ioActorCount,
			bool                    a_fixed,
			std::string_view        a_clipRoot,
			const ContactLandmarks& a_landmarks)
		{
			if (!a_stages.is_array() || a_stages.empty()) {
				throw std::runtime_error(a_subject + ": 'stages' must be a non-empty array");
			}
			std::vector<StageDef> out;
			size_t actorCount = a_ioActorCount;
			for (const auto& jStage : a_stages) {
				StageDef info;
				const json* clipsNode = nullptr;
				bool timingGiven = false;
				if (jStage.is_array()) {
					clipsNode = &jStage;
				} else if (jStage.is_object()) {
					if (jStage.contains("allowManualHold")) {
						throw std::runtime_error(a_subject + ": retired key 'allowManualHold'; holding is caller navigation policy");
					}
					info.timer = jStage.value("timer", 0.0f);
					if (const auto it = jStage.find("loops"); it != jStage.end()) {
						ParseLoopCount(*it, a_subject + " stage " + std::to_string(out.size()), info.loops, info.loopGlobal);
					}
					timingGiven = jStage.contains("timer") || jStage.contains("loops");
					// A frozen clip never wraps, so hold + loops could never expire.
					if (auto it = jStage.find("hold"); it != jStage.end()) {
						if (it->is_boolean()) {
							info.hold = it->get<bool>() ? 1.0f : -1.0f;
						} else if (it->is_number()) {
							const float at = it->get<float>();
							if (!std::isfinite(at) || at < 0.0f || at > 1.0f) {
								throw std::runtime_error(a_subject + ": stage 'hold' must be true or a clip position in [0, 1]");
							}
							info.hold = at;
						} else {
							throw std::runtime_error(a_subject + ": stage 'hold' must be true or a clip position in [0, 1]");
						}
						if (info.hold >= 0.0f && jStage.contains("loops")) {
							throw std::runtime_error(a_subject + ": stage 'hold' cannot combine with 'loops' — a frozen "
								"clip never loops; use 'timer' or a manual advance to leave the stage");
						}
					}
					if (auto it = jStage.find("name"); it != jStage.end()) {
						if (!it->is_string()) {
							throw std::runtime_error(a_subject + ": stage 'name' must be a string");
						}
						info.name = it->get<std::string>();
					}
					if (auto it = jStage.find("tags"); it != jStage.end()) {
						if (!it->is_array()) {
							throw std::runtime_error(a_subject + ": stage 'tags' must be an array of strings");
						}
						for (const auto& t : *it) {
							if (!t.is_string()) {
								throw std::runtime_error(a_subject + ": stage 'tags' must be an array of strings");
							}
							info.tags.push_back(t.get<std::string>());
						}
					}
					if (jStage.contains("cue") || jStage.contains("action") ||
						jStage.contains("sound") || jStage.contains("camera")) {
						throw std::runtime_error(a_subject + ": put cue/action/sound/camera on the node itself; "
							"use explicit nodes for stage-scoped tracks");
					}
					const auto clipsIt = jStage.find("clips");
					if (clipsIt == jStage.end() || !clipsIt->is_array()) {
						throw std::runtime_error(a_subject + ": every stage needs a 'clips' array (one clip per role)");
					}
					clipsNode = &(*clipsIt);
				} else {
					throw std::runtime_error(a_subject + ": a stage must be a clips array (shorthand) or a { timer, loops, clips } object");
				}
				if (!timingGiven && info.hold < 0.0f) {
					info.loops = 1;
				}
				for (const auto& jClip : *clipsNode) {
					info.clips.push_back(ParseStageClip(jClip, a_clipRoot, a_subject));
				}
				if (info.clips.empty()) {
					throw std::runtime_error(a_subject + ": every stage needs at least one clip");
				}
				if (!a_fixed && actorCount == 0) {
					actorCount = info.clips.size();
				}
				if (info.clips.size() != actorCount) {
					throw std::runtime_error(a_subject + ": stage has " + std::to_string(info.clips.size()) +
						" clip(s) but the scene has " + std::to_string(actorCount) + " role(s)");
				}
				if (const auto hand = jStage.find("handContact"); hand != jStage.end()) {
					info.handContact = Detail::ParseHandContact(*hand, actorCount, a_subject + " handContact");
				}
				if (const auto contact = jStage.find("contactAlignment"); contact != jStage.end()) {
					info.contactAlignment = Detail::ParseContactAlignment(*contact, actorCount,
						a_subject + " stage " + std::to_string(out.size()) + " contactAlignment", a_landmarks);
				}
				out.push_back(std::move(info));
			}
			a_ioActorCount = actorCount;
			return out;
		}

		// Timing and lanes belong to the same globally addressed definition as its metadata.
		void ParseNodeTimeline(const json& a_node, NodeDef& a_def, const PropRegistry& a_props)
		{
			// Omitted loops preserve the terminal stage; 0 holds, N sets a loop budget.
			if (a_def.stages.back().hold >= 0 && a_node.contains("loops")) {
				throw std::runtime_error("node '" + a_def.id + "': loops cannot bound a frozen terminal stage; use timer or manual advance");
			}
			if (const auto it = a_node.find("loops"); it != a_node.end()) {
				ParseLoopCount(*it, "node '" + a_def.id + "'", a_def.loopCount, a_def.loopGlobal);
				a_def.loopMode = (a_def.loopCount == 0) ? LoopMode::kHold : LoopMode::kCount;
			} else {
				a_def.loopMode = LoopMode::kTimeline;
			}
			a_def.timerSec = a_node.value("timer", -1.0f);
			if (a_node.contains("timer") && (!std::isfinite(a_def.timerSec) || a_def.timerSec < 0)) {
				throw std::runtime_error("node '" + a_def.id + "': timer must be finite and non-negative");
			}

			std::unordered_set<std::string> edgeIds;
			int defaults = 0;
			bool hasTimerEdge = false;
			if (const auto it = a_node.find("edges"); it != a_node.end()) {
				for (const auto& jEdge : *it) {
					auto e = Detail::ParseEdge(jEdge, a_def.id);
					if (e.when == EdgeWhen::kEnd && a_def.loopMode == LoopMode::kHold) {
						throw std::runtime_error("node '" + a_def.id + "': an 'end' edge on a hold node (loops:0) can never fire");
					}
					if (e.when == EdgeWhen::kLoops && a_def.loopMode != LoopMode::kCount && a_def.loopGlobal.empty()) {
						throw std::runtime_error("node '" + a_def.id + "': a 'loops' edge needs a counted loop (loops:N, N >= 1)");
					}
					if (e.when == EdgeWhen::kTimer) {
						hasTimerEdge = true;
					}
					if (e.isDefault) {
						++defaults;
					}
					if (!e.id.empty() && !edgeIds.insert(ToLower(e.id)).second) {
						throw std::runtime_error("node '" + a_def.id + "': duplicate edge id '" + e.id + "'");
					}
					a_def.edges.push_back(std::move(e));
				}
			}
			if (defaults > 1) {
				throw std::runtime_error("node '" + a_def.id + "': more than one default advance edge");
			}
			if (hasTimerEdge && (a_def.timerSec >= 0 ? a_def.timerSec : a_def.stages.back().timer) <= 0.0f) {
				throw std::runtime_error("node '" + a_def.id + "': has a 'timer' edge but 'timer' <= 0");
			}

			if (auto it = a_node.find("cue"); it != a_node.end()) {
				Detail::ParseCueTrack(*it, a_def);
			}
			if (auto it = a_node.find("action"); it != a_node.end()) {
				Detail::ParseActionTrack(*it, a_def, a_props);
			}
			if (auto it = a_node.find("sound"); it != a_node.end()) {
				Detail::ParseSoundTrack(*it, a_def);
			}
			if (auto it = a_node.find("camera"); it != a_node.end() && !it->is_string()) {
				Detail::ParseCameraTrack(*it, a_def);
			}

			for (const auto& e : a_def.edges) {
				if (e.when != EdgeWhen::kTrigger) {
					continue;
				}
				const auto want = ToLower(e.trigger);
				bool found = false;
				for (const auto& c : a_def.cues) {
					if (ToLower(c.id) == want) {
						found = true;
						break;
					}
				}
				if (!found) {
					throw std::runtime_error("node '" + a_def.id + "': trigger edge references cue '" + e.trigger +
						"' with no matching cue track entry on this node");
				}
			}
		}

		// Lane roles must name this node's resolved cast.
		void ValidateRoleRefs(const NodeDef& a_def)
		{
			std::unordered_set<std::string> roleNames;
			for (const auto& role : a_def.roles) {
				if (!role.name.empty()) {
					roleNames.insert(ToLower(role.name));
				}
			}
			const auto validate = [&](const auto& entries, const char* lane, const auto& name) {
				for (const auto& entry : entries) {
					if (!entry.role.empty() && !roleNames.contains(ToLower(entry.role))) {
						throw std::runtime_error("node '" + a_def.id + "': " + lane + " '" + name(entry) +
							"' references undeclared role '" + entry.role + "'");
					}
				}
			};
			validate(a_def.actions, "action", [](const auto& entry) { return entry.type; });
			validate(a_def.sounds, "sound", [](const auto& entry) { return entry.spec; });
			validate(a_def.cues, "cue", [](const auto& entry) { return entry.id; });
		}

		using AnchorLookupStatus = ContentRegistry::AnchorLookupStatus;
		using AnchorLookupResult = ContentRegistry::AnchorLookupResult;
		using AnchorFormResolver = ContentRegistry::AnchorFormResolver;

		AnchorLookupResult DefaultResolveAnchorForm(const std::string& a_ref, bool a_keyword)
		{
			const auto composed = Util::TryComposeFormID(a_ref);
			if (composed.status == Util::FormRefStatus::kMalformed) {
				return { AnchorLookupStatus::kMalformed, 0 };
			}
			if (composed.status == Util::FormRefStatus::kPluginNotLoaded) {
				return { AnchorLookupStatus::kPluginNotLoaded, 0 };
			}
			if (a_keyword) {
				if (auto* kw = RE::TESForm::LookupByID<RE::BGSKeyword>(composed.id)) {
					return { AnchorLookupStatus::kResolved, kw->GetFormID() };
				}
				return { RE::TESForm::LookupByID(composed.id)
					? AnchorLookupStatus::kWrongType
					: AnchorLookupStatus::kFormNotFound, 0 };
			}
			if (!RE::TESForm::LookupByID(composed.id)) {
				return { AnchorLookupStatus::kFormNotFound, 0 };
			}
			return { AnchorLookupStatus::kResolved, composed.id };
		}

		bool SamePlacement(const Animation::ParticipantPlacement& a_lhs, const Animation::ParticipantPlacement& a_rhs) noexcept
		{
			return a_lhs.x == a_rhs.x && a_lhs.y == a_rhs.y && a_lhs.z == a_rhs.z && a_lhs.heading == a_rhs.heading;
		}

		struct AnchorReq
		{
			std::vector<RE::TESFormID>                                         keywords;
			std::vector<RE::TESFormID>                                         baseForms;
			Animation::ParticipantPlacement                                    offset{};
			std::unordered_map<RE::TESFormID, Animation::ParticipantPlacement> baseOffsets;
			bool                                                               given = false;                // key present
			bool                                                               allOptionalUnloaded = false;  // every declared selector was optional and unloaded
		};

		// { keyword?, base?, offset?, optional? }; malformed refs or missing forms in loaded plugins always reject.
		// Unloaded plugins are skipped when optional (block-level or per-base entry).
		AnchorReq ParseAnchorBlock(const json& a_json, const std::string& a_subject, const AnchorFormResolver& a_resolver)
		{
			AnchorReq req;
			const auto it = a_json.find("anchor");
			if (it == a_json.end()) {
				return req;
			}
			if (!it->is_object()) {
				throw std::runtime_error(a_subject + ": 'anchor' must be an object { keyword?, base?, offset?, optional? }");
			}
			const json& anchor = *it;
			req.given = true;

			bool blockOptional = false;
			if (const auto optIt = anchor.find("optional"); optIt != anchor.end()) {
				if (!optIt->is_boolean()) {
					throw std::runtime_error(a_subject + ": anchor.optional must be a boolean");
				}
				blockOptional = optIt->get<bool>();
			}
			if (const auto oit = anchor.find("offset"); oit != anchor.end()) {
				if (!oit->is_object()) {
					throw std::runtime_error(a_subject + ": anchor.offset must be an { x, y, z, heading } object");
				}
				req.offset = Detail::ParseOffsetField(*oit);
			}

			// Validate every selector's JSON shape upfront before resolving form references.
			const Util::JsonView view{ anchor, a_subject };
			const auto keywordRefs = view.StringOrList("keyword",
				{ .field = "anchor.keyword" }, { .field = "anchor.keyword entries" });

			struct ParsedBaseEntry
			{
				std::string                                    form;
				bool                                           optional = false;
				std::optional<Animation::ParticipantPlacement> offset;
			};
			std::vector<ParsedBaseEntry> baseEntries;
			if (const auto bit = anchor.find("base"); bit != anchor.end()) {
				const auto parseEntry = [&](const json& a_entry) {
					if (a_entry.is_string()) {
						baseEntries.push_back({ a_entry.get<std::string>(), blockOptional, std::nullopt });
						return;
					}
					if (!a_entry.is_object()) {
						throw std::runtime_error(a_subject + ": anchor.base entries must be strings or { form, offset?, optional? } objects");
					}
					for (const auto& [key, value] : a_entry.items()) {
						if (key != "form" && key != "offset" && key != "optional") {
							throw std::runtime_error(a_subject + ": anchor.base entry has unknown field '" + key + "'");
						}
					}
					const auto fit = a_entry.find("form");
					if (fit == a_entry.end() || !fit->is_string() || fit->get_ref<const std::string&>().empty()) {
						throw std::runtime_error(a_subject + ": anchor.base object entry requires a non-empty string 'form'");
					}
					ParsedBaseEntry parsed;
					parsed.form = fit->get<std::string>();
					parsed.optional = blockOptional;
					if (const auto eopt = a_entry.find("optional"); eopt != a_entry.end()) {
						if (!eopt->is_boolean()) {
							throw std::runtime_error(a_subject + ": anchor.base entry 'optional' must be a boolean");
						}
						parsed.optional = eopt->get<bool>();
					}
					if (const auto eoff = a_entry.find("offset"); eoff != a_entry.end()) {
						if (!eoff->is_object()) {
							throw std::runtime_error(a_subject + ": anchor.base entry 'offset' must be an { x, y, z, heading } object");
						}
						parsed.offset = Detail::ParseOffsetField(*eoff);
					}
					baseEntries.push_back(std::move(parsed));
				};
				if (bit->is_string() || bit->is_object()) {
					parseEntry(*bit);
				} else if (bit->is_array()) {
					baseEntries.reserve(bit->size());
					for (const auto& entry : *bit) {
						parseEntry(entry);
					}
				} else {
					throw std::runtime_error(a_subject + ": anchor.base must be a string, { form, offset?, optional? } object, or array");
				}
			}

			const std::size_t declaredSelectors = keywordRefs.size() + baseEntries.size();
			if (declaredSelectors == 0) {
				throw std::runtime_error(a_subject + ": 'anchor' needs at least one 'keyword' or 'base' (else nothing can satisfy it)");
			}

			std::unordered_set<RE::TESFormID> seenKeywords;
			for (const auto& ref : keywordRefs) {
				const auto resolved = a_resolver(ref, /*a_keyword=*/true);
				switch (resolved.status) {
				case AnchorLookupStatus::kResolved:
					if (seenKeywords.insert(resolved.id).second) {
						req.keywords.push_back(resolved.id);
					}
					break;
				case AnchorLookupStatus::kPluginNotLoaded:
					if (blockOptional) {
						REX::DEBUG("[Registry] {}: optional anchor.keyword '{}' skipped (plugin not loaded)", a_subject, ref);
						break;
					}
					throw std::runtime_error(a_subject + ": anchor.keyword '" + ref +
						"' is malformed, names an unloaded plugin, or isn't a Keyword (KYWD) (use \"Plugin.esm|0xLocalID\")");
				case AnchorLookupStatus::kMalformed:
				case AnchorLookupStatus::kFormNotFound:
				case AnchorLookupStatus::kWrongType:
					throw std::runtime_error(a_subject + ": anchor.keyword '" + ref +
						"' is malformed, names an unloaded plugin, or isn't a Keyword (KYWD) (use \"Plugin.esm|0xLocalID\")");
				}
			}

			std::unordered_map<RE::TESFormID, Animation::ParticipantPlacement> seenBaseOffsets;
			for (const auto& entry : baseEntries) {
				const auto resolved = a_resolver(entry.form, /*a_keyword=*/false);
				switch (resolved.status) {
				case AnchorLookupStatus::kResolved: {
					const auto effective = entry.offset.value_or(req.offset);
					if (const auto [seenIt, inserted] = seenBaseOffsets.emplace(resolved.id, effective); inserted) {
						req.baseForms.push_back(resolved.id);
						if (entry.offset) {
							req.baseOffsets.emplace(resolved.id, *entry.offset);
						}
					} else if (!SamePlacement(seenIt->second, effective)) {
						throw std::runtime_error(a_subject + ": anchor.base '" + entry.form + "' declares conflicting offsets");
					}
					break;
				}
				case AnchorLookupStatus::kPluginNotLoaded:
					if (entry.optional) {
						REX::DEBUG("[Registry] {}: optional anchor.base '{}' skipped (plugin not loaded)", a_subject, entry.form);
						break;
					}
					throw std::runtime_error(a_subject + ": anchor.base '" + entry.form +
						"' is malformed or names an unloaded plugin (use \"Plugin.esm|0xLocalID\")");
				case AnchorLookupStatus::kMalformed:
					throw std::runtime_error(a_subject + ": anchor.base '" + entry.form +
						"' is malformed or names an unloaded plugin (use \"Plugin.esm|0xLocalID\")");
				case AnchorLookupStatus::kFormNotFound:
				case AnchorLookupStatus::kWrongType:
					throw std::runtime_error(a_subject + ": anchor.base '" + entry.form + "' did not resolve to a form");
				}
			}

			if (req.keywords.empty() && req.baseForms.empty()) {
				req.allOptionalUnloaded = true;
			}
			return req;
		}

		// a_fileRoles: array form of file-level `roles` (inherited); a_roleRegistry: object form (templates).
		// Returns nullopt when the node is valid but every declared optional anchor plugin is unloaded.
		std::optional<NodeDef> ParseNodeDefinition(
			const json&                   a_json,
			const ContentFileDefaults&    a_defaults,
			std::optional<CameraState>    a_cameraDefault,
			const std::vector<SceneRole>& a_fileRoles,
			const RoleRegistry&           a_roleRegistry,
			const PropRegistry&           a_propRegistry,
			std::string_view              a_packClipRoot,
			const AnchorReq&              a_anchorDefault,
			const ContactLandmarks&       a_landmarks,
			const AnchorFormResolver&     a_anchorResolver)
		{
			NodeDef def;
			def.id = a_json.value("id", std::string{});
			if (def.id.empty()) {
				throw std::runtime_error("scene missing 'id'");
			}
			ValidateNodeId(def.id);
			for (const char* key : { "nodes", "scenes", "entry", "linearStages", "use" }) {
				if (a_json.contains(key)) {
					throw std::runtime_error("node '" + def.id + "': retired key '" + key + "'; author global nodes and edges");
				}
			}
			const std::string clipRoot = a_json.contains("clipRoot") ?
				NormalizeClipRoot(a_json.value("clipRoot", std::string{}), "scene '" + def.id + "'") :
				std::string(a_packClipRoot);
			ParseNodeMeta(a_json, def, a_defaults);
			// File-level tags first, unioned case-insensitively via tagSet.
			const auto addTag = [&def](const std::string& a_tag) {
				if (def.tagSet.insert(ToLower(a_tag)).second) {
					def.tags.push_back(a_tag);
				}
			};
			for (const auto& t : a_defaults.tags) {
				addTag(t);
			}
			if (const auto it = a_json.find("tags"); it != a_json.end()) {
				for (const auto& t : *it) {
					addTag(t.get<std::string>());
				}
			}
			// A scene's `roles` replaces the file-level array. A registry is not a default cast: omitting
			// `roles` falls through to clip-count inference.
			bool rolesGiven = false;
			std::vector<PendingRole> pendingRoles;
			if (const auto it = a_json.find("roles"); it != a_json.end()) {
				if (!it->is_array()) {
					throw std::runtime_error("scene '" + def.id + "': 'roles' must be an array");
				}
				rolesGiven = true;
				pendingRoles.reserve(it->size());
				for (const auto& jRole : *it) {
					pendingRoles.push_back(Detail::ExpandRoleEntry(jRole, def.id, a_roleRegistry));
				}
			} else if (!a_fileRoles.empty()) {
				rolesGiven = true;
				pendingRoles.reserve(a_fileRoles.size());
				for (const auto& r : a_fileRoles) {
					pendingRoles.push_back(PendingRole{ r, r.name.empty() ? RoleNameKind::kAnonymous : RoleNameKind::kExplicit, {} });
				}
			}
			Detail::AssignRoleNames(def, pendingRoles);

			// A scene's `anchor` replaces the file-level default entirely.
			bool skipOptionalAnchor = false;
			{
				AnchorReq anchorReq = ParseAnchorBlock(a_json, "scene '" + def.id + "'", a_anchorResolver);
				if (!anchorReq.given && a_anchorDefault.given) {
					anchorReq = a_anchorDefault;
				}
				if (def.worldPlacement == Animation::WorldPlacementMode::kFollowActor && anchorReq.given) {
					throw std::runtime_error("scene '" + def.id + "': placement 'followActor' cannot be combined with an 'anchor' requirement");
				}
				skipOptionalAnchor = anchorReq.allOptionalUnloaded;
				def.anchorKeywords = std::move(anchorReq.keywords);
				def.anchorBaseForms = std::move(anchorReq.baseForms);
				def.anchorOffset = anchorReq.offset;
				def.anchorBaseOffsets = std::move(anchorReq.baseOffsets);
			}

			const bool hasStages = a_json.contains("stages");
			const bool hasClip = a_json.contains("clip");
			if (hasStages == hasClip) {
				throw std::runtime_error("node '" + def.id + "': specify exactly one of 'clip' or 'stages'");
			}
			size_t actorCount = rolesGiven ? def.roles.size() : 0;
			if (hasClip) {
				if (rolesGiven && actorCount != 1) {
					throw std::runtime_error("node '" + def.id + "': 'clip' requires exactly one role; use 'stages' for a cast");
				}
				StageDef stage;
				stage.loops = 1;
				stage.clips.push_back(ParseStageClip(a_json.at("clip"), clipRoot, "node '" + def.id + "'"));
				def.stages.push_back(std::move(stage));
				actorCount = 1;
			} else {
				def.stages = ParseOsfStageList(a_json.at("stages"), "node '" + def.id + "'", actorCount, rolesGiven, clipRoot, a_landmarks);
			}
			if (!rolesGiven) {
				def.roles.assign(actorCount, SceneRole{});
			}
			ParseNodeTimeline(a_json, def, a_propRegistry);
			ValidateRoleRefs(def);
			// A node camera track overrides the file default. A string is shorthand for enter.
			if (const auto camera = a_json.find("camera"); camera != a_json.end() && camera->is_string()) {
				const auto state = ParseCameraState(camera->get<std::string>());
				if (!state) {
					throw std::runtime_error("node '" + def.id + "': unknown camera state");
				}
				a_cameraDefault = *state == CameraState::kNone ? std::optional<CameraState>{} : state;
			}
			if (def.cameras.empty() && a_cameraDefault &&
				(!a_json.contains("camera") || a_json.at("camera").is_string())) {
				CameraEntry camera;
				camera.state = *a_cameraDefault;
				def.cameras.push_back(std::move(camera));
			}
			def.species = Util::SpeciesFromAnimPath(def.stages.front().clips.front().file);
			if (def.species.empty()) {
				def.species = "human";
			}
			if (skipOptionalAnchor) {
				return std::nullopt;
			}
			return def;
		}

		struct OsfFileDefaults
		{
			bool                       library = false;
			std::string                packName;
			std::string                folder;
			ContentFileDefaults        scene;
			std::string                clipRoot;
			std::optional<CameraState> camera = CameraState::kSceneOrbit;
		};

		struct OsfFileContents
		{
			std::vector<const json*> nodeJsons;
			std::vector<SceneRole>   fileRoles;
			RoleRegistry             roles;
			PropRegistry             props;
			AnchorReq                anchor;
			ContactLandmarks         landmarks;
		};

		struct FileRejector
		{
			const std::filesystem::path& file;
			ProblemSink&                 problems;

			void operator()(
				const std::string& a_what,
				std::string        a_code = "file-invalid",
				std::string        a_hint = "Fix the named file field, then reload packs.") const
			{
				problems.Push("[error] " + a_what, file, std::move(a_code), std::move(a_hint));
				REX::ERROR("[Registry] {} — skipped", a_what);
			}
		};

		bool ParseOsfFileDefaults(
			const json&         a_json,
			const std::string&  a_fileName,
			const FileRejector& a_reject,
			OsfFileDefaults&    a_out)
		{
			const std::string fileContext = "'" + a_fileName + "'";
			if (a_json.contains("allowManualHold")) {
				a_reject(fileContext + ": retired key 'allowManualHold'; holding is caller navigation policy");
				return false;
			}
			const auto schemaIt = a_json.find("schema");
			if (schemaIt == a_json.end() || !schemaIt->is_number_integer()) {
				a_reject(fileContext + ": missing/non-integer 'schema'");
				return false;
			}
			const auto schema = schemaIt->get<std::int64_t>();
			if (schema != kSchemaVersion) {
				a_reject(fileContext + ": *.osf.json schema " + std::to_string(schema) +
					" unsupported (expected " + std::to_string(kSchemaVersion) + ")");
				return false;
			}

			if (const auto sectionIt = a_json.find("section"); sectionIt != a_json.end()) {
				const std::string section = sectionIt->is_string()
				                              ? ToLower(sectionIt->get<std::string>())
				                              : std::string{};
				if (section == "library") {
					a_out.library = true;
				} else {
					a_reject(fileContext + ": unknown 'section' value (supported: 'library')");
					return false;
				}
			}

			if (const auto packIt = a_json.find("pack"); packIt != a_json.end()) {
				if (!packIt->is_string()) {
					a_reject(fileContext + ": 'pack' must be a string");
					return false;
				}
				a_out.packName = packIt->get<std::string>();
			}
			if (const auto folderIt = a_json.find("folder"); folderIt != a_json.end()) {
				try {
					a_out.folder = ParseCatalogFolder(*folderIt, fileContext);
				} catch (const std::exception& e) {
					a_reject(e.what());
					return false;
				}
			}

			try {
				const ContentFileDefaults base{};
				ReadCommonMeta(
					a_json, fileContext, base, /*a_strictPriority*/ true,
					a_out.scene.name, std::string{}, a_out.scene.priority, a_out.scene.weight,
					a_out.scene.unlisted, a_out.scene.playerInputLock, a_out.scene.fade,
					a_out.scene.worldPlacement, a_out.scene.sceneControls);
			} catch (const std::exception& e) {
				a_reject(e.what());
				return false;
			}

			if (const auto tagsIt = a_json.find("tags"); tagsIt != a_json.end()) {
				if (!tagsIt->is_array()) {
					a_reject(fileContext + ": 'tags' must be an array of strings");
					return false;
				}
				for (const auto& tag : *tagsIt) {
					if (!tag.is_string()) {
						a_reject(fileContext + ": 'tags' entries must be strings");
						return false;
					}
					a_out.scene.tags.push_back(tag.get<std::string>());
				}
			}
			if (const auto rootIt = a_json.find("clipRoot"); rootIt != a_json.end()) {
				if (!rootIt->is_string()) {
					a_reject(fileContext + ": 'clipRoot' must be a string");
					return false;
				}
				try {
					a_out.clipRoot = NormalizeClipRoot(rootIt->get<std::string>(), fileContext);
				} catch (const std::exception& e) {
					a_reject(e.what());
					return false;
				}
			}

			if (const auto cameraIt = a_json.find("camera"); cameraIt != a_json.end() &&
				!(a_json.contains("id") && cameraIt->is_array())) {
				if (!cameraIt->is_string()) {
					a_reject(fileContext + ": 'camera' must be a string");
					return false;
				}
				const auto parsed = ParseCameraState(cameraIt->get<std::string>());
				if (!parsed) {
					a_reject(fileContext + ": unknown camera state '" + cameraIt->get<std::string>() +
						"' (supported: 'thirdperson_hold', 'freefly', 'vanity_orbit', 'scene_orbit', 'none')");
					return false;
				}
				a_out.camera = *parsed == CameraState::kNone ? std::optional<CameraState>{} : parsed;
			}
			return true;
		}

		bool ParseOsfFileContents(
			const json&               a_json,
			const std::string&        a_fileName,
			const FileRejector&       a_reject,
			const AnchorFormResolver& a_anchorResolver,
			OsfFileContents&          a_out)
		{
			if (const auto points = a_json.find("contactLandmarks"); points != a_json.end()) {
				try {
					a_out.landmarks = Detail::ParseLandmarks(*points, a_fileName);
				} catch (const std::exception& e) {
					a_reject(e.what());
					return false;
				}
			}
			if (const auto propsIt = a_json.find("props"); propsIt != a_json.end()) {
				if (!propsIt->is_object()) {
					a_reject("'" + a_fileName + "': 'props' must be an object of prop templates keyed by id");
					return false;
				}
				if (propsIt->size() > kMaxPropsPerFile) {
					a_reject("'" + a_fileName + "': file-level props exceed the " +
						std::to_string(kMaxPropsPerFile) + "-entry limit");
					return false;
				}
				for (const auto& [propId, propJson] : propsIt->items()) {
					if (propId.empty() || !propJson.is_object()) {
						a_reject("'" + a_fileName + "': props registry entry '" + propId +
							"': definitions must be prop objects keyed by a non-empty id");
						return false;
					}
					try {
						Detail::ValidatePropTemplate(propJson, "props template '" + propId + "'");
					} catch (const std::exception& e) {
						a_reject("'" + a_fileName + "': " + std::string(e.what()));
						return false;
					}
					a_out.props.emplace(propId, propJson);
				}
			}

			for (const char* key : { "scenes", "entry", "linearStages", "use" }) {
				if (a_json.contains(key)) {
					a_reject("'" + a_fileName + "': retired key '" + key + "'; use schema 2 global nodes");
					return false;
				}
			}
			if (a_json.contains("nodes") && (a_json.contains("id") || a_json.contains("clip") || a_json.contains("stages"))) {
				a_reject("'" + a_fileName + "': use a nodes array or a bare node, not both");
				return false;
			}
			if (const auto scenesIt = a_json.find("nodes"); scenesIt != a_json.end()) {
				if (!scenesIt->is_array()) {
					a_reject("'" + a_fileName + "': 'nodes' must be an array");
					return false;
				}
				if (scenesIt->size() > kMaxNodesPerFile) {
					a_reject("'" + a_fileName + "': contains more than " +
						std::to_string(kMaxNodesPerFile) + " scenes");
					return false;
				}
				try {
					a_out.anchor = ParseAnchorBlock(a_json, "'" + a_fileName + "' file-level anchor", a_anchorResolver);
				} catch (const std::exception& e) {
					a_reject(e.what());
					return false;
				}
				if (const auto rolesIt = a_json.find("roles"); rolesIt != a_json.end()) {
					if ((rolesIt->is_array() || rolesIt->is_object()) && rolesIt->size() > kMaxRolesPerFile) {
						a_reject("'" + a_fileName + "': file-level roles exceed the " +
							std::to_string(kMaxRolesPerFile) + "-entry limit");
						return false;
					}
					if (rolesIt->is_array()) {
						try {
							for (const auto& roleJson : *rolesIt) {
								a_out.fileRoles.push_back(Detail::ParseRole(roleJson, "<file:" + a_fileName + ">"));
							}
						} catch (const std::exception& e) {
							a_reject("'" + a_fileName + "': file-level roles: " + std::string(e.what()));
							return false;
						}
					} else if (rolesIt->is_object()) {
						for (const auto& [roleId, roleJson] : rolesIt->items()) {
							if (roleId.empty() || !roleJson.is_object()) {
								a_reject("'" + a_fileName + "': roles registry entry '" + roleId +
									"': definitions must be role objects keyed by a non-empty id");
								return false;
							}
							try {
								RoleTemplate role;
								role.raw = roleJson;
								role.parsed = Detail::ParseRole(roleJson, "<file:" + a_fileName + ">");
								if (!roleJson.contains("name")) {
									role.parsed.name = roleId;
									role.raw["name"] = roleId;
								}
								a_out.roles.emplace(roleId, std::move(role));
							} catch (const std::exception& e) {
								a_reject("'" + a_fileName + "': roles registry entry '" + roleId +
									"': " + std::string(e.what()));
								return false;
							}
						}
					} else {
						a_reject("'" + a_fileName +
							"': file-level 'roles' must be an array (default cast) or an object (roles registry)");
						return false;
					}
				}
				for (const auto& scene : *scenesIt) {
					if (scene.is_object() && scene.contains("props")) {
						const auto idIt = scene.find("id");
						const std::string id = idIt != scene.end() && idIt->is_string()
						                         ? idIt->get<std::string>()
						                         : std::string{};
						a_reject("'" + a_fileName + "': scene '" + id +
							"': 'props' is a file-level registry — move it beside 'nodes'");
						return false;
					}
					a_out.nodeJsons.push_back(&scene);
				}
			} else if (a_json.contains("id")) {
				a_out.nodeJsons.push_back(&a_json);
			} else if (!a_json.contains("clipLibrary")) {
				a_reject("'" + a_fileName + "': expected a bare node 'id', 'nodes', or 'clipLibrary'");
				return false;
			}
			return true;
		}

		bool AppendClipLibrary(
			const json&                           a_json,
			const std::filesystem::path&          a_file,
			const OsfFileDefaults&                a_defaults,
			NodeLoadBudget&                       a_budget,
			std::vector<ClipLibraryRegistration>& a_out,
			const FileRejector&                   a_reject)
		{
			try {
				auto registrations = ParseClipLibrary(a_json, a_file, a_defaults.packName,
					a_defaults.clipRoot, a_defaults.folder);
				if (registrations.size() > kMaxClipLibraryEntriesTotal - a_budget.clipLibraryEntries) {
					a_reject("'" + a_file.filename().string() +
						"': aggregate clipLibrary entry limit would be exceeded");
					return false;
				}
				const auto count = registrations.size();
				a_out.insert(a_out.end(), std::make_move_iterator(registrations.begin()),
					std::make_move_iterator(registrations.end()));
				a_budget.clipLibraryEntries += count;
				return true;
			} catch (const std::exception& e) {
				a_reject(e.what());
				return false;
			}
		}

		void LoadOsfNodes(
			const OsfFileContents&                    a_contents,
			const OsfFileDefaults&                    a_defaults,
			const std::filesystem::path&              a_file,
			std::unordered_map<std::string, NodeDef>& a_out,
			NodeLoadBudget&                           a_budget,
			ProblemSink&                              a_problems,
			const AnchorFormResolver&                 a_anchorResolver,
			std::vector<std::string>*                 a_skippedOptionalIds = nullptr)
		{
			const std::string fileName = a_file.filename().string();
			for (const auto* nodeJson : a_contents.nodeJsons) {
				const std::string authoredId = nodeJson->is_object() && nodeJson->contains("id") &&
					(*nodeJson)["id"].is_string() ? (*nodeJson)["id"].get<std::string>() : std::string{};
				try {
					auto maybeDefinition = ParseNodeDefinition(*nodeJson, a_defaults.scene, a_defaults.camera,
						a_contents.fileRoles, a_contents.roles, a_contents.props,
						a_defaults.clipRoot, a_contents.anchor, a_contents.landmarks, a_anchorResolver);
					if (!maybeDefinition) {
						if (a_skippedOptionalIds) {
							a_skippedOptionalIds->push_back(authoredId);
						}
						REX::DEBUG("[Registry] skipping node '{}' from '{}' — optional anchor plugin(s) not loaded",
							authoredId, fileName);
						continue;
					}
					auto definition = std::move(*maybeDefinition);
					const std::size_t stageCount = definition.stages.size();
					std::size_t clipCount = 0;
					for (const auto& stage : definition.stages) {
						clipCount += stage.clips.size();
					}
					if (stageCount > kMaxStagesPerNode || clipCount > kMaxClipsPerNode) {
						throw std::runtime_error("scene '" + definition.id + "': stage/clip limit exceeded");
					}
					definition.sourceFile = a_file;
					definition.pack = nodeJson->value("pack", a_defaults.packName);
					definition.folder = nodeJson->contains("folder") ?
						ParseCatalogFolder(nodeJson->at("folder"), "node '" + definition.id + "'") : a_defaults.folder;
					definition.library = a_defaults.library;
					definition.sourceKind = a_defaults.library ? CatalogSourceKind::kReferenceAnimation :
						CatalogSourceKind::kAuthoredScene;
					auto key = ToLower(definition.id);
					if (const auto found = a_out.find(key); found != a_out.end()) {
						a_problems.Push("[error] duplicate scene id '" + definition.id + "' in '" + fileName +
							"' (already from '" + found->second.sourceFile.filename().string() + "') — keeping the first",
							a_file, "duplicate-scene-id",
							"Rename this scene id or remove the duplicate; OSF keeps the first definition.", definition.id);
						REX::ERROR("[Registry] duplicate scene id '{}' in '{}' — keeping first from '{}'",
							definition.id, fileName, found->second.sourceFile.filename().string());
						continue;
					}
					if (a_budget.nodes >= kMaxNodesTotal ||
						stageCount > kMaxStagesTotal - a_budget.stages ||
						clipCount > kMaxClipsTotal - a_budget.clips) {
						a_problems.Push("[error] scene registry aggregate scene/node/stage/clip limit reached — remaining scenes skipped",
							a_file, "registry-limit",
							"Reduce the installed scene content below the registry limits, then reload packs.", definition.id);
						REX::ERROR("[Registry] aggregate scene/node/stage/clip limit reached — remaining scenes skipped");
						break;
					}
					REX::DEBUG("[Registry] loaded node '{}' from '{}'", definition.id, fileName);
					a_out.emplace(std::move(key), std::move(definition));
					++a_budget.nodes;
					a_budget.stages += stageCount;
					a_budget.clips += clipCount;
				} catch (const std::exception& e) {
					a_problems.Push("[error] '" + fileName + "': " + e.what(), a_file, "scene-invalid",
						"Fix the named scene field; only this scene was skipped.", authoredId);
					REX::ERROR("[Registry] skipping scene in '{}': {}", fileName, e.what());
				}
			}
		}

		void LoadOsfFile(
			const json&                               a_json,
			const std::filesystem::path&              a_file,
			std::unordered_map<std::string, NodeDef>& a_out,
			std::vector<ClipLibraryRegistration>&     a_clipLibrary,
			NodeLoadBudget&                           a_budget,
			ProblemSink&                              a_problems,
			const AnchorFormResolver&                 a_anchorResolver,
			std::vector<std::string>*                 a_skippedNodeIds = nullptr,
			std::uint32_t*                            a_skippedDeclaredNodes = nullptr)
		{
			const FileRejector reject{ a_file, a_problems };
			if (a_json.contains("schema") && a_json.at("schema").is_number_integer() && a_json.at("schema") == 1) {
				try {
					const auto                               converted = Legacy14::Convert(a_json);
					std::unordered_map<std::string, NodeDef> nodes;
					std::vector<std::string>                 childSkipped;
					LoadOsfFile(converted.document, a_file, nodes, a_clipLibrary, a_budget, a_problems,
						a_anchorResolver, &childSkipped, nullptr);
					if (a_skippedDeclaredNodes && !childSkipped.empty()) {
						std::unordered_set<std::string> skippedScenes;
						for (const auto& skippedId : childSkipped) {
							if (const auto it = converted.identities.find(ToLower(skippedId)); it != converted.identities.end()) {
								skippedScenes.insert(ToLower(it->second.scene));
							}
						}
						*a_skippedDeclaredNodes += static_cast<std::uint32_t>(skippedScenes.size());
					}
					for (auto& [key, node] : nodes) {
						if (const auto it = converted.identities.find(key); it != converted.identities.end()) {
							node.legacyScene = it->second.scene;
							node.legacyNode = it->second.local;
							node.legacyStages = it->second.stages;
							node.legacyUse = it->second.use;
							node.legacySingleNode = it->second.single;
							node.legacyStripActors = it->second.stripActors;
							if (it->second.synthetic) {
								for (auto& edge : node.edges) {
									if (edge.when == EdgeWhen::kAdvance) {
										edge.id.clear();
										edge.label.clear();
									}
								}
							}
						}
						if (!a_out.emplace(key, std::move(node)).second) {
							reject("duplicate legacy node '" + key + "'");
						}
					}
				} catch (const std::exception& e) {
					reject(std::string("legacy 1.4 conversion: ") + e.what());
				}
				return;
			}
			OsfFileDefaults defaults;
			if (!ParseOsfFileDefaults(a_json, a_file.filename().string(), reject, defaults)) {
				return;
			}

			OsfFileContents contents;
			if (!ParseOsfFileContents(a_json, a_file.filename().string(), reject, a_anchorResolver, contents) ||
				!AppendClipLibrary(a_json, a_file, defaults, a_budget, a_clipLibrary, reject)) {
				return;
			}
			std::vector<std::string> localSkipped;
			LoadOsfNodes(contents, defaults, a_file, a_out, a_budget, a_problems, a_anchorResolver,
				a_skippedNodeIds ? a_skippedNodeIds : (a_skippedDeclaredNodes ? &localSkipped : nullptr));
			if (a_skippedDeclaredNodes) {
				*a_skippedDeclaredNodes += static_cast<std::uint32_t>(localSkipped.size());
			}
		}

		void ResolveLegacyUses(
			std::unordered_map<std::string, NodeDef>& a_nodes,
			NodeLoadBudget&                           a_budget,
			ProblemSink&                              a_problems)
		{
			std::map<std::string, std::string> rejected;
			std::vector<std::string>           ordered;
			for (const auto& [id, node] : a_nodes) {
				if (!node.legacyUse.empty()) {
					ordered.push_back(id);
				}
			}
			std::sort(ordered.begin(), ordered.end());
			for (const auto& id : ordered) {
				auto& node = a_nodes.at(id);
				if (node.legacyUse.empty()) {
					continue;
				}
				const auto     found = a_nodes.find(ToLower(node.legacyUse));
				const NodeDef* target = found == a_nodes.end() ? nullptr : &found->second;
				if (!target || target->legacyScene.empty() || !target->legacySingleNode || !target->legacyUse.empty() ||
					target->stages.empty() || target->roles.size() != node.roles.size()) {
					rejected[id] = "use target must be a single inline legacy scene with the same cast size";
					continue;
				}
				std::size_t count = 0;
				for (const auto& stage : target->stages) {
					count += stage.clips.size();
				}
				if (target->stages.size() > kMaxStagesTotal - a_budget.stages || count > kMaxClipsTotal - a_budget.clips) {
					rejected[id] = "legacy use exceeds aggregate stage/clip limit";
					continue;
				}
				// Only the referenced timeline and playback role attributes were spliced by 1.4.
				node.stages = target->stages;
				if (node.loopMode == LoopMode::kTimeline) {
					node.stages.back().loops = 1;
				}
				node.species = target->species;
				for (std::size_t i = 0; i < node.roles.size(); ++i) {
					node.roles[i].offset = target->roles[i].offset;
					node.roles[i].preserveBones = target->roles[i].preserveBones;
					node.roles[i].mask = target->roles[i].mask;
					node.roles[i].poseMode = target->roles[i].poseMode;
					node.roles[i].poseWeight = target->roles[i].poseWeight;
				}
				a_budget.stages += target->stages.size();
				a_budget.clips += count;
			}
			for (const auto& [id, reason] : rejected) {
				const auto& node = a_nodes.at(id);
				a_problems.Push("[error] legacy scene '" + node.legacyScene + "' node '" + node.legacyNode + "': " + reason,
					node.sourceFile, "legacy-use-invalid", "Fix the referenced 1.4 scene.", node.id);
				REX::ERROR("[Registry] legacy node '{}' rejected: {}", node.id, reason);
				a_nodes.erase(id);
			}
		}

		// Validate the complete publication, including cross-file routes. A missing destination
		// rejects its source and every source that depends on it; cycles of valid nodes survive.
		void ValidateEdgeTargets(std::unordered_map<std::string, NodeDef>& a_nodes, ProblemSink& a_problems)
		{
			std::unordered_map<std::string, std::vector<std::string>> incoming;
			std::map<std::string, std::string>                        invalid;
			std::vector<std::string>                                  pending;
			for (const auto& [id, node] : a_nodes) {
				if (!node.legacyUse.empty()) {
					const auto target = ToLower(node.legacyUse);
					incoming[target].push_back(id);
					if (!a_nodes.contains(target) && invalid.try_emplace(id, node.legacyUse).second) {
						pending.push_back(id);
					}
				}
				for (const auto& edge : node.edges) {
					if (edge.to == "$end") {
						continue;
					}
					const auto target = ToLower(edge.to);
					incoming[target].push_back(id);
					if (!a_nodes.contains(target) && invalid.try_emplace(id, edge.to).second) {
						pending.push_back(id);
					}
				}
			}
			std::sort(pending.begin(), pending.end());
			for (auto& [id, sources] : incoming) {
				std::sort(sources.begin(), sources.end());
			}
			for (size_t i = 0; i < pending.size(); ++i) {
				const auto failed = pending[i];
				for (const auto& source : incoming[failed]) {
					if (invalid.try_emplace(source, a_nodes.at(failed).id).second) {
						pending.push_back(source);
					}
				}
			}
			for (const auto& [id, target] : invalid) {
				const auto& node = a_nodes.at(id);
				a_problems.Push("[error] node '" + node.id + "': edge targets missing or rejected node '" + target + "'",
					node.sourceFile, "unknown-node-reference", "Fix the edge destination or install its node definition.", node.id);
				REX::ERROR("[Registry] node '{}' rejected: unavailable edge destination '{}'", node.id, target);
				a_nodes.erase(id);
			}
		}

		// Attaches import problems to their owning file record, or a single trailing empty-path cross-file bucket.
		void BucketImportProblems(
			const std::vector<std::string>&                     a_errors,
			const std::vector<PendingImportProblem>&            a_pending,
			std::vector<ContentFileStats>&                      a_files,
			const std::unordered_map<std::string, std::size_t>& a_fileIndex)
		{
			for (std::size_t i = 0; i < a_errors.size() && i < a_pending.size(); ++i) {
				const auto& p = a_pending[i];
				const auto  it = a_fileIndex.find(p.owner.string());
				if (it == a_fileIndex.end() && (a_files.empty() || !a_files.back().path.empty())) {
					a_files.emplace_back();
				}
				auto& target = it != a_fileIndex.end() ? a_files[it->second] : a_files.back();
				(p.warning ? target.warnings : target.errors) += 1;
				target.problems.push_back(ContentImportProblem{
					p.warning, p.code, a_errors[i], p.hint, p.node, p.role, p.clip
				});
			}
		}

		// A per-clip offset overrides the role's placement; every stage's clip count must equal a_actorCount.
		std::optional<Animation::PlaybackPlan> BuildPlanFromStages(
			const std::string&            a_id,
			const std::vector<SceneRole>& a_roles,
			const std::vector<StageDef>&  a_stages,
			size_t                        a_actorCount)
		{
			if (a_stages.empty()) {
				return std::nullopt;
			}
			if (a_roles.size() != a_actorCount) {
				REX::WARN("[Registry] '{}' needs {} role(s), got {}", a_id, a_roles.size(), a_actorCount);
				return std::nullopt;
			}
			Animation::PlaybackPlan plan;
			plan.animId = a_id;
			plan.preserveBones.reserve(a_roles.size());
			plan.poseModes.reserve(a_roles.size());
			plan.poseWeights.reserve(a_roles.size());
			plan.masks.reserve(a_roles.size());
			plan.skeletonTargets.reserve(a_roles.size());
			plan.roleNames.reserve(a_roles.size());
			for (const auto& role : a_roles) {
				plan.preserveBones.push_back(role.preserveBones);
				plan.poseModes.push_back(role.poseMode);
				plan.poseWeights.push_back(role.poseWeight);
				plan.masks.push_back(role.mask);
				plan.skeletonTargets.push_back(role.skeleton);
				plan.roleNames.push_back(role.name);
			}
			plan.stages.reserve(a_stages.size());
			for (const auto& sd : a_stages) {
				if (sd.clips.size() != a_actorCount) {
					REX::WARN("[Registry] '{}' stage has {} clip(s) but {} role(s)", a_id, sd.clips.size(), a_actorCount);
					return std::nullopt;
				}
				Animation::PlaybackPlan::Segment stage;
				stage.timer = sd.timer;
				stage.loops = sd.loops;
				stage.hold = sd.hold;
				stage.contactAlignment = sd.contactAlignment;
				stage.handContact = sd.handContact;
				for (size_t a = 0; a < a_actorCount; ++a) {
					const auto& clip = sd.clips[a];
					stage.files.push_back(clip.file);
					stage.animIds.push_back(clip.animId);
					stage.placements.push_back(clip.offset.value_or(a_roles[a].offset));
					stage.masks.push_back(clip.mask.value_or(a_roles[a].mask));
					stage.preserveBones.push_back(clip.preserveBones.value_or(a_roles[a].preserveBones));
				}
				plan.stages.push_back(std::move(stage));
			}
			return plan;
		}
	}

	RoleGender ParseRoleGender(std::string_view a_str)
	{
		const auto s = ToLower(a_str);
		if (s == "male" || s == "m") {
			return RoleGender::kMale;
		}
		if (s == "female" || s == "f") {
			return RoleGender::kFemale;
		}
		return RoleGender::kAny;
	}

	std::optional<CameraState> ParseCameraState(std::string_view a_state)
	{
		const auto state = ToLower(a_state);
		if (state == "none") return CameraState::kNone;
		if (state == "thirdperson_hold") return CameraState::kThirdPersonHold;
		if (state == "freefly") return CameraState::kFreeFly;
		if (state == "vanity_orbit") return CameraState::kVanityOrbit;
		if (state == "scene_orbit") return CameraState::kSceneOrbit;
		return std::nullopt;
	}

	std::string_view CameraStateName(CameraState a_state)
	{
		switch (a_state) {
		case CameraState::kNone: return "none";
		case CameraState::kThirdPersonHold: return "thirdperson_hold";
		case CameraState::kFreeFly: return "freefly";
		case CameraState::kVanityOrbit: return "vanity_orbit";
		case CameraState::kSceneOrbit: return "scene_orbit";
		}
		return "none";
	}

	ContentRegistry& ContentRegistry::GetSingleton()
	{
		static ContentRegistry singleton;
		return singleton;
	}

	void ContentRegistry::LoadAll(const AnchorFormResolver& a_anchorResolver)
	{
		OSF_PROFILE_SCOPE("Registry.LoadAll");
		const AnchorFormResolver resolver = a_anchorResolver ? a_anchorResolver : AnchorFormResolver{ DefaultResolveAnchorForm };
		std::unordered_map<std::string, NodeDef>     loaded;
		std::vector<std::string>                     errors;
		std::vector<PendingImportProblem>            pendingProblems;
		ProblemSink                                  problems{ errors, pendingProblems };
		std::vector<ClipLibraryRegistration>         clipLibrary;
		std::vector<ContentFileStats>                fileStats;
		std::unordered_map<std::string, std::size_t> fileIndex;  // full source path -> fileStats index
		ClipInstalledCache                           clipCache;
		NodeLoadBudget                               loadBudget;

		auto ensureFileStats = [&](const Util::RegistryJsonSource& a_source) -> ContentFileStats& {
			if (const auto found = fileIndex.find(a_source.file.string()); found != fileIndex.end()) {
				return fileStats[found->second];
			}
			auto& stats = fileStats.emplace_back();
			fileIndex.emplace(a_source.file.string(), fileStats.size() - 1);
			stats.file = a_source.file.filename().string();
			const auto relative = a_source.file.lexically_relative(a_source.root);
			stats.path = relative.empty() ? stats.file : relative.generic_string();
			stats.bytes = a_source.bytes;
			return stats;
		};

		Util::ForEachRegistryJson(".osf.json",
			[](std::string_view a_input) {
				OSF_PROFILE_SCOPE("Registry.LoadAll.ParseJson");
				return nlohmann::json::parse(a_input, nullptr, true, true);
			},
			[&](const Util::RegistryJsonSource& a_source, const nlohmann::json& a_json) {
				OSF_PROFILE_SCOPE("Registry.LoadAll.File");
				auto& stats = ensureFileStats(a_source);
				if (const auto scenes = a_json.find(a_json.value("schema", 0) == 1 ? "scenes" : "nodes"); scenes != a_json.end() && scenes->is_array()) {
					stats.declaredNodes = static_cast<std::uint32_t>(scenes->size());
				} else if (a_json.contains("id")) {
					stats.declaredNodes = 1;
				}
				// Keep lenient header metadata even when every declared scene is later rejected.
				if (const auto schema = a_json.find("schema"); schema != a_json.end() && schema->is_number_integer()) {
					stats.schema = schema->get<std::int64_t>();
				}
				if (const auto pack = a_json.find("pack"); pack != a_json.end() && pack->is_string()) {
					stats.pack = pack->get<std::string>();
				}
				if (const auto section = a_json.find("section"); section != a_json.end() && section->is_string()) {
					stats.library = ToLower(section->get<std::string>()) == "library";
				}
				std::uint32_t skippedOptional = 0;
				LoadOsfFile(a_json, a_source.file, loaded, clipLibrary, loadBudget, problems, resolver, nullptr, &skippedOptional);
				if (skippedOptional > 0) {
					stats.declaredNodes = stats.declaredNodes > skippedOptional ? stats.declaredNodes - skippedOptional : 0;
				}
				stats.parseMs = std::chrono::duration<float, std::milli>(
					std::chrono::steady_clock::now() - a_source.begun).count();
			},
			[&](Util::RegistryJsonProblemKind a_kind, const Util::RegistryJsonSource* a_source,
				const std::string& a_message) {
				if (a_kind != Util::RegistryJsonProblemKind::kFile || !a_source) {
					problems.Push("[error] scene discovery: " + a_message, {}, "discovery-failed",
						"Restore access to the named Data/OSF path, then reload packs.");
					if (a_kind == Util::RegistryJsonProblemKind::kGameDirectory) {
						REX::ERROR("[Registry] {}", a_message);
					} else {
						REX::ERROR("[Registry] discovery: {}", a_message);
					}
					return;
				}
				auto& stats = ensureFileStats(*a_source);
				const bool unknown = a_message == "unknown exception";
				const std::string detail = unknown
					? "parse failed with an unknown exception"
					: "parse failed: " + a_message;
				problems.Push("[error] '" + stats.file + "': " + detail, a_source->file,
					"parse-failed", unknown ? "Validate this file as JSON, then reload packs."
					                        : "Fix the JSON syntax near the reported byte or field, then reload packs.");
				if (unknown) {
					REX::ERROR("[Registry] failed to parse '{}' with an unknown exception", stats.file);
				} else {
					REX::ERROR("[Registry] failed to parse '{}': {}", stats.file, a_message);
				}
				stats.parseMs = std::chrono::duration<float, std::milli>(
					std::chrono::steady_clock::now() - a_source->begun).count();
			});

		ResolveLegacyUses(loaded, loadBudget, problems);

		{
			// One installed probe (BSResource opens) per distinct clip spec.
			OSF_PROFILE_SCOPE("Registry.LoadAll.SweepClips");
			SweepClipAvailability(loaded, problems, clipCache);
		}
		std::map<std::string, std::uint32_t> clipEntriesByFile;
		const auto clipEntryCount = OSF_PROFILE_CALL("Registry.LoadAll.ClipEntries",
			AddRegisteredClipEntries(loaded, clipLibrary, problems, clipEntriesByFile, clipCache));
		for (const auto& [path, count] : clipEntriesByFile) {
			if (const auto it = fileIndex.find(path); it != fileIndex.end()) {
				fileStats[it->second].clipEntries = count;
			}
		}

		const auto fileCount = fileStats.size();  // before the cross-file bucket, which is not a file
		BucketImportProblems(errors, pendingProblems, fileStats, fileIndex);

		auto next = std::make_shared<ContentRegistrySnapshot>();
		next->nodes = std::move(loaded);
		next->loadErrors = std::move(errors);
		next->files = std::move(fileStats);
		// Retain per-clip availability as source metadata, including installed clips in a
		// partially unavailable scene. Catalog reads and provider callbacks perform no IO.
		for (const auto& [id, def] : next->nodes) {
			for (const auto& stage : def.stages) {
				for (const auto& clip : stage.clips) {
					if (!clipCache.contains(clip.file)) {
						clipCache.emplace(clip.file, ClipSpecInstalled(clip.file));
					}
				}
			}
		}
		next->clipAvailability = std::move(clipCache);
		{
			OSF_PROFILE_SCOPE("Registry.LoadAll.Publish");
			std::lock_guard lock(providerMutex);
			baseFileIndex = std::move(fileIndex);
			baseSnapshot = std::move(next);
			PublishProviders();
		}
		const auto published = ReadSnapshot();
		REX::INFO("[Registry] {} node(s) loaded from {} file(s), {} clip entr{}, {} problem(s)",
			published->authoredNodeCount, fileCount, clipEntryCount, clipEntryCount == 1 ? "y" : "ies", published->loadErrors.size());
	}

	void ContentRegistry::FinalizePublication(ContentRegistrySnapshot& a_next)
	{
		// Providers see immutable base candidates. Validate only once their output is present,
		// so registration/removal can restore/reject routes without reparsing or clip IO.
		std::vector<std::string>          errors;
		std::vector<PendingImportProblem> pending;
		ProblemSink                       problems{ errors, pending };
		ValidateEdgeTargets(a_next.nodes, problems);
		for (auto& stats : a_next.files) {
			stats.hidden = stats.unlisted = stats.anchored = stats.nodes = stats.stages = 0;
			stats.roles = stats.clips = stats.cues = stats.actions = stats.sounds = stats.cameras = 0;
		}
		AccumulateFileStats(a_next.nodes, a_next.clipAvailability, a_next.files, baseFileIndex);
		a_next.authoredNodeCount = 0;
		for (auto& stats : a_next.files) {
			stats.rejectedNodes = stats.declaredNodes > stats.nodes ? stats.declaredNodes - stats.nodes : 0;
			a_next.authoredNodeCount += stats.nodes;
		}
		BucketImportProblems(errors, pending, a_next.files, baseFileIndex);
		a_next.loadErrors.insert(a_next.loadErrors.end(), errors.begin(), errors.end());
		std::sort(a_next.files.begin(), a_next.files.end(), [](const auto& lhs, const auto& rhs) {
			if (lhs.path.empty() != rhs.path.empty()) return !lhs.path.empty();
			return lhs.path < rhs.path;
		});
	}

	NodeRef ContentRegistry::Find(std::string_view a_id, const NodeRef& a_publication) const
	{
		NodeRef out;
		out.owner = a_publication.owner ? a_publication.owner : snapshot.load(std::memory_order_acquire);
		const auto it = out.owner->nodes.find(ToLower(std::string(a_id)));
		if (it != out.owner->nodes.end()) {
			out.value = &it->second;
		}
		return out;
	}

	NodeRef ContentRegistry::ResolveLoopGlobals(const NodeRef& a_def, const GlobalReader& a_readGlobal) const
	{
		if (!a_def) {
			return {};
		}
		const bool hasGlobals = !a_def->loopGlobal.empty() || std::ranges::any_of(a_def->stages,
			[](const auto& stage) { return !stage.loopGlobal.empty(); });
		if (!hasGlobals) {
			return a_def;
		}

		std::unordered_map<std::string, std::optional<std::int32_t>> values;
		const auto resolve = [&](std::int32_t fallback, const std::string& ref) {
			if (ref.empty()) {
				return fallback;
			}
			auto [it, fresh] = values.try_emplace(ToLower(ref));
			if (fresh) {
				std::optional<float> value;
				if (a_readGlobal) {
					value = a_readGlobal(ref);
				} else if (const auto* global = Util::ResolveFormRef<RE::TESGlobal>(ref)) {
					value = global->GetValue();
				}
				if (value && std::isfinite(*value) && *value >= 0 &&
					static_cast<double>(*value) <= std::numeric_limits<std::int32_t>::max() && std::trunc(*value) == *value) {
					it->second = static_cast<std::int32_t>(*value);
				} else {
					REX::DEBUG("[Scene] '{}' loop global '{}' unavailable or not a valid count; using authored defaults", a_def->id, ref);
				}
			}
			return it->second.value_or(fallback);
		};
		// Timing values belong to this admission. Edges still resolve in the same immutable publication.
		auto resolved = std::make_shared<NodeDef>(*a_def);
		if (!resolved->loopGlobal.empty()) {
			resolved->loopCount = resolve(resolved->loopCount, resolved->loopGlobal);
			resolved->loopMode = resolved->loopCount == 0 ? LoopMode::kHold : LoopMode::kCount;
			resolved->loopGlobal.clear();
		}
		for (auto& stage : resolved->stages) {
			stage.loops = resolve(stage.loops, stage.loopGlobal);
			stage.loopGlobal.clear();
		}
		NodeRef out;
		out.owner = a_def.owner;
		out.resolved = std::move(resolved);
		out.value = out.resolved.get();
		return out;
	}

	std::optional<Animation::PlaybackPlan> ContentRegistry::BuildNodePlan(const NodeRef& a_def, size_t a_actorCount) const
	{
		if (!a_def) {
			return std::nullopt;
		}
		auto plan = BuildPlanFromStages(a_def->id, a_def->roles, a_def->stages, a_actorCount);
		if (plan) {
			plan->SetWorldPlacementMode(a_def->worldPlacement);
		}
		return plan;
	}

	void ContentRegistry::ForEachDef(const std::function<void(const NodeDef&)>& a_fn) const
	{
		const auto current = snapshot.load(std::memory_order_acquire);
		for (const auto& [key, def] : current->nodes) {
			a_fn(def);
		}
	}

	size_t ContentRegistry::Size() const
	{
		return snapshot.load(std::memory_order_acquire)->authoredNodeCount;
	}

	std::vector<std::string> ContentRegistry::LoadErrors() const
	{
		return snapshot.load(std::memory_order_acquire)->loadErrors;
	}

	std::vector<ContentFileStats> ContentRegistry::FileStats() const
	{
		return snapshot.load(std::memory_order_acquire)->files;
	}

	std::vector<std::string> ContentRegistry::MissingClipRefs() const
	{
		// The snapshot already holds the load-time BSResource-aware probe for every clip (the same view the
		// catalog and matchmaking use); probe only clips it doesn't know.
		const auto current = snapshot.load(std::memory_order_acquire);
		std::unordered_map<std::string, bool> cache;
		const auto installed = [&cache, &current](const std::string& a_file) {
			if (const auto known = current->clipAvailability.find(a_file); known != current->clipAvailability.end()) {
				return known->second;
			}
			auto [it, fresh] = cache.try_emplace(a_file, false);
			if (fresh) {
				it->second = ClipSpecInstalled(a_file);
			}
			return it->second;
		};

		std::vector<std::string> out;
		for (const auto& [key, def] : current->nodes) {
			for (const auto& stage : def.stages) {
				for (const auto& clip : stage.clips) {
					if (!installed(clip.file)) {
						out.push_back("node '" + def.id + "': missing clip '" + clip.file +
							(clip.animId.empty() ? "" : (":" + clip.animId)) + "'");
					}
				}
			}
		}
		return out;
	}
}
