# Playing an AISS turn through OSF Animation

AISS queues each NPC reply and owns the speaker, lip timing and fallback player.
[OSF Animation 2.2.0](../../API.md#voice-playback-from-memory) copies a complete
clip from shared memory and plays it on that actor. The
[Papyrus helper](OSFAISSVoiceExample.psc) shows how a quest using Cassiopeia can
talk to the AISS backend. Compile against [OSFVoice.psc](../../../dist/Scripts/Source/OSFVoice.psc)
and install its matching PEX with the engine. Both sides need the voice integration.
OSF Animation ships the voice API. The quest helper is an example for AISS authors.

## Follow one turn

```papyrus
; When the quest accepts a response, save these values with this turn.
String dispatchId = OSFAISSVoiceExample.GetDispatch(requestId, turnIndex, speakerRefId)
; Ignore empty or duplicate IDs. Start one bounded worker per accepted dispatch.

; On a worker tick, while the saved session still matches the quest's session
String wire = OSFAISSVoiceExample.CurrentVoice()
If wire == ""
    Return ; Wait for the queue on a later tick.
EndIf
String[] fields = CassiopeiaPapyrusExtender.SplitStr(wire, "|")
If fields.Length == 0 || fields[0] != dispatchId
    Return ; Another line still owns the queue.
EndIf
If fields.Length != 5 || fields[1] != sessionId
    Return ; End this worker on fallback, malformed data or a stale session.
EndIf

; Claim this dispatch once. Store the handle and deadline on the owning turn.
Int line = OSFAISSVoiceExample.Submit(wire, dispatchId, sessionId, requestId, turnIndex, speakerRefId)
If line == -4
    Return ; Lost ownership. Don't write a receipt.
EndIf
Int reported = OSFAISSVoiceExample.Report(dispatchId, line)
; On later ticks, repeat only Report until the terminal receipt succeeds.
; To cancel this turn, call OSFAISSVoiceExample.Cancel(line) for a positive handle.
```

The snippet shows three separate quest steps. Capture the response once, poll
until this dispatch reaches the front, then submit **once** and poll its handle.
Keep the worker running even if lip animation is disabled. The response can
change while the previous turn still owns the audio queue. Never substitute the
current conversation target for the saved speaker.

## Files and ownership

All paths below are relative to `Data/SFSE/AISS/`. These examples use the same
dispatch throughout.

1. The quest publishes a fresh nine-digit `voice_session` in `requests/active_plugins.ini`
   under `[osf_animation]` when OSF is ready and version 2.2.0 or later. On load,
   stop the old handle, clear pending turns and rotate the session. Clear the
   session when unavailable. The backend checks readiness, version and session.
2. With `playback_route = "osf"`, the backend generates a fresh 32-character
   lowercase hex token per attempt. It returns the dialogue response without
   waiting for playback. Capture these fields from `responses/latest_response.ini`.

```ini
[response]
request_id=example_42
turn_index=1
speaker_ref_id=00001234
osf_dispatch=5c6d449f26284643955d0c659a429308
```

3. At the front of the queue, the backend writes the complete encoded clip
   (WAV, MP3 or FLAC, up to 16 MiB) to `Local\OSFVoice_<dispatch>`. It publishes
   one `osf_voice` value in `audio/tts_state.ini`. The fields are dispatch,
   session, exact byte count, volume and maximum playback seconds. Only the
   backend writes this file. Keep the mapping open and unchanged until a matching
   receipt arrives or the dispatch expires.

```ini
[tts]
request_id=example_42
turn_index=1
osf_voice=5c6d449f26284643955d0c659a429308|124567890|1200|0.7500|20
```

4. The quest checks the session, request, turn and speaker and calls
   `OSFVoice.PlayFromSharedMemory`. OSF copies the bytes before returning. Only the
   quest writes `audio/osf_voice_ack.ini`. Its receipt contains the dispatch,
   state and full duration in milliseconds (`-1` while unknown).

```ini
[voice]
receipt=5c6d449f26284643955d0c659a429308|2|1540
```

## Finish, cancel or fall back

The quest polls `OSFVoice.GetPlaybackState(line)` and reads `OSFVoice.GetDuration(line)`.
Use `OSFVoice.PENDING()` and `OSFVoice.PLAYING()` to decide when to poll again.
Keep the [numeric state values](../../API.md#standalone-actor-speech) in receipts.

Accept only a complete receipt for the current dispatch. The first valid receipt
allows the backend to close the mapping, including when the state is still pending.

| Receipt state | Backend action |
| --- | --- |
| `1` | Wait for OSF to finish preparing the clip. |
| `2` | Start lip timing once. Wwise accepted the line. |
| `3` | Finish as played. Short clips can skip the observed `2`. |
| `4` or `-2` | End lip movement and cancel without replay. |
| `-1` | Allow the existing player only if playback never started and the turn is still current. |
| `0` | The handle is unknown. End tracking without replay. |

`Report` maps an immediate refusal (handle zero) to `-1`. Its local `-3` means
retry the receipt write with the same handle. A local `-4` means abandon the
worker without acknowledging a stale record. Neither local value goes on disk.

If mapping creation fails before publication, AISS can reuse the synthesis with
its existing player. A matching `<dispatch>|fallback` ends the quest's wait for
that turn. Never replay on a missing receipt, interruption or timeout.

Bound the queue wait separately from the 12-second startup timeout. On state `2`,
use the maximum seconds from `fields[4]`. If the record changes or playback times
out, stop only that handle with `OSFVoice.StopByHandle`. Allow up to five seconds for
the end callback. Stop reporting once another dispatch owns the quest's handle.
With caching disabled, successful memory playback needs no audio file.
