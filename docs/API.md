# OSF Animation API

[Scenes](#starting-scenes) · [Callbacks](#scene-event-callbacks) · [Actor speech](#standalone-actor-speech) · [Clips](#clips-and-tools) · [Native C++](#native-c-api)

## Starting scenes

Call [OSF.StartScene](../dist/Scripts/Source/OSF.psc) with the actors and a [global node ID](SCENE_SCHEMA.md).
Try the built-in `"pair"` scene with two available human actors, then substitute your own ID.

```papyrus
Int Function StartPair(Actor firstActor, Actor secondActor)
    If !OSF.IsReady()
        Return 0
    EndIf
    Actor[] actors = new Actor[2]
    actors[0] = firstActor
    actors[1] = secondActor
    Return OSF.StartScene(actors, "pair")
EndFunction
```

`0` means the start failed. Otherwise, keep the **scene handle** to control playback.
OSF reserves the actors immediately. A [callback](#scene-event-callbacks) tells you when playback begins.

| To start by | Call |
| --- | --- |
| Tags | `OSF.StartSceneByTags(actors, tags)` |
| Tag filters | `OSF.StartSceneByTagsQuery(actors, allOf, anyOf, noneOf)` |
| Named roles in actor order | `OSF.StartSceneRoles(actors, nodeId, roles)` |
| Furniture | `OSF.StartSceneAtAnchor(actors, furniture, tags)` |

A nonempty `anyOf` requires at least one match. Pass `new String[0]` for unused filters.
Use [OSF.StartSceneByQuery](examples/query-handoff/README.md) to combine tags and roles.
`OSF.FindSceneByQuery` returns a matching ID without starting playback.

### Scene options

Pass [SceneOptions](../dist/Scripts/Source/OSFTypes.psc) as the last argument to `StartScene` or `StartSceneByTags`.
Omit it to use the scene defaults.

```papyrus
OSFTypes:SceneOptions opts = new OSFTypes:SceneOptions
opts.Anchor = furniture
opts.FadeMode = OSF.OFF()
Int handle = OSF.StartScene(actors, nodeId, opts)
```

`Anchor` sets the position and facing. Set `HeadingDeg` to override the facing.
`Stage` counts from 0. `Speed` defaults to 1.0. Set it to 0 to pause.
Mode fields accept `OSF.ON()`, `OSF.OFF()` or `OSF.INHERIT()`.

## Controlling a scene

| Task | Call |
| --- | --- |
| Read the current node and cast | `OSF.GetNode(handle)`, `OSF.GetSceneParticipants(handle)` |
| Read or change the current segment | `OSF.GetSceneStage(handle)`, `OSF.SetSceneStage(handle, index)` |
| Advance to the next segment or default branch | `OSF.AdvanceScene(handle)` |
| List branches for a menu | `OSF.GetSceneEdgeCount(handle)`, `OSF.GetSceneEdgeId(handle, i)`, `OSF.GetSceneEdgeLabel(handle, i)` |
| Take a branch | `OSF.NavigateScene(handle, edgeId)` |
| Switch nodes with the same cast and handle | `OSF.ReplaceScene(handle, nodeId)` |
| Stop and restore camera, controls and equipment | `OSF.StopScene(handle)` or `OSF.StopSceneForActor(akActor)` |

Navigation and replacement queue a change. Wait for `OSF.EVENT_NODE_ENTER()` to confirm it.

## Scene-event callbacks

Call `StartWatching()` once before `activeHandle = StartPair(firstActor, secondActor)`.
The scene filter `0` subscribes to all scenes, so the handler checks the saved handle.

```papyrus
Int token
Int activeHandle

Function StartWatching()
    token = OSF.RegisterSceneCallback(Self, "OnSceneEvent", 0, OSF.EVENT_ALL())
EndFunction

Function OnSceneEvent(OSFTypes:SceneEvent akEvent)
    If akEvent.sceneHandle == activeHandle && akEvent.eventType == OSF.EVENT_SCENE_END()
        Debug.Trace("Scene ended with cause " + akEvent.cause)
        activeHandle = 0
    EndIf
EndFunction
```

- `OSF.EVENT_SCENE_BEGIN()` confirms playback. If preparation fails, you can receive an end event without a begin.
- `OSF.EVENT_CUE()` supplies the cue ID in `akEvent.cue`. See [SceneEvent](../dist/Scripts/Source/OSFTypes.psc) for all fields.
- On `OSF.EVENT_SCENE_END()`, compare `cause` with `OSF.CAUSE_COMPLETED()`, `OSF.CAUSE_CANCELLED()` or `OSF.CAUSE_INTERRUPTED()`.

Papyrus delivers events asynchronously. Call `OSF.UnregisterSceneCallback(token)` when done.
Register again after loading a save.

## Standalone actor speech

[OSFVoice](../dist/Scripts/Source/OSFVoice.psc) requires OSF Animation 2.2.0 or later.
Play a loose WAV or MP3 on a loaded actor without starting a scene. Paths are relative to `Data`.
The optional volume ranges from 0 to 1 and defaults to 1.

```papyrus
Int line = OSFVoice.PlayFile(speaker, "OSF/MyMod/greeting.wav", 0.8)
```

`0` means OSF refused the request. For a positive handle, check `OSFVoice.GetPlaybackState(line)`
on a timer while the line is pending or playing. `OSFVoice.GetDuration(line)` returns seconds or `-1` if unknown.

| State | Value | Meaning |
| --- | ---: | --- |
| `OSFVoice.PENDING()` | 1 | Preparing the clip. Keep the file unchanged. |
| `OSFVoice.PLAYING()` | 2 | Playback started. |
| `OSFVoice.FINISHED()` | 3 | The line ended normally. |
| `OSFVoice.INTERRUPTED()` | 4 | The line stopped during playback. |
| `OSFVoice.CANCELLED()` | -2 | The request was cancelled before playback. |
| `OSFVoice.FAILED()` | -1 | OSF could not play the clip. |
| `OSFVoice.UNKNOWN()` | 0 | The handle is invalid or expired. |

Each actor can speak one line at a time. A new request cancels any pending line and replaces
the playing line once the new clip starts. Use `OSFVoice.StopByHandle(line)` to cancel just
your line. `OSFVoice.StopForActor(speaker)` also stops other mods' standalone speech. Discard handles on load.

With MO2, use filenames that exist when the game starts. New files may be invisible until restart.

## Clips and tools

- Play a clip with `OSF.Play(akActor, "OSF/MyMod/wave.glb")`. Check `OSF.IsPlaying(akActor)` or call `OSF.Stop(akActor)`.
- Use [OSFAdvanced](../dist/Scripts/Source/OSFAdvanced.psc) for synchronized files, sequences, equipment and load errors.
- `OSF.ReloadPacks()` rescans scene and sound files and returns the registered node count.
- `OSF.OpenBrowser()` opens the optional Animation Browser. It returns false if unavailable.

## Native C++ API

Copy [OSFSceneAPI.h](../src/API/OSFSceneAPI.h) into your SFSE plugin. Start, navigate and stop scenes on the game thread.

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

Native scene callbacks run synchronously. Register with `RegisterSceneEventCallback` before starting
and copy any data you need to keep. Use [RequestEngineAPI](../src/API/OSFEngineAPI.h) for catalog queries,
live playback and speech. Services 1.1 adds file and [memory playback](VOICE_FROM_MEMORY.md#native-c),
state and duration queries, and stopping by actor or handle.
For per-save data, see [OSFPersistenceAPI.h](../src/API/OSFPersistenceAPI.h).

### Player compose callbacks

Resolve [OSF_RegisterComposeV1](../src/API/OSFComposeAPI.h) from OSF Animation after startup.
Plugins using OSF Locomotion can instead call `RegisterComposeCallbacks` on Character Bus v1.
Choose one registration path. On the third-person player model, edit only your own joints before composition
or copy world transforms afterward when `world` is available.

### Native clip pose callback

Register [OSF_RegisterClipPoseV1](../src/API/OSFClipPose.h) before playback to edit up to 64
joints on a specific clip. Skip missing joints (null slots).

Both pose APIs run on engine jobs. Keep callbacks and user data alive for the process lifetime.
Never block, call OSF or game services, or retain pose pointers.
