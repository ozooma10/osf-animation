# OSF Animation API

Call the global `OSF` script from any Papyrus script. The function signatures are in
[OSF.psc](../dist/Scripts/Source/OSF.psc) and [OSFAdvanced.psc](../dist/Scripts/Source/OSFAdvanced.psc).


## Readiness

```papyrus
If OSF.IsReady()                  ; hooks installed + verified
    ...
EndIf
String v = OSF.GetVersion()         ; semver "major.minor.patch"
```

Mods that require v2 can call `OSF.ReportMinimumVersion("My Mod", 2, 0, 0)` at startup.

## Standalone actor speech

OSF Animation 2.2.0 plays a complete line from a loose file or [directly from memory](#voice-playback-from-memory)
on a loaded actor without starting a scene. Install the matching DLL and scripts together. For optional
support, check the numeric parts of `OSF.GetVersion()` before calling the new functions.
`ReportMinimumVersion` displays a warning on older installations.

```papyrus
int line = OSF.PlayVoice(speaker, "OSF/MyMod/voice_00.mp3", 0.8)
if line > 0
    int status = OSF.GetVoiceState(line)
    float seconds = OSF.GetVoiceDuration(line)
endif
; To interrupt the speaker, call OSF.StopVoice(speaker).
```

Pass a literal loose file relative to Data. Use WAV or MP3 for generated speech. The
in-game tests also cover PCM WEM. FLAC and OGG filenames pass the extension check, but
playback depends on decoder support. Rooted paths, parent traversal, sound pools and
event names are refused.
The optional volume defaults to 1 and clamps to 0–1. It scales decoded PCM. Raw WEM plays
as stored. Duration is the full clip length in seconds, or `-1` while unavailable. WEM
duration comes from Wwise and may arrive after playback starts.

`PlayVoice` and `PlayVoiceFromMemory` return zero for immediate refusal. Poll a positive handle from a timer or
with a short wait. A very short line can finish between polls.

| State | Meaning | Suggested action |
| --- | --- | --- |
| 1 | Pending actor lookup, decoding or submission | Poll again. File callers must keep the file unchanged |
| 2 | Posted to Wwise | File callers may reuse the path. Wait for the end if needed |
| 3 | Finished, including an interruption after posting | Advance the conversation |
| -2 | Cancelled before posting, including supersession, actor loss or a world reset | Discard the line without replaying it |
| -1 | Preparation or submission failed | Consider fallback if the line is still relevant |
| 0 | Unknown or expired handle | Stop polling |

One standalone channel per actor is shared by Papyrus and native callers. New requests
supersede queued work immediately. A playing line continues until its replacement posts
successfully. `StopVoice(actor)` cancels pending work and stops that actor's current
standalone line, even if another mod requested it. It returns false for None. Authored
scene sounds and separately owned audio channels continue independently. State 2 and 3
describe engine events, so allow for output buffering when timing lip movement.

The service tracks up to 64 speakers and retains the last 256 terminal outcomes. Discard
handles on load. For file playback under MO2, finish writing before requesting playback. Ship a set of
placeholder filenames and atomically replace a free one. A filename first created after
launch may be invisible to the game. Avoid reusing a slot while its request is pending.

Native plugins can request [engine services 1.1](../src/API/OSFEngineAPI.h). Call
`PlayVoice` and `StopVoice` on the game thread. The two queries accept any thread.
The original 1.0 table prefix remains available to existing plugins.

```cpp
if (const auto* api = OSF::API::RequestEngineAPI(0x00010001)) {
    const auto line = api->PlayVoice(speaker, "OSF/MyMod/voice_00.mp3", 1.0f);
    // Retain a positive handle and poll api->GetVoiceState(line) on later updates.
}
```

### Voice playback from memory

Use `PlayVoiceFromMemory` to skip the loose file and MO2 filename mapping. Each call
submits one complete line. OSF copies the input before returning, decodes on an audio
worker, then holds the prepared audio until Wwise ends the event. The caller can release
or overwrite the input immediately after the call, even while the handle is pending.
The same actor channel, volume, stop, replacement and handle rules apply to both sources.
Sending successive chunks would replace earlier speech.

| Input | Sample rate argument | Channels argument |
| --- | --- | --- |
| Complete WAV, MP3 or FLAC bytes | 0 | 0 |
| Raw interleaved signed 16-bit little-endian PCM | 8,000 through 96,000 Hz | 1 or 2 |

Pass the exact byte count, including the container header for encoded audio. Raw PCM
must contain whole frames. Each call accepts 1 byte through 16 MiB. OSF limits pending
input copies to 64 MiB total, decoded PCM to 64 MiB per line and posted one-shot media
to 128 MiB total. Invalid sizes, PCM parameters or unavailable shared memory return 0.
A positive handle can still reach `-1` if decoding or submission fails. A cancelled
handle (`-2`) should never trigger a fallback replay.

**External generator and Papyrus.** Create a new Windows shared memory object named
`Local\OSFVoice_<token>` in the game's Windows session. Use a fresh token of 1–64
lowercase ASCII letters, digits, underscores or hyphens. Write the complete clip at
offset zero. Pass the token alone and the byte count to the script through the mod's
existing communication channel. Keep the mapping open and unchanged until the script
acknowledges that the call returned. OSF opens the mapping read-only.

```papyrus
; For a complete MP3, WAV or FLAC in Local\OSFVoice_<token>
int line = OSF.PlayVoiceFromMemory(speaker, token, byteCount)
; Acknowledge receipt to the producer here, including when line == 0.
; For raw 24 kHz mono PCM use the following call instead.
; int line = OSF.PlayVoiceFromMemory(speaker, token, byteCount, 1.0, 24000, 1)
```

For example, a .NET producer can keep the mapping alive around its existing exchange
with Papyrus. The mod supplies the notification and acknowledgement, including a
timeout if the game quits.

```csharp
using System.IO.MemoryMappedFiles;

string token = Guid.NewGuid().ToString("N");
using var mapping = MemoryMappedFile.CreateNew(@"Local\OSFVoice_" + token, audio.Length);
using (var view = mapping.CreateViewStream())
    view.Write(audio, 0, audio.Length);
// Send token and audio.Length, then await acknowledgement before leaving this scope.
```

**Native plugins.** Request engine services 1.2 and call on the game thread with a
readable pointer. Check the size before narrowing it to a 32-bit count. Services 1.0
and 1.1 remain available for existing clients.

```cpp
if (const auto* api = OSF::API::RequestEngineAPI(0x00010002)) {
    if (!encoded.empty() && encoded.size() <= (16u << 20)) {
        const auto line = api->PlayVoiceFromMemory(speaker, encoded.data(),
            static_cast<std::uint32_t>(encoded.size()), 1.0f, 0, 0);
        // Poll a positive handle with GetVoiceState and GetVoiceDuration.
    }
}
```

## Player compose callbacks

The [compose header](../src/API/OSFComposeAPI.h) works with either updated DLL. With both
installed, Animation owns the single `BGSModelNode::Update` hook and Locomotion joins
it. Either DLL returns the same function table. Each can also run alone. The
contract covers the **third-person player model** including vanilla movement, idle
and paused updates, even with no scene or clip. It excludes separate first-person
NiNode trees and NPCs.

Resolve `OSF_RequestComposeAPI` once the plugins have finished startup. If a query
during SFSE startup returns null, retry after `kPostPostDataLoad`. Standalone
Locomotion exposes the table after its gameplay hooks are ready. Register once per
consumer. This C++ example uses the public header and Windows loader functions.

```cpp
#include <Windows.h>
#include "OSFComposeAPI.h"

const OSF::API::ComposeAPIv1* FindCompose()
{
    using namespace OSF::API;
    const wchar_t* names[] = { L"OSF Animation.dll", L"OSF Locomotion.dll" };
    for (auto name : names) {
        if (auto module = GetModuleHandleW(name)) {
            auto request = reinterpret_cast<RequestComposeAPI>(
                GetProcAddress(module, kRequestComposeAPI));
            if (auto api = request ? request(kComposeVersion) : nullptr) {
                if (api->size >= sizeof(*api) && api->version == kComposeVersion)
                    return api;
            }
        }
    }
    return nullptr;
}

// Once at startup. Store the table and token in the plugin until shutdown.
const OSF::API::ComposeAPIv1* api = nullptr;
std::uint64_t token = 0;
bool Subscribe()
{
    if (token) return true;
    api = FindCompose();
    if (!api) return false;
    token = api->Register(
        [](const OSF::API::PreComposeV1* pose, void*) {
            // Verify the model and joint indices. Read pose->locals and write
            // only your own extra joints at locals + 16 * rigIndex.
        },
        [](const OSF::API::PostComposeV1* pose, void*) {
            if (!pose->world) return;
            // Copy the world transforms you need and publish by composeId.
        }, nullptr, 0);
    return token != 0;
}
```

The order for one model update is as follows. Stages belonging to an absent
plugin are skipped.

1. Locomotion runs action overrides, motion matching, IK and post-locomotion layers.
2. Animation blends its scene, pins the root and applies contact adjustments.
3. After releasing the graph locks, the owner runs Character Bus stage 200
   (`PreComposeFinal`) and then the public pre-compose callbacks.
4. The owner calls the chained native update once.
5. Public post-compose callbacks read the composed world buffer before
   Animation restores its temporary contact edits.

The same `composeId` identifies both phases. There can be several calls in one
frame. Each phase runs in ascending priority and registration order. Either
callback can be null. Registration returns zero on failure or when all 32 slots
are occupied. Registrations survive world changes. Invalidate cached joint
mappings when the skeleton changes. Animation alone refreshes the player model
on its frame maintenance tick, so a new model can take a tick to bind.

Callbacks run synchronously on engine jobs with borrowed pointers and no OSF graph
or callback registry locks held. Keep them short and thread-safe. Avoid engine
calls, blocking, allocation and file IO. The buffers use 16-float NiTransform
slots with padded rotation rows, translation at 12–14 and uniform scale at 15.
The root and parent indices can be null. A post callback still closes the pair
if native composition replaces the rig or local buffer. In that case both views
are null and the count is zero. Skip publishing when the world view is null.

Call `api->Unregister(token)` outside composition before releasing callback code
or context. It waits for in-flight pairs. Registration changes from within a
pair are rejected. Keep the code and context alive until removal succeeds.

Animation 2.1 lacks the shared hook. Updated Locomotion keeps the old hook
chain with that build and returns null for this API because Animation could
still edit the pose after Locomotion's final stage.

## Native clip pose callback

A native plugin can resolve `OSF_RegisterClipPoseV1` from the OSF Animation DLL and register a callback before the clip starts playing. The service allows one registration per clip and copies the ordered joint names (64 at most) during registration. Name the clip as scenes and `Play` calls spell it; case, slash direction and a leading `Data` folder are ignored. The callback receives the actor's form ID, clip time in seconds and borrowed local transforms after sampling and before the rig blend. A missing joint has a null slot.

The callback runs on engine job threads with OSF locks held. It can run concurrently for different actors and more than once per frame for one actor, so keep it stateless per call and fast. Limit its work to the supplied pose: calling OSF or game services from it can deadlock. A callback that leaves a non-finite transform is dropped until the clip next starts, and that frame uses the sampled pose. Keep the callback loaded throughout the process. The ABI and matrix convention are in [OSFClipPose.h](../src/API/OSFClipPose.h).

## Handles

A start returns `0` on failure. A nonzero handle reserves the actors while OSF prepares playback.
Register callbacks before starting. `EVENT_SCENE_BEGIN` confirms playback started. If preparation
fails, you can receive `EVENT_SCENE_END` without a begin event. The handle stays the same across node changes.

## Starting scenes

Start a registered node by its global ID or by matchmaking. Pass an optional `SceneOptions` struct
to override the defaults.

```papyrus
Actor[] actors = new Actor[2]
actors[0] = akA
actors[1] = akB

; By global node ID
int h = OSF.StartScene(actors, "author.scenes.demo")

; Match actors to roles, then choose by priority and weight.
string[] tags = new string[1]
tags[0] = "takedown"
int h2 = OSF.StartSceneByTags(actors, tags)

; Boolean query form (allOf / anyOf / noneOf — pass real empty arrays, never None):
int h3 = OSF.StartSceneByTagsQuery(actors, allOf, anyOf, noneOf)
```

Use `StartSceneByQuery` to constrain roles, `FindSceneByQuery` to return a matching ID,
or `StartSceneAtAnchor` to match furniture. For raw one-actor clip playback, use `OSF.Play(actor, file)`.

### Advanced / porting API

Dynamic starts and equipment helpers live on `OSFAdvanced`.

```papyrus
int hFiles = OSFAdvanced.StartSceneFiles(actors, files, opts)
int hFilesPlaced = OSFAdvanced.StartSceneFilesPlaced(actors, files, x, y, z, headingDeg, opts)
int hRoles = OSFAdvanced.StartSceneRolesEx(actors, "author.scene", roles, opts)
int hStages = OSFAdvanced.StartSceneStages(actors, stageMajorFiles, timers, loops, blends, opts)
int hStagesPlaced = OSFAdvanced.StartSceneStagesPlaced(actors, stageMajorFiles, timers, loops, blends, x, y, z, headingDeg, opts)
bool ok = OSFAdvanced.PlaySequence(actor, files, loops, blends, false)
bool hidden = OSFAdvanced.HideEquipment(hFiles, actors[0], -1)
bool restored = OSFAdvanced.RestoreEquipment(hFiles)
int stopped = OSFAdvanced.StopAllForActors(actors)
string[] loadProblems = OSFAdvanced.GetSceneLoadErrors()
string[] missingClips = OSFAdvanced.GetMissingClipRefs()
```

`naf:Path.glb` resolves under `Data/NAF`. Use `File.glb:AnimName` to select a named GLB animation.

The placed variants take offsets relative to the scene anchor, with headings in degrees.
Pass one value per actor or an empty array for zero. `StartSceneStagesPlaced` also accepts
one value per entry in `stageMajorFiles`.

`HideEquipment(scene, actor, slotMask)` hides a participant's apparel by ARMO biped slot.
Use `-1` for all slots or `0` for none. OSF releases the claim at scene end or when you call
`RestoreEquipment(scene)`.

### Scene options

| Field | Meaning |
|---|---|
| `Anchor`, `HeadingDeg` | Place the scene at a reference. A negative heading uses the reference's facing. |
| `PlayerInputLockMode` | Lock player movement and combat. |
| `SceneControlsMode` | Enable player controls for directing the scene. |
| `FollowActorMode` | Play where the actors stand when on, or pin them to the anchor when off. |
| `FadeMode` | Fade to black at scene start. |
| `Camera` | Override the authored camera mode. An empty string inherits it. |
| `LoopScale` | Multiply fixed loop counts. The default is 1.0. |
| `Stage` | Zero-based starting segment for starts by ID and dynamic stage lists. Matchmaking starts at segment 0. |
| `Speed` | Initial playback speed, retained across node changes. 1.0 is normal and 0 pauses. |
| `BlendIn` | Default blend-in for dynamic file and stage starts. |

For mode fields, use `OSF.INHERIT()` (default), `OSF.OFF()` or `OSF.ON()`.
Schema-2 scenes change equipment only when requested. `StripMode` still overrides apparel handling
for registered schema-1 scenes. Use `OSFAdvanced.StartSceneRolesEx` for named roles with options.

```papyrus
; Anchor at a furniture reference
OSFTypes:SceneOptions opts = new OSFTypes:SceneOptions
opts.Anchor = akBed                                           ; opts.HeadingDeg stays -1.0 = bed's heading
int h5 = OSF.StartScene(actors, "author.scenes.demo", opts)   ; by id, anchored
int h6 = OSF.StartSceneByTags(actors, tags, opts)             ; matchmade, anchored

; Bind actors to named roles
int h7 = OSF.StartSceneRoles(actors, "author.scenes.demo", roleNames)
```

Pass a real array to array parameters. Use `new String[0]` for an empty list. Optional structs accept `None`.

## Stopping & state

```papyrus
OSF.StopScene(h)                 ; by handle (fires SCENE_END + runs the undo ledger)
OSF.StopSceneForActor(akActor)   ; by actor; false if it's in no scene
Bool playing = OSF.IsPlaying(akActor)
Actor[] roster = OSF.GetSceneParticipants(h)
```

OSF releases the scene's control, camera and equipment changes when the scene ends.

## Navigation (def-backed scenes)

```papyrus
Bool moved = OSF.AdvanceScene(h)               ; advance a segment, then follow the default edge or end
Bool went  = OSF.NavigateScene(h, "finish")    ; take a named branchable edge
int n = OSF.GetSceneEdgeCount(h)               ; branchable edges (for building a menu)
String eid = OSF.GetSceneEdgeId(h, 0)
String lbl = OSF.GetSceneEdgeLabel(h, 0)
```

In schema 2, `GetSceneStage`/`SetSceneStage` and their actor variants address a playback segment
within the current node. `OSF.GetNode(h)` returns the current global ID.
Use `OSF.ReplaceScene(h, nodeId)` to request another node with the same cast and handle.
A successful navigation or replacement queues the change. `EVENT_NODE_ENTER` confirms arrival.

## Scene-event callbacks

Register a receiver to get `OSFTypes:SceneEvent` structs (see
[dist/Scripts/Source/OSFTypes.psc](../dist/Scripts/Source/OSFTypes.psc)). Dispatch is **asynchronous**
— the payload is a snapshot struct (no dispatch-time getters).

Recent participants remain available through `GetSceneParticipants` after a scene ends. Copy them
in the end handler if you need them later. Loading another world clears these rosters and callbacks.

```papyrus
; aiScene 0 = any scene; aiEventMask is a bitmask of OSF.EVENT_*().
; Instance form — handler is an instance method on the receiver ScriptObject:
int token = OSF.RegisterSceneCallback(Self, "OnSceneEvent", 0, OSF.EVENT_ALL())

; Static form — register a GLOBAL function on a named script (no instance needed); the handler
; must be `Function OnSceneEvent(OSFTypes:SceneEvent akEvent) Global` on the script `asScript`:
int token2 = OSF.RegisterSceneCallbackStatic("MyQuestScript", "OnSceneEvent", 0, OSF.EVENT_ALL())

OSF.UnregisterSceneCallback(token)   ; same unregister for either form

Function OnSceneEvent(OSFTypes:SceneEvent akEvent)
    If akEvent.eventType == OSF.EVENT_SCENE_END()
        Actor[] roster = OSF.GetSceneParticipants(akEvent.sceneHandle)
    EndIf
EndFunction
```

Combine event bits to select which callbacks to receive.

| Function | Bit | Fires when |
|----------|----:|------------|
| `OSF.EVENT_NODE_ENTER()` | 1 | a node is entered (also dispatches that node's enter cues) |
| `OSF.EVENT_NODE_EXIT()` | 2 | a node is exited |
| `OSF.EVENT_CUE()` | 4 | a `cue` track entry fires |
| `OSF.EVENT_ACTION()` | 8 | a custom (non-`osf.*`) action fires |
| `OSF.EVENT_SCENE_END()` | 16 | the scene ended. Read `cause` for the reason. |
| `OSF.EVENT_SCENE_BEGIN()` | 32 | the scene started (fires once, before the entry node's `NODE_ENTER`) |
| `OSF.EVENT_NODE_TRANSITION()` | 64 | the handle changed nodes. `node` is the new ID and `edge` is the previous ID. |
| `OSF.EVENT_ALL()` | 65535 | every type |

Compare `akEvent.cause` with `OSF.CAUSE_COMPLETED()`, `OSF.CAUSE_CANCELLED()` or
`OSF.CAUSE_INTERRUPTED()`. Schema-2 callbacks use global node IDs. Published schema-1
scenes keep their local Papyrus node names.

`OSF.RESULT_OK()` / `RESULT_BAD_ROLE()` / `RESULT_RUNTIME_FAILURE()` / `RESULT_NO_HANDLER()` decode
`akEvent.result`.

## In-game UI, hotkeys, and the wheel tag contract

The optional **OSF Animation Browser** addon provides the browser and wheel. OSF UI renders them,
and OSF Settings handles their hotkeys. `OSF.OpenBrowser()` returns false if the browser is unavailable.

A solo, free-space, self-terminating scene tagged `player.emote.<name>` appears in the browser
and default Quick Access wheel. See [SCENE_SCHEMA.md](SCENE_SCHEMA.md).

## Discovery & diagnostics

```papyrus
int count = OSF.ReloadPacks()  ; rescan Data/OSF/**/*.osf.json and *.sounds.json
```

`ReloadPacks()` rebuilds the registry, reloads sound pools, clears clip import caches, and
returns the registered node count.

## Primitives (advanced)

`Play` / `Stop` (solo clip), `SetSpeed` / `GetSpeed` (1.0 = authored, 0 = freeze),
`SetAnchor` / `ClearAnchor` (pin a solo graph to a world point), and `GetCurrentAnimation`.


## Native C++ API

SFSE plugins can copy `OSFSceneAPI.h` and request scene ABI 2.0 from `OSF Animation.dll` at runtime.
A plugin can cache the interface at `kPostPostDataLoad`. Start, stop, and navigate scenes on the game thread.

```cpp
#include "OSFSceneAPI.h"

std::int32_t StartSolo(RE::Actor* actor, const char* nodeId)
{
    auto* api = OSF::API::RequestSceneAPI();
    if (!api || !api->IsReady()) return 0;

    RE::Actor* actors[] = {actor};
    return api->StartScene(actors, 1, nodeId, {});
}
```

A nonzero handle reserves the cast. To observe playback, register with `RegisterSceneEventCallback`
before starting. Native callbacks run synchronously. Copy any event data you need after the callback returns.
In `OSFStartOptions`, a finite non-negative `blendIn` overrides the initial blend-in duration for both
registered-node and ad-hoc starts (subsequent node transitions keep their default blend). `OSF_RegisterClipPoseV1`
callbacks also apply to first-person clips (`roles[].skeleton: "firstPerson"`).
See [OSFSceneAPI.h](../src/API/OSFSceneAPI.h) for signatures.

For catalog reads, node replacement, live playback queries, and scene preparation, request engine services with
`OSF::API::RequestEngineAPI()`. `ReplaceNode` accepts optional `blendIn` and `startTime` overrides in
`OSFTransitionOptions`, and `ReadScenePlayback` exposes the live stage, clip-local time, duration, and speed for a
scene handle. `PlayRoleAudioChannelAt` lets a native cue handler pass its owned channel, the bound actor, a literal
sound spec and the cue's `detectedNs` to play a response on the actor's moving emitter. For untimed callbacks, obtain
a timestamp with `AudioClockNs`. Close the channel at the end of its scope. A separate channel lets authored Foley
overlap the response. `SetSceneFollowUp` queues a one-shot destination taken instead of ending the scene on the next
terminal completion (while intermediate bridge-chain edges still run normally). `ReadActorEquipmentVisibility` reports
whether worn spacesuits and helmets are visually drawn on the actor, and `InputRouting` offers granular orbit-gamepad
suppression plus opt-in `SuppressSceneMenu` (`DataMenu`/Inventory lock while keeping PauseMenu open). Per-save records
use the separate persistence API.
See [OSFEngineAPI.h](../src/API/OSFEngineAPI.h), [persistence](PERSISTENCE_API.md), and the
[v2 migration guide](V2_MIGRATION.md) or [published 1.4 compatibility notes](V2_MIGRATION.md#published-14-compatibility).
