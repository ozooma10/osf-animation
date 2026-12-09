#include "API/EngineServices.h"
#include "Profiling/Profile.h"
#include "API/ActorStateAPI.h"
#include "API/CatalogBuilder.h"
#include "API/CatalogJson.h"
#include "API/ClipProviderBridge.h"
#include "API/EngineServiceState.h"
#include "API/OSFEngineAPI.h"
#include "API/PreparationAPI.h"
#include "API/SceneQuery.h"
#include "ActorState/Service.h"
#include "Animation/GraphManager.h"
#include "Animation/GraphManagerClipLoad.h"
#include "Audio/SoundService.h"
#include "Camera/CameraService.h"
#include "Input/InputService.h"
#include "Matchmaking/Matchmaker.h"
#include "Packs/PackReload.h"
#include "Props/PropTypes.h"
#include "Registry/ContentRegistry.h"
#include "Scene/AnchorResolve.h"
#include "Scene/FacePerformance.h"
#include "Scene/SceneRuntime.h"
#include "Serialization/AFImport.h"
#include "Serialization/ClipDurationProbe.h"
#include "Serialization/ClipDurations.h"
#include "Serialization/ClipPoseProbe.h"
#include "Serialization/GLTFImport.h"
#include "Util/Ba2.h"
#include "Util/ClipPath.h"
#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/Species.h"
#include "Util/StringUtil.h"

namespace OSF::API::EngineServices
{
	namespace
	{
		static_assert(ControlAdvance == static_cast<std::uint32_t>(Input::Capability::kAdvance));
		static_assert(ControlNavigate == static_cast<std::uint32_t>(Input::Capability::kNavigate));
		static_assert(ControlSpeed == static_cast<std::uint32_t>(Input::Capability::kSpeed));
		static_assert(ControlAlign == static_cast<std::uint32_t>(Input::Capability::kAlign));
		static_assert(ControlFreecam == static_cast<std::uint32_t>(Input::Capability::kFreecam));
		static_assert(ControlEnd == static_cast<std::uint32_t>(Input::Capability::kEnd));
		static_assert(ControlAll == Input::kAllCapabilities);
		static_assert(TerminationCompleted == static_cast<std::int32_t>(Scene::SceneRuntime::TerminationCause::kCompleted));
		static_assert(TerminationCancelled == static_cast<std::int32_t>(Scene::SceneRuntime::TerminationCause::kCancelled));
		static_assert(TerminationInterrupted == static_cast<std::int32_t>(Scene::SceneRuntime::TerminationCause::kInterrupted));

		EngineServiceState g_state;
		using json = nlohmann::json;
		bool Send(const json& value, TextCallback callback, void* context)
		{
			OSF_PROFILE_SCOPE("API.Send");
			if (!callback) return false;
			const auto text = value.dump(-1, ' ', false, json::error_handler_t::replace);
			OSF_PROFILE_GAUGE("API.Send.Bytes", text.size());
			callback(text.c_str(), context);
			return true;
		}
		bool ReadCatalog(TextCallback callback, void* context)
		{
			OSF_PROFILE_SCOPE("API.ReadCatalog");
			if (!callback) return false;
			try {
				// Metadata only. Pin the registry for the whole build;
				// CatalogBuilder's only shared mutable input is the locked duration store.
				const auto registry = Registry::ContentRegistry::GetSingleton().ReadSnapshot();
				std::error_code ec;
				auto root = std::filesystem::current_path(ec);
				if (ec) root.clear();
				else root /= "Data/OSF";
				const auto catalog = CatalogBuilder::Build(*registry, root);
				const auto text = CatalogJson::Serialize(catalog);
				OSF_PROFILE_GAUGE("API.ReadCatalog.Bytes", text.size());
				{
					OSF_PROFILE_SCOPE("API.CatalogCallback");
					callback(text.c_str(), context);
				}
				return true;
			} catch (...) { REX::ERROR("[API] Could not read catalog metadata"); return false; }
		}
		using Matches = std::vector<std::string>;
		bool SendMatches(const Matches& ids, MatchesCallback callback, void* context)
		{
			std::vector<const char*> view;
			view.reserve(ids.size());
			for (const auto& id : ids) view.push_back(id.c_str());
			callback(view.data(), static_cast<std::uint32_t>(view.size()), context);
			return true;
		}
		template<class SendResult>
		bool MatchCast(RE::Actor* const* actors, std::uint32_t count, SendResult sendResult)
		{
			OSF_PROFILE_SCOPE("API.MatchCast");
			if (!actors || count == 0 || count > 32) return false;
			for (std::uint32_t i=0; i<count; ++i) {
				if (!actors[i]) return false;
				for (std::uint32_t j=0; j<i; ++j) if (actors[i] == actors[j]) return false;
			}
			try {
				Matches ids;
				Registry::ContentRegistry::GetSingleton().ForEachDef([&](const Registry::NodeDef& d) {
					if (!d.clipsAvailable || CatalogBuilder::ActorCount(d) != count) return;
					for (std::size_t i=0; i<d.roles.size(); ++i) if (!Matchmaking::RoleAccepts(d.roles[i], actors[i])) return;
					ids.push_back(d.id);
				});
				return sendResult(ids);
			} catch (...) { return false; }
		}
		template<class SendResult>
		bool MatchAnchor(RE::TESObjectREFR* ref, SendResult sendResult)
		{
			OSF_PROFILE_SCOPE("API.MatchAnchor");
			if (!ref) return false;
			try {
				Matches ids;
				Matchmaking::AnchorMatchCache cache(ref);
				Registry::ContentRegistry::GetSingleton().ForEachDef([&](const Registry::NodeDef& d) {
					if (d.clipsAvailable && d.RequiresAnchor() && cache.Accepts(d)) ids.push_back(d.id);
				});
				return sendResult(ids);
			} catch (...) { return false; }
		}
		bool ReadActiveScenes(TextCallback callback, void* context)
		{
			OSF_PROFILE_SCOPE("API.ReadActiveScenes");
			try {
				json scenes=json::array();
				auto& rt=Scene::SceneRuntime::GetSingleton();
				for (const auto& s : rt.ListScenes()) {
					json participants=json::array();
					for (auto* actor : s.participants) if (actor) participants.push_back(actor->GetFormID());
					json value={{"handle",s.handle},{"node",s.node},{"stage",rt.GetStage(s.handle)},{"participants",participants},
						{"playing",s.playbackId != 0},{"canAdvance",false}};
					if (s.playbackId && !s.participants.empty()) {
						if (const auto p=Animation::GraphManager::GetSingleton().GetScenePlayback(s.participants.front(), s.playbackId)) {
							value["segment"]=p->stage;
							value["canAdvance"]=rt.CanAdvanceToNext(s.handle, s.playbackId, p->stage, p->stageCount);
							value["time"]=p->time; value["duration"]=p->duration; value["speed"]=p->speed;
						}
					}
					scenes.push_back(std::move(value));
				}
				return Send(scenes,callback,context);
			} catch (...) { return false; }
		}
		bool ReadClipDurations(TextCallback callback, void* context)
		{
			try { return Send(Serialization::ClipDurations::Snapshot(), callback, context); }
			catch (...) { return false; }
		}
		bool ProbeClipDuration(const char* file, const char* animId, const ClipProbeResult* previous, ClipProbeResult* result)
		{
			if (!file || !*file || !result || result->size < sizeof(ClipProbeResult) ||
				(previous && previous->size < sizeof(ClipProbeResult))) return false;
			try { *result = Serialization::ClipDurationProbe::Probe(file, animId ? animId : "", previous); return true; }
			catch (...) { return false; }
		}
		bool ParseTransitionOptions(const OSFTransitionOptions* opts, Scene::SceneRuntime::ReplaceOptions& out)
		{
			if (!opts) return true;
			if (opts->size < sizeof(OSFTransitionOptions)) return false;
			out.anchor = opts->anchor;
			out.stage = opts->stage;
			out.covered = opts->covered;
			if (opts->hasHeading) {
				if (!std::isfinite(opts->headingRad)) return false;
				out.headingRad = opts->headingRad;
			}
			if (!std::isfinite(opts->blendIn)) return false;
			if (opts->blendIn >= 0.0f) out.blendIn = opts->blendIn;
			if (!std::isfinite(opts->startTime) || opts->startTime < 0.0f) return false;
			out.startTime = opts->startTime;
			if (opts->autoAdvanceMode == 0) out.autoAdvance = false;
			else if (opts->autoAdvanceMode == 1) out.autoAdvance = true;
			return true;
		}
		bool ProbeClipPose(const char* file, const char* animId, float timeSec, const char* boneName, ClipPoseProbeResult* result)
		{
			if (!file || !*file || !std::isfinite(timeSec) || !result || result->size < sizeof(ClipPoseProbeResult))
				return false;
			try {
				ClipPoseProbeResult out{};
				const std::string_view animView = animId ? animId : "";
				const auto spec = Util::ResolveClipSpec(std::filesystem::path{ file });
				std::shared_ptr<const Animation::OzzSkeleton> skeleton;
				std::shared_ptr<const Animation::OzzAnimation> anim;
				bool found = false;

				if (Util::NativeMainThreadQueue::IsDraining()) {
					auto loaded = Animation::GraphManagerClipLoad::Load(spec, animView);
					if (loaded.ok && loaded.skeleton && loaded.anim) {
						found = true;
						skeleton = std::move(loaded.skeleton);
						anim = std::move(loaded.anim);
					} else if (!loaded.source.empty()) {
						found = true;
					}
				} else {
					const bool isAf = Util::ToLower(std::filesystem::path{ file }.extension().string()) == ".af";
					const auto makeRigProvider = [](std::string_view animPath) -> std::pair<std::string, Serialization::AFImport::RigBytesProvider> {
						const std::string species = Util::SpeciesFromAnimPath(animPath);
						if (!species.empty() && species != "human" && Util::IsKnownSpecies(species)) {
							if (std::string rigRes = Util::RigResourcePathFromAnimPath(animPath); !rigRes.empty()) {
								return { rigRes, [rigRes]() {
									if (auto b = Util::Ba2::ReadGameFile(rigRes)) return b;
									return Util::Ba2::ReadGameFile("meshes\\actors\\human\\characterassets\\skeleton.rig");
								} };
							}
						}
						return { "human-skeleton", []() {
							return Util::Ba2::ReadGameFile("meshes\\actors\\human\\characterassets\\skeleton.rig");
						} };
					};
					for (const auto& cand : spec.candidates) {
						if (!cand.resource) {
							std::error_code ec;
							if (!std::filesystem::is_regular_file(cand.filePath, ec)) continue;
							found = true;
							if (isAf) {
								const auto [rigKey, rigProv] = makeRigProvider(cand.filePath.string());
								auto r = Serialization::AFImport::LoadAnimation(cand.filePath, rigKey, rigProv);
								if (r.error == Serialization::AFError::kSuccess) {
									skeleton = std::move(r.skeleton);
									anim = std::move(r.anim);
								}
							} else {
								auto r = Serialization::GLTFImport::LoadAnimation(cand.filePath, animView);
								if (r.error == Serialization::GLTFError::kSuccess) {
									skeleton = std::move(r.skeleton);
									anim = std::move(r.anim);
								}
							}
							break;
						}
					}
					if (!found && !isAf) {
						for (const auto& cand : spec.candidates) {
							if (!cand.resource) continue;
							if (auto cached = Serialization::GLTFImport::TryCached(cand.resourcePath, animView)) {
								found = true;
								if (cached->error == Serialization::GLTFError::kSuccess) {
									skeleton = std::move(cached->skeleton);
									anim = std::move(cached->anim);
								}
								break;
							}
						}
					}
					if (!found && isAf) {
						for (const auto& cand : spec.candidates) {
							if (!cand.resource) continue;
							const auto [rigKey, rigProv] = makeRigProvider(cand.resourcePath);
							if (auto cached = Serialization::AFImport::TryCached(cand.resourcePath, rigKey)) {
								found = true;
								if (cached->error == Serialization::AFError::kSuccess) {
									skeleton = std::move(cached->skeleton);
									anim = std::move(cached->anim);
								}
								break;
							}
							if (auto bytes = Util::Ba2::ReadGameFile(cand.resourcePath, "Starfield - Animations.ba2")) {
								found = true;
								auto r = Serialization::AFImport::LoadAnimation(cand.resourcePath, *bytes, rigKey, rigProv);
								if (r.error == Serialization::AFError::kSuccess) {
									skeleton = std::move(r.skeleton);
									anim = std::move(r.anim);
								}
								break;
							}
						}
					}
				}

				if (!found) {
					out.status = ClipPoseStatus::Missing;
				} else if (!skeleton || !anim) {
					out.status = ClipPoseStatus::Unprobeable;
				} else {
					const auto sampled = Serialization::ClipPoseProbe::Sample(*skeleton, *anim, timeSec, boneName ? boneName : "");
					if (sampled.valid) {
						out.status = ClipPoseStatus::Available;
						out.duration = sampled.duration;
						std::copy_n(sampled.position.data(), 3, out.position);
						std::copy_n(sampled.rotation.data(), 4, out.rotation);
						out.heading = sampled.heading;
						out.hasPelvis = sampled.hasPelvis ? 1u : 0u;
					} else {
						out.status = ClipPoseStatus::Unprobeable;
					}
				}
				*result = out;
				return true;
			} catch (...) { return false; }
		}
		bool AttachSceneProp(std::int32_t handle, const ScenePropRequest* request)
		{
			if (!Util::NativeMainThreadQueue::IsDraining() || !request ||
				request->size < sizeof(ScenePropRequest) ||
				!request->id || !*request->id || !request->actor ||
				!request->targetNode || !*request->targetNode ||
				request->skeleton > 2 || request->equippedArmorKeywordCount > 32 ||
				(request->equippedArmorKeywordCount > 0 && !request->equippedArmorKeywords)) {
				return false;
			}
			try {
				Props::Source source;
				if (request->sourceObject) {
					source.kind = Props::SourceKind::kObject;
					source.object = request->sourceObject;
				} else if (request->sourceForm && *request->sourceForm) {
					source.kind = Props::SourceKind::kForm;
					source.form = request->sourceForm;
				} else if (request->equippedArmorKeywordCount > 0) {
					source.kind = Props::SourceKind::kEquippedArmor;
					source.keywords.reserve(request->equippedArmorKeywordCount);
					for (std::uint32_t i = 0; i < request->equippedArmorKeywordCount; ++i) {
						if (!request->equippedArmorKeywords[i] || !*request->equippedArmorKeywords[i]) return false;
						source.keywords.emplace_back(request->equippedArmorKeywords[i]);
					}
				}
				Props::Attachment attachment;
				attachment.targetNode = request->targetNode;
				std::copy_n(request->position, 3, attachment.position.data());
				std::copy_n(request->rotation, 3, attachment.rotation.data());
				attachment.scale = request->scale;

				std::optional<Animation::SkeletonTarget> skel;
				if (request->skeleton == 1) skel = Animation::SkeletonTarget::kThirdPerson;
				else if (request->skeleton == 2) skel = Animation::SkeletonTarget::kFirstPerson;
				return Scene::SceneRuntime::GetSingleton().AttachSceneProp(
					handle, request->id, request->actor, source, attachment, skel);
			} catch (...) { return false; }
		}
		bool RegisterClipProvider(const char* owner, ClipSceneProvider provider, void* context)
		{
			if (!owner || !provider) return false;
			try {
				const bool registered = Registry::ContentRegistry::GetSingleton().RegisterClipProvider(owner,
					[provider, context](const Registry::ContentRegistrySnapshot& source) {
						return ClipProviderBridge::Invoke(source, provider, context);
					});
				if (registered) CatalogChanged();
				return registered;
			} catch (...) { return false; }
		}
		const OSFEngineAPI g_api{ sizeof(OSFEngineAPI), kOSFEngineAPIVersion, [](FrameCallback callback, void* context) -> bool { return g_state.Post(callback, context); },
			[](EngineCallback callback, void* context) -> std::uint64_t {
				if (!callback)
					return 0;
				try {
					return g_state.Subscribe([=](std::uint32_t event) { callback(static_cast<EngineEvent>(event), context); });
				} catch (...) {
					return 0;
				}
			},
			[](std::uint64_t token) { return g_state.Unsubscribe(token); }, &ReadCatalog, &ReadClipDurations, &ProbeClipDuration, &Content::ReloadAll,
			[](RE::Actor* const* cast, std::uint32_t count, TextCallback cb, void* ctx) {
				return cb && MatchCast(cast, count, [&](const Matches& ids) { return Send(ids, cb, ctx); });
			},
			[](RE::TESObjectREFR* ref, TextCallback cb, void* ctx) {
				return cb && MatchAnchor(ref, [&](const Matches& ids) { return Send(ids, cb, ctx); });
			}, &ReadActiveScenes,
			[](std::int32_t handle) {
				auto& rt = Scene::SceneRuntime::GetSingleton();
				if (rt.GetParticipants(handle).empty())
					return false;
				rt.SetSingleStage(handle);
				return true;
			},
			[](std::int32_t handle, float speed) {
				if (!std::isfinite(speed) || speed < 0)
					return false;
				return Scene::SceneRuntime::GetSingleton().SetSpeed(handle, speed);
			},
			[](std::int32_t handle) { return Scene::SceneRuntime::GetSingleton().GetSpeed(handle); },
			[](RE::Actor* actor, TextCallback callback, void* context) {
				try {
					return actor && Send(json{ { "species", Util::ActorSpecies(actor) }, { "gender", Matchmaking::ActorGenderTag(actor) } }, callback, context);
				} catch (...) {
					return false;
				}
			},
			[](RE::TESObjectREFR* ref, float* position, float* heading) {
				if (!position || !heading)
					return false;
				const auto anchor=Scene::MakeAnchorAt(ref, std::nullopt);
				if (!anchor.set)
					return false;
				position[0]=anchor.pos.x;
				position[1] = anchor.pos.y;
				position[2] = anchor.pos.z;
				*heading = anchor.heading;
				return true;
			},
			[](RE::TESObjectREFR* ref, const float* position, float* snapped) {
				if (!ref || !position || !snapped || !std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]))
					return false;
				const auto result = Scene::SnapWorldPosition(ref, {position[0], position[1], position[2]});
				if (!result)
					return false;
				snapped[0]=result->x;
				snapped[1] = result->y;
				snapped[2] = result->z;
				return true;
			},
			[](const std::uint32_t* ids, std::uint32_t count) {
				if (count > 32 || (count && !ids))
					return false;
				return Camera::CameraService::GetSingleton().AcquireInspectionOrbit(count ? std::vector<std::uint32_t>(ids,ids+count) : std::vector<std::uint32_t>{});
			},
			[] { Camera::CameraService::GetSingleton().ReleaseInspectionOrbit(); },
			[](float* position, float* forward) {
				if (!position || !forward)
					return false;
				float p[3], f[3];
				if (!Camera::CameraService::GetSingleton().SceneOrbitPose(p,f))
					return false;
				std::copy_n(p,3,position);
				std::copy_n(f, 3, forward);
				return true;
			},
			[] { Camera::CameraService::GetSingleton().KickToThirdPerson(); }, [](std::uint32_t flags) { Input::InputService::GetSingleton().SetInputRouting(flags); },
			[](float dx, float dy, float wheel) {
				if (std::isfinite(dx) && std::isfinite(dy) && std::isfinite(wheel))
					Input::InputService::GetSingleton().InjectOrbitDelta(dx, dy, wheel);
			},
			[](const char* owner) {
				try {
					if (!owner || !Registry::ContentRegistry::GetSingleton().UnregisterClipProvider(owner))
						return false;
					CatalogChanged();
					return true;
				} catch (...) {
					return false;
				}
			},
			[](std::int32_t handle, const char* role, const float* d) { return role && d && Scene::SceneRuntime::GetSingleton().SetAlignment(handle, role, { d[0], d[1], d[2], d[3] * Util::kDegToRadF }); },
			[](std::int32_t handle, const char* role, float* d) {
				if (!role || !d)
					return false;
				const auto value = Scene::SceneRuntime::GetSingleton().GetAlignment(handle, role);
				if (!value)
					return false;
				d[0] = value->x;
				d[1] = value->y;
				d[2] = value->z;
				d[3] = value->heading / Util::kDegToRadF;
				return true;
			},
			[](std::int32_t handle) { return Scene::SceneRuntime::GetSingleton().SaveAlignment(handle); }, [](std::int32_t handle, const char* role) { return role && Scene::SceneRuntime::GetSingleton().SetAlignment(handle, role, {}); },
			[](std::int32_t handle, const char* id, const char* const* roles, std::uint32_t count, const OSFTransitionOptions* opts) {
				if (!Util::NativeMainThreadQueue::IsDraining() || !id || !*id || (!roles && count) ||
					count > kOSFSceneMatchMaxActors) return false;
				std::vector<std::string> names;
				for (std::uint32_t i=0; i<count; ++i) {
					if (!roles[i]) return false;
					names.emplace_back(roles[i]);
				}
				Scene::SceneRuntime::ReplaceOptions options;
				if (!ParseTransitionOptions(opts, options)) return false;
				return Scene::SceneRuntime::GetSingleton().Replace(handle, id, names, options);
			},
			[](std::int32_t handle, const OSFSceneQuery* query) {
				if (!query)
					return false;
				auto& rt = Scene::SceneRuntime::GetSingleton();
				std::string error;
				const auto in = ReadSceneQuery(*query, rt.GetParticipants(handle).size(), error);
				if (!in) {
					REX::WARN("[API] ReplaceSceneByQuery {:#010x}: {}", handle, error);
					return false;
				}
				return rt.ReplaceByQuery(handle, in->tags, in->roles, in->anchor, in->mode);
			},
			[](std::int32_t handle, bool enabled) { return Scene::SceneRuntime::GetSingleton().SetAutoAdvance(handle, enabled); },
			[](std::int32_t handle, TextCallback callback, void* context) {
				try {
					auto& rt = Scene::SceneRuntime::GetSingleton();
					const auto node = rt.GetNode(handle);
					if (node.empty())
						return false;
					json edges = json::array();
					for (const auto& edge : rt.AdvanceEdges(handle))
						edges.push_back({{"id", edge.id}, {"label", edge.label}, {"to", edge.to}, {"default", edge.isDefault}});
					return Send(json{{"node", node}, {"stage", rt.GetStage(handle)},
						{"automatic", rt.GetAutoAdvance(handle)},
						{"speed", rt.GetSpeed(handle)}, {"edges", std::move(edges)}}, callback, context);
				} catch (...) {
					return false;
				}
			},
			[]() -> std::uint64_t {
				try {
					return Audio::SoundService::GetSingleton().CreateChannel();
				} catch (...) {
					return 0;
				}
			},
			[](std::uint64_t channel, const char* spec) {
				try {
					return spec && Audio::SoundService::GetSingleton().PlayChannel(channel, spec);
				} catch (...) {
					return false;
				}
			},
			[](std::uint64_t channel) {
				try {
					return Audio::SoundService::GetSingleton().CloseChannel(channel);
				} catch (...) {
					return false;
				}
			},
			[](RE::Actor* actor, std::uint64_t channel) {
				try {
					return actor && Audio::SoundService::GetSingleton().BindSlot((1ull << 62) | actor->GetFormID(), channel);
				} catch (...) {
					return false;
				}
			},
			[](const AudioChannelOptions* options) -> std::uint64_t {
				if (!options || options->size < sizeof(AudioChannelOptions) || options->latestPending > 1)
					return 0;
				try {
					return Audio::SoundService::GetSingleton().CreateChannel(options->latestPending != 0, options->maxAgeMs);
				} catch (...) {
					return 0;
				}
			},
			&Util::MonotonicNs,
			[](std::uint64_t channel, const char* spec, std::uint64_t detectedNs) {
				try {
					return spec && detectedNs && Audio::SoundService::GetSingleton().PlayChannel(channel, spec, detectedNs);
				} catch (...) {
					return false;
				}
			},
			&PreparationAPI::Register, &PreparationAPI::Unregister, &PreparationAPI::Equipment,
			&PreparationAPI::Failure, &PreparationAPI::Read, &ActorStateAPI::ReadEquipment,
			&ActorStateAPI::ReadChanges,
			&RegisterClipProvider,
			&ActorStateAPI::ReadInventory,
			[](std::int32_t handle, ControlsCallback callback, void* ctx) {
				if (!callback) return false;
				try {
					Scene::SceneRuntime::ControlStateSnapshot state;
					if (!Scene::SceneRuntime::GetSingleton().ReadControlState(handle, state)) return false;
					std::vector<ControlEdge> view;
					view.reserve(state.edges.size());
					for (const auto& edge : state.edges)
						view.push_back({edge.id.c_str(), edge.label.c_str(), edge.to.c_str(), edge.isDefault});
					const SceneControls controls{state.node.c_str(), state.stage, state.automatic,
						state.speed, view.data(), static_cast<std::uint32_t>(view.size())};
					callback(&controls, ctx);
					return true;
				} catch (...) { return false; }
			},
			[](RE::Actor* const* cast, std::uint32_t count, MatchesCallback cb, void* ctx) {
				return cb && MatchCast(cast, count, [&](const Matches& ids) { return SendMatches(ids, cb, ctx); });
			},
			[](RE::TESObjectREFR* ref, MatchesCallback cb, void* ctx) {
				return cb && MatchAnchor(ref, [&](const Matches& ids) { return SendMatches(ids, cb, ctx); });
			},
			[](std::int32_t scene, bool* pending, std::uint64_t* cover, TextCallback reason, void* ctx) {
				if (!pending || !cover || !Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					std::string detail;
					if (!Scene::SceneRuntime::GetSingleton().ReadPreparationState(scene, *pending, *cover, reason ? &detail : nullptr))
						return false;
					if (reason) reason(detail.c_str(), ctx);
					return true;
				} catch (...) { return false; }
			},
			[](std::uint64_t channel, RE::Actor* actor, const char* spec, std::uint64_t detectedNs) {
				if (!actor || !spec || !detectedNs || !Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					auto& audio = Audio::SoundService::GetSingleton();
					const auto emitter = audio.PrepareRoleEmitter(actor);
					if (!emitter || !audio.PlayChannel(channel, spec, detectedNs, emitter)) return false;
					REX::DEBUG("[Sound] role channel={:#x} actor={:08X} emitter={:#x} spec='{}'",
						channel, actor->GetFormID(), emitter, spec);
					return true;
				} catch (...) { return false; }
			},
			[](std::int32_t handle, ScenePlaybackTime* out) {
				if (!out || out->size < sizeof(ScenePlaybackTime)) return false;
				try {
					Scene::SceneRuntime::PlaybackTimeSnapshot snapshot;
					if (!Scene::SceneRuntime::GetSingleton().ReadPlaybackTime(handle, snapshot)) return false;
					out->stage = snapshot.stage;
					out->time = snapshot.time;
					out->duration = snapshot.duration;
					out->speed = snapshot.speed;
					out->loopIndex = snapshot.loopIndex;
					return true;
				} catch (...) { return false; }
			},
			[](std::int32_t handle, std::uint32_t capabilities, bool locked) {
				try {
					return Scene::SceneRuntime::GetSingleton().SetControlCapabilities(handle, capabilities, locked);
				} catch (...) { return false; }
			},
			[](std::int32_t handle, float targetSpeed, float durationSec) {
				if (!std::isfinite(targetSpeed) || targetSpeed < 0.0f ||
					!std::isfinite(durationSec) || durationSec < 0.0f)
					return false;
				try {
					return Scene::SceneRuntime::GetSingleton().SetSpeedRamped(handle, targetSpeed, durationSec);
				} catch (...) { return false; }
			},
			[](std::int32_t handle, bool covered) {
				if (!Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					return Scene::SceneRuntime::GetSingleton().RefreshPreparation(handle, covered);
				} catch (...) { return false; }
			},
			[](std::int32_t handle, std::int32_t cause) {
				if (cause < TerminationCompleted || cause > TerminationInterrupted) return false;
				try {
					return Scene::SceneRuntime::GetSingleton().StopWithCause(
						handle, static_cast<Scene::SceneRuntime::TerminationCause>(cause));
				} catch (...) { return false; }
			},
			[](FrameCallback callback, void* context) -> bool { return g_state.PostPersistent(callback, context); },
			[](const FaceChannelOptions* options) -> std::uint64_t {
				if (options && options->size < sizeof(FaceChannelOptions)) return 0;
				try {
					return Scene::FacePerformance::CreateChannel(
						options ? options->scene : 0, options ? options->priority : 0);
				} catch (...) { return 0; }
			},
			[](std::uint64_t channel, RE::Actor* actor, const char* archetype) {
				if (!channel || !actor || !Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					return Scene::FacePerformance::SetChannelArchetype(channel, actor, archetype ? archetype : "");
				} catch (...) { return false; }
			},
			[](std::uint64_t channel, RE::Actor* actor) {
				if (!channel || !Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					return Scene::FacePerformance::ClearChannel(channel, actor);
				} catch (...) { return false; }
			},
			[](std::uint64_t channel) {
				if (!channel || !Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					return Scene::FacePerformance::CloseChannel(channel);
				} catch (...) { return false; }
			},
			[](std::int32_t handle, const char* id, const char* const* roles, std::uint32_t count, const OSFTransitionOptions* opts) {
				if ((!roles && count) || count > kOSFSceneMatchMaxActors) return false;
				try {
					if (!id || !*id) {
						return Scene::SceneRuntime::GetSingleton().SetFollowUp(handle, {}, {}, {});
					}
					std::vector<std::string> names;
					names.reserve(count);
					for (std::uint32_t i = 0; i < count; ++i) {
						if (!roles[i]) return false;
						names.emplace_back(roles[i]);
					}
					Scene::SceneRuntime::ReplaceOptions options;
					if (!ParseTransitionOptions(opts, options)) return false;
					return Scene::SceneRuntime::GetSingleton().SetFollowUp(handle, id, names, options);
				} catch (...) { return false; }
			},
			&ProbeClipPose,
			&AttachSceneProp,
			[](std::int32_t handle, const char* propId) {
				if (!Util::NativeMainThreadQueue::IsDraining()) return false;
				try {
					return Scene::SceneRuntime::GetSingleton().DetachSceneProp(handle, propId ? propId : "");
				} catch (...) { return false; }
			},
			&ActorStateAPI::ReadEquipmentVisibility,
			[](std::uint64_t channel, AudioChannelAction action, std::uint32_t fadeMs) {
				if (!channel) return false;
				try {
					auto& audio = Audio::SoundService::GetSingleton();
					switch (action) {
					case AudioChannelAction::Stop:   return audio.StopChannel(channel, fadeMs);
					case AudioChannelAction::Pause:  return audio.PauseChannel(channel, fadeMs);
					case AudioChannelAction::Resume: return audio.ResumeChannel(channel, fadeMs);
					default:                         return false;
					}
				} catch (...) { return false; }
			} };
	}
	void WorldReset() { Scene::FacePerformance::WorldReset(); ActorState::Get().Reset(); g_state.ResetWorld(); }
	void ContentReloaded() { g_state.Notify(static_cast<std::uint32_t>(EngineEvent::ContentReloaded)); }
	void CatalogChanged() { g_state.Notify(static_cast<std::uint32_t>(EngineEvent::CatalogChanged)); }
	void ScenesChanged() { g_state.Notify(static_cast<std::uint32_t>(EngineEvent::ScenesChanged)); }
}

extern "C" __declspec(dllexport) const OSF::API::OSFEngineAPI* OSF_RequestEngineAPI(std::uint32_t version)
{
	if (!OSF::API::EngineRequestSupported(version, OSF::API::kOSFEngineAPIVersion) || !OSF::API::RequestSceneAPI()) return nullptr;
	return &OSF::API::EngineServices::g_api;
}
