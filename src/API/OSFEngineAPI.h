// Optional engine services. Copy with OSFSceneAPI.h, OSFActorState.h and OSFPreparation.h; link no Animation library.
#pragma once

#include "OSFActorState.h"
#include "OSFPreparation.h"
#include "OSFSceneAPI.h"

namespace OSF::API
{
	// Services 1.0 is the first published table; future minor versions append fields.
	inline constexpr std::uint32_t kOSFEngineAPIVersion = 0x00010000;

	struct OSFTransitionOptions {
		std::uint32_t size{sizeof(OSFTransitionOptions)};
		std::int32_t stage{};
		RE::TESObjectREFR* anchor{}; // null retains the session anchor
		float headingRad{};
		bool hasHeading{};
		bool covered{}; // exclusive fade; bounded preparation and stamped-pose reveal
		float blendIn{-1.0f};   // secs; < 0 inherits default blend duration
		float startTime{0.0f};  // clip-local entry secs (>= 0); skips marks strictly before startTime
		std::int32_t autoAdvanceMode{-1}; // -1 = retain session policy, 0 = off, 1 = on (applied on commit)
	};

	struct ScenePlaybackTime {
		std::uint32_t size{sizeof(ScenePlaybackTime)};
		std::int32_t stage{-1};
		float time{0.0f};
		float duration{0.0f};
		float speed{0.0f};
		std::int32_t loopIndex{0};
	};

	struct AudioChannelOptions {
		std::uint32_t size{sizeof(AudioChannelOptions)};
		std::uint32_t latestPending{}; // 0/1; replace one waiting job for this channel before capacity checks
		std::uint32_t maxAgeMs{}; // 0 disables expiry; otherwise measured from detection to submission
	};
	enum class AudioChannelAction : std::uint32_t { Stop = 0, Pause = 1, Resume = 2 };

	struct FaceChannelOptions {
		std::uint32_t size{sizeof(FaceChannelOptions)};
		std::int32_t  scene{0};    // optional scene handle (0 = standalone); auto-closes on SCENE_END
		std::int32_t  priority{0}; // higher wins among programmatic channels; channel ID breaks ties; authored cues always win
	};

	inline constexpr bool EngineRequestSupported(std::uint32_t requested, std::uint32_t provided) noexcept
	{
		return (requested >> 16) == (provided >> 16) &&
			(requested & 0xFFFF) <= (provided & 0xFFFF);
	}
	inline constexpr bool EngineTableSupported(std::uint32_t requested, std::uint32_t provided,
		std::uint32_t size, std::size_t requiredSize) noexcept
	{
		return EngineRequestSupported(requested, provided) && size >= requiredSize;
	}

	enum class ClipProbeStatus : std::uint32_t { Missing, Unchanged, Available, Unprobeable };
	struct ClipProbeResult
	{
		std::uint32_t size{sizeof(ClipProbeResult)};
		ClipProbeStatus status{ClipProbeStatus::Missing};
		float seconds{-1};
		std::uint64_t bytes{};
		std::int64_t modified{};
	};
	enum class ClipPoseStatus : std::uint32_t { Missing, Available, Unprobeable };
	struct ClipPoseProbeResult
	{
		std::uint32_t  size{sizeof(ClipPoseProbeResult)};
		ClipPoseStatus status{ClipPoseStatus::Missing};
		float          duration{0.0f};
		float          position[3]{};                      // actor-local Z-up meters
		float          rotation[4]{ 0.0f, 0.0f, 0.0f, 1.0f }; // xyzw in actor-local space
		float          heading{0.0f};                      // bind-relative planar yaw (radians, +Y forward, +Z up)
		std::uint32_t  hasPelvis{0};                       // 1 when resolved from pelvis/hips/COM, 0 on root fallback
	};
	struct ScenePropRequest
	{
		std::uint32_t       size{sizeof(ScenePropRequest)};
		const char*         id{};                          // required scene-local prop identifier; reattaching moves it
		RE::Actor*          actor{};                       // required live participant of the scene
		RE::TESBoundObject* sourceObject{};                // optional direct form source (highest priority)
		const char*         sourceForm{};                  // optional "Plugin.esm|0xID" source
		const char* const*  equippedArmorKeywords{};       // optional worn ARMO keyword editor IDs (any-of)
		std::uint32_t       equippedArmorKeywordCount{0};
		const char*         targetNode{};                  // required bone/node name (or "$ActorRoot")
		float               position[3]{};                 // local offset in meters
		float               rotation[3]{};                 // local XYZ Euler degrees
		float               scale{1.0f};                   // positive finite uniform scale
		std::uint32_t       skeleton{0};                   // 0 = role default (else 3P), 1 = thirdPerson, 2 = firstPerson
	};
	// Exclusive external input channel. Zero restores normal scene input routing.
	enum InputRouting : std::uint32_t {
		SuppressRawMouse            = 1,
		ConsumeThumbsticks          = 2,
		ConsumeGamepadAfterDispatch = 4,
		AllowNativeFreeCamera       = 8,
		SuppressOrbitDpad           = 16,  // stop orbit camera from reading DPad Left/Right
		SuppressOrbitShoulders      = 32,  // stop orbit camera from reading LB/RB/L3
		SuppressOrbitTriggers       = 64,  // stop orbit camera from reading LT/RT
		SuppressOrbitThumbsticks    = 128, // stop orbit camera from reading/consuming thumbsticks (mouse orbit stays active)
		SuppressSceneMenu           = 256  // while playerInputLock is active, also disable Tab/DataMenu & Inventory (keeps PauseMenu/Esc)
	};
	// Bitmask for SetSceneControlCapabilities. Matches Input::Capability.
	enum SceneControlCapability : std::uint32_t {
		ControlAdvance  = 1u << 0,
		ControlNavigate = 1u << 1,
		ControlSpeed    = 1u << 2,
		ControlAlign    = 1u << 3,
		ControlFreecam  = 1u << 4,
		ControlEnd      = 1u << 5,
		ControlAll      = 0x3Fu
	};
	// Matches OSFSceneEvent::cause and StopSceneWithCause.
	enum SceneTerminationCause : std::int32_t {
		TerminationCompleted   = 0,
		TerminationCancelled   = 1,
		TerminationInterrupted = 2
	};
	enum class EngineEvent : std::uint32_t { WorldReset = 1, CatalogChanged = 2, ScenesChanged = 4, ContentReloaded = 8 };
	using EngineCallback = void (*)(EngineEvent, void*);
	using TextCallback = void (*)(const char*, void*);
	struct ControlEdge { const char* id; const char* label; const char* to; bool isDefault; };
	struct SceneControls {
		const char* node;
		std::int32_t stage;
		bool automatic;
		float speed;
		const ControlEdge* edges;
		std::uint32_t edgeCount;
	};
	using ControlsCallback = void (*)(const SceneControls*, void*);
	using MatchesCallback = void (*)(const char* const*, std::uint32_t, void*);
	// Receives the immutable base ClipSourceSnapshot (OSFCatalog.h, schema 1), excluding provider scenes.
	// Emit exactly one JSON array of OSFClipScene.h records, synchronously. No registry/API reentry.
	using ClipSceneProvider = void (*)(const char*, TextCallback emit, void* emitContext, void* context);
	// Invoked exactly once for an accepted post at a later verified frame drain. execute=false means
	// world replacement canceled the command: release context only, without touching game objects.
	using FrameCallback = void (*)(void* context, bool execute);

	// Singleton table owned by Animation. All callbacks must catch exceptions and remain loaded
	// until unregistered / all accepted posts have completed (SFSE DLLs normally live to process exit).
	// No STL objects or allocator ownership cross this boundary. Text is borrowed until callback return.
	struct OSFEngineAPI
	{
		std::uint32_t size;
		std::uint32_t version;
		// Any thread. Always deferred; FIFO with engine commands. false retains ownership in caller.
		bool (*Post)(FrameCallback, void*);
		// Any thread. WorldReset runs synchronously at teardown; invalidate local generations only.
		// Other events may also originate off-thread. Dispatch game work with Post.
		// Unsubscribe waits for callbacks on other threads; self-unsubscribe is allowed.
		std::uint64_t (*Subscribe)(EngineCallback, void*);
		bool (*Unsubscribe)(std::uint64_t);
		// Unless marked any-thread, the remaining functions require the game thread (normally via Post).
		// Any thread. Pins an immutable registry snapshot; reads only metadata and
		// mutex-protected decoded durations. JSON schema 1, defined by OSFCatalog.h.
		// Catalog includes diagnostics/load errors. Callback runs once, inline, on success.
		bool (*ReadCatalog)(TextCallback, void*);
		// Any thread. Memory-only decoded duration snapshot (OSFCatalog.h); caller copies inline.
		bool (*ReadClipDurations)(TextCallback, void*);
		// Any thread; synchronous, potentially slow IO. Call from a consumer-owned worker.
		// Optional previous source identity avoids decoding an unchanged file. No cache writes or workers.
		bool (*ProbeClipDuration)(const char*, const char*, const ClipProbeResult*, ClipProbeResult*);
		std::int32_t (*ReloadContent)();
		// Game thread. JSON array of accepting global node IDs; cast is positional role order.
		bool (*MatchCast)(RE::Actor* const*, std::uint32_t, TextCallback, void*);
		bool (*MatchAnchor)(RE::TESObjectREFR*, TextCallback, void*);
		// Game thread. JSON array: handle, id, stage, time, duration, speed, participant form IDs.
		bool (*ReadActiveScenes)(TextCallback, void*);
		bool (*SetSingleStage)(std::int32_t);
		bool (*SetSceneSpeed)(std::int32_t, float); // scene-owned across nodes; 0 pauses, clamps to 100
		float (*GetSceneSpeed)(std::int32_t); // -1 for an invalid/ended handle
		// Game thread, borrowed UTF-8 species/gender copied through callback.
		bool (*ReadActorIdentity)(RE::Actor*, TextCallback, void*);
		// Game thread. World transform and optional navmesh position, each three floats in meters.
		bool (*ReadWorldAnchor)(RE::TESObjectREFR*, float* position3, float* heading);
		bool (*SnapWorldPosition)(RE::TESObjectREFR*, const float* position3, float* snapped3);
		// Shared camera/input mechanisms. The consumer owns each successful orbit acquisition and
		// must release it once; WorldReset revokes all holds. No browser lifetime is kept in the engine.
		bool (*AcquireOrbit)(const std::uint32_t*, std::uint32_t);
		void (*ReleaseOrbit)();
		bool (*ReadOrbitPose)(float* position3, float* forward3);
		void (*KickToThirdPerson)();
		void (*SetInputRouting)(std::uint32_t);
		// Raw mouse-equivalent units and wheel notches. Consumers convert their own pointer units.
		void (*InjectOrbitDelta)(float, float, float);
		// Removes a RegisterClipSourceProvider registration.
		bool (*UnregisterClipSceneProvider)(const char* owner);
		// Exact role name; delta4 = anchor-local x/y/z and heading in degrees.
		bool (*SetSceneAlignment)(std::int32_t, const char* role, const float* delta4);
		bool (*GetSceneAlignment)(std::int32_t, const char* role, float* delta4);
		bool (*SaveSceneAlignment)(std::int32_t);
		bool (*ResetSceneAlignment)(std::int32_t, const char* role);
		// Verified frame. One exact destination operation for seamless and covered boundaries.
		// roleNames[i] binds the current participant i; zero names keeps positional order.
		// Null options select stage zero without cover. true accepts an asynchronous attempt;
		// ReadScenePreparation reports commit or refusal, including cover ownership/deadline failures.
		bool (*ReplaceNode)(std::int32_t, const char* nodeId, const char* const* roleNames,
			std::uint32_t count, const OSFTransitionOptions*);
		// Game thread. Matchmade handoff for the same cast, excluding the current scene and keeping its world
		// placement mode. query->roles[i] constrains current participant i (GetSceneParticipants order); a non-null
		// query->anchor replaces the retained anchor reference. False leaves the current scene playing.
		bool (*ReplaceSceneByQuery)(std::int32_t, const OSFSceneQuery* query);
		// Game thread. Retained across nodes/handoffs, defaults true. False suppresses timer/loop
		// completion at every boundary; sampling, marks and explicit navigation continue.
		// Re-enabling starts a fresh completion budget without restarting clips. A held playback that has already completed refuses.
		bool (*SetSceneAutoAdvance)(std::int32_t, bool);
		// Live JSON snapshot: node, stage, automatic, speed, edges [{id,label,to,default}]:
		// the current node's named advance edges; to is a node id or "$end".
		bool (*ReadSceneControls)(std::int32_t, TextCallback, void*);
		// Any thread. Opaque, process-local channel; 0 on exhaustion (4096 live maximum).
		// Caller owns the handle and closes it at its chosen scope boundary. No scene/actor
		// policy is inferred. World replacement revokes every channel; IDs are never recycled.
		std::uint64_t (*CreateAudioChannel)();
		// Literal Data-relative audio file or event: spec; copied before return. No pool queries.
		// Files queue without IO on the caller. true means accepted, not audible/decoded.
		// Event specs submit inline. This verb uses the listener.
		// Latest published request replaces this channel's voice; older completions cannot post.
		bool (*PlayAudioChannel)(std::uint64_t, const char* spec);
		// Permanently retires the handle, cancels queued work and stops its submitted voice.
		// Serialized with final Wwise submission: after return no old job can post. A job that
		// committed first is stopped before return. Other channels and legacy slots survive.
		// false for invalid/already-closed handles; repeated close is harmless. No disk IO.
		bool (*CloseAudioChannel)(std::uint64_t);
		// Game context. Route this actor's authored sound-lane/action playback into
		// an owned channel. Bind before authored entry sounds. Refuses another live binding.
		// Closing the channel removes its binding; world reset clears all bindings.
		// Actorless sounds and other actors are unaffected. Does not transfer ownership.
		bool (*BindActorSoundChannel)(RE::Actor*, std::uint64_t);
		// Any thread. Options are immutable for the channel lifetime. Null/invalid options fail.
		// Latest-pending also suppresses executing older jobs before preparation/submission.
		// Once a newer file is admitted, superseded work is never revived if its preparation fails.
		// Invalid/rejected admissions do not supersede; failed replacements never stop a playing voice.
		// CreateAudioChannel retains the original non-coalescing, non-expiring behavior.
		std::uint64_t (*CreateAudioChannelWithOptions)(const AudioChannelOptions*);
		// Process-local monotonic nanoseconds; not wall time or animation time. Do not persist.
		std::uint64_t (*AudioClockNs)();
		// detectedNs must be nonzero, from AudioClockNs or OSFSceneEvent.detectedNs,
		// and not in the future. Expiry includes queue/provider delay. Checks before preparation
		// and immediately before Wwise submission; no completion/audibility deadline is implied.
		// PlayAudioChannel starts age at call entry. Bindings inherit their channel's options.
		bool (*PlayAudioChannelAt)(std::uint64_t, const char* spec, std::uint64_t detectedNs);
		// Verified-frame context only: call through Post. Structures copied, callback/context
		// storage remains caller-owned until unregister and any current callback/finish have returned.
		// Registrations survive world reset. Attempts are ephemeral; all callbacks run in the frame drain.
		std::uint64_t (*RegisterScenePreparer)(const ScenePreparer*);
		bool (*UnregisterScenePreparer)(std::uint64_t provider);
		// Plan only. Each destination replaces the provider's previous session requirements.
		// Optional equips may skip missing or conflicting items. Results arrive in the callback context.
		bool (*RequirePreparedEquipment)(std::uint64_t attempt, std::uint64_t provider, const ActorEquipmentRequest*);
		// Optional copied diagnostic (up to 1024 bytes) from any prepare phase; return Veto to refuse.
		bool (*SetPreparationFailure)(std::uint64_t attempt, std::uint64_t provider, const char* reason);
		// JSON {scene,status,reason,pending,playing,attempt?}; retains terminal results with ended roster.
		bool (*ReadScenePreparation)(std::int32_t scene, TextCallback, void*);
		// Verified-frame context only. Reads the same backend as H2, without claims,
		// reconciliation or writes. Ok with count=0/worn=0 means absent, not unavailable.
		// Conflicts exclude this base form and default skins, using H2's slot policy.
		// Output is written only on Ok. No mesh, exact-instance, or snapshot-version guarantee.
		ActorStateStatus (*ReadActorEquipment)(RE::Actor*, RE::TESBoundObject*, ActorEquipmentState*);
		// Start at cursor=0. Each successful read returns the current cursor; unchanged reads are empty.
		// resnapshot=1 means history was lost or the cursor is ahead: discard cached snapshots.
		// Reset changes world and emits actor=0. Do not persist cursors/revisions across processes.
		ActorStateStatus (*ReadActorStateChanges)(std::uint64_t cursor, ActorStateChanges*);
		// Game thread. A unique owner is rebuilt immediately and on each content reload. Providers
		// also run on the reload caller's thread; remain loaded until unregistered. Existing scene refs
		// pin their publication across replacement/removal. A malformed batch is rejected as a whole.
		// Input includes every base node ID and clip address; no provider output or presentation data.
		bool (*RegisterClipSourceProvider)(const char* owner, ClipSceneProvider, void*);
		// Output written only on Ok; overflow fails without a partial inventory.
		ActorStateStatus (*ReadActorInventory)(RE::Actor*, ActorInventory*);
		// Borrowed arrays and strings last through one synchronous callback,
		// including an empty array for a valid match with no results.
		bool (*ReadControlState)(std::int32_t, ControlsCallback, void*);
		bool (*ReadCastMatches)(RE::Actor* const*, std::uint32_t, MatchesCallback, void*);
		bool (*ReadAnchorMatches)(RE::TESObjectREFR*, MatchesCallback, void*);
		// Verified frame. Pending includes cover-only transitions. Ended handles retain their reason.
		// Pass a null reason callback for scalar-only polling. Outputs are written on success.
		bool (*ReadPreparationState)(std::int32_t, bool* pending, std::uint64_t* cover, TextCallback reason, void*);
		// Verified frame, including native timed scene callbacks. Submit a literal
		// on the actor's moving emitter, using this channel's lifetime, replacement and deadline.
		// The channel may be independent of authored actor sounds. Missing emitters return false.
		bool (*PlayRoleAudioChannelAt)(std::uint64_t channel, RE::Actor* actor, const char* spec, std::uint64_t detectedNs);
		// Any thread. Live playback stage, clip-local time, duration, and speed for a scene handle.
		bool (*ReadScenePlayback)(std::int32_t handle, ScenePlaybackTime* out);
		// Game thread. Override this session's scene-control capability mask across transitions.
		// Zero disables OSF scene controls; unknown bits are rejected. Retained across handoffs.
		bool (*SetSceneControlCapabilities)(std::int32_t handle, std::uint32_t capabilities, bool locked);
		// Game thread. Smoothly ramp scene speed to targetSpeed over durationSec (0 snaps immediately).
		// Retained across transitions; canceled by SetSceneSpeed. Rejects negative or non-finite values.
		bool (*SetSceneSpeedRamped)(std::int32_t handle, float targetSpeed, float durationSec);
		// Verified frame. Re-run H3/H2 preparation (optionally under fade cover) on the active node/stage
		// without restarting playback or emitting node exit/transition/enter events.
		bool (*RefreshScenePreparation)(std::int32_t handle, bool covered);
		// Game thread. Stop a live scene with an explicit OSFSceneEvent::cause (0=completed, 1=cancelled, 2=interrupted).
		// Latches cleanly if a non-terminal transition is in flight. Rejects invalid handles or unknown causes.
		bool (*StopSceneWithCause)(std::int32_t handle, std::int32_t cause);
		// Any thread. Deferred onto the verified frame drain like Post, but survives WorldReset / DiscardWorldTasks.
		// Use for process-scoped registrations (e.g. RegisterScenePreparer). false retains ownership in caller.
		bool (*PostPersistent)(FrameCallback, void*);
		// Any thread. Opaque, process-local facial-expression channel; 0 when unavailable, exhausted (4096 live max),
		// or bound to an invalid/ended/ending scene. Null options default to standalone (scene=0, priority=0).
		// Scene-bound channels auto-close on kSceneEnd. World replacement revokes every channel; IDs never recycle.
		std::uint64_t (*CreateFaceChannel)(const FaceChannelOptions* options);
		// Verified frame (including native scene callbacks). Apply an AnimFaceArchetype* keyword (optional "osf.face." prefix)
		// to actor for this channel, or pass null/"" to clear this channel's claim on actor. Authored node cues always win
		// while active; programmatic channels arbitrate by (priority, channel) and restore the prior owner or vanilla baseline.
		bool (*SetFaceChannelArchetype)(std::uint64_t channel, RE::Actor* actor, const char* archetype);
		// Verified frame. Clear this channel's claim on actor (or all actors claimed by this channel when actor is null)
		// without closing the handle.
		bool (*ClearFaceChannel)(std::uint64_t channel, RE::Actor* actor);
		// Verified frame. Permanently retire the handle and release/restore every actor it claimed.
		bool (*CloseFaceChannel)(std::uint64_t channel);
		// Game thread (safe while preparing/transitioning). Queue a one-shot destination taken instead of ending the
		// scene on the next terminal completion (authored "$end" edge or finite node with no matching auto-edge).
		// Intermediate authored edges still run first; caller Replace/Navigate/Stop or null/"" nodeId clears it.
		bool (*SetSceneFollowUp)(std::int32_t handle, const char* nodeId, const char* const* roles,
			std::uint32_t roleCount, const OSFTransitionOptions* options);
		// Any thread for loose clips and base-game .af; verified frame also reads mod BA2 clips via BSResource.
		// Samples boneName (or default pelvis/COM/root when null/empty) at timeSec (0 = first frame; < 0 = last frame).
		bool (*ProbeClipPose)(const char* file, const char* animId, float timeSec, const char* boneName,
			ClipPoseProbeResult* result);
		// Verified frame. Attach or move a ledger-tracked render-only prop on a live participant of handle.
		// Reattaching an existing id moves it without requiring a source. Destroyed automatically on SCENE_END / reset.
		bool (*AttachSceneProp)(std::int32_t handle, const ScenePropRequest* request);
		// Verified frame. Destroy one scene prop by id, or all props on handle when propId is null/empty.
		bool (*DetachSceneProp)(std::int32_t handle, const char* propId);
		// Verified frame. Evaluates vanilla spacesuit/helmet drawn visibility conditions (distinct from worn state).
		// Output is written only on Ok; returns Unavailable on unsupported game versions or reshaped condition forms.
		ActorStateStatus (*ReadActorEquipmentVisibility)(RE::Actor* actor, ActorEquipmentVisibility* out);
		// Any thread. Stop (with optional fade-out ms, canceling queued work while keeping the handle open),
		// Pause, or Resume the active voice on an owned audio channel. fadeMs clamps to 60000 ms.
		bool (*ControlAudioChannel)(std::uint64_t channel, AudioChannelAction action, std::uint32_t fadeMs);
	};

	inline constexpr std::size_t EngineRequiredSize(std::uint32_t) noexcept
	{
		return sizeof(OSFEngineAPI);
	}

	inline const OSFEngineAPI* RequestEngineAPI(std::uint32_t version = kOSFEngineAPIVersion) noexcept
	{
		const auto mod = REX::W32::GetModuleHandleW(kOSFModuleName);
		using Request = const OSFEngineAPI* (*)(std::uint32_t);
		const auto fn = mod ? reinterpret_cast<Request>(REX::W32::GetProcAddress(mod, "OSF_RequestEngineAPI")) : nullptr;
		const auto* api = fn ? fn(version) : nullptr;
		return api && EngineTableSupported(version, api->version, api->size, EngineRequiredSize(version)) ? api : nullptr;
	}
}
