# Playing an AISS turn through OSF Animation

Use [OSFAISSVoiceExample.psc](OSFAISSVoiceExample.psc) from an AISS quest timer for
one NPC turn. It uses Cassiopeia and [OSF Animation 2.2.0](../../API.md#standalone-actor-speech).
The helper and the extra INI keys below are an integration example. They require
changes on the AISS side. OSF Animation itself has no dependency on AISS.

```papyrus
; Once, for the matching response and a fresh dispatch. Keep line on the quest.
line = OSFAISSVoiceExample.Submit(speaker, requestId, turnIndex, dispatchId)

; Immediately and on subsequent timer ticks, until a terminal receipt succeeds.
int reported = OSFAISSVoiceExample.Report(dispatchId, line)

; In the cancellation handler for this turn only, before discarding its handle.
; OSFAISSVoiceExample.Cancel(line)
```

## Send one complete clip

In AISS 5.0.63, `Source/Backend/lib/ttsProviders.js` already has the complete
`audioBuffer` in `maybeGenerateAndPlayTts`. Keep synthesis, queue ordering, scene
checks and lip animation in AISS. Select one playback route per turn. For the OSF
route, skip the external player in `enqueueAudio` and publish the dispatch only
when this clip reaches the front. Return the dialogue response without waiting
for the game to acknowledge it. The quest needs that response to find the actor.

Start with an MP3 and a placeholder shipped at
`Data/SFSE/AISS/audio/osf_voice_00.mp3`. Atomically replace it before publishing
`ready`. MO2 can miss files first created after game launch. Use the existing
`writeTtsStateIni` to include these fields alongside the topic and timing data
in `Data/SFSE/AISS/audio/tts_state.ini`.

```ini
[tts]
request_id=example_42
turn_index=1
provider=elevenlabs
ready=1
status=ready
speaker_ref_id=00001234
osf_dispatch=5c6d449f26284643955d0c659a429308
osf_source=slot
osf_volume=0.8
```

Copy the response's actual `speaker_ref_id` into the TTS state. Use a fresh
32-character lowercase hex `osf_dispatch` for every attempt, including retries.
Keep it on state updates. Pass the computed playback volume in the range 0–1.

For [memory playback](../../API.md#voice-playback-from-memory), set
`osf_source=memory` and `osf_bytes` to the exact encoded length. Have a producer
hold the complete WAV, MP3 or FLAC in `Local\OSFVoice_<osf_dispatch>` until receipt.
This needs a Windows mapping producer on the backend. Bypass AISS's cache write
for uncached lines if the goal is to avoid disk entirely.

## Match the turn and acknowledge it

Use a timer in `x2357aissquestscript.psc` that runs even with lip animation off.
Check the game session, OSF availability and version, and the response's request,
turn and actor. Skip silent turns (`provider=none`). Record the dispatch as claimed
**before** calling `Submit` so another tick cannot submit it twice.

The backend remains the only writer of `tts_state.ini`. Ship a writable
`osf_voice_ack.ini` beside it, visible to both processes. Only Papyrus writes
the receipt. Its fields are dispatch ID, state and full clip duration in
milliseconds (`-1` if unknown).

```ini
[voice]
receipt=5c6d449f26284643955d0c659a429308|2|1540
```

Accept only a complete receipt for the active dispatch. A matching receipt means
the call has returned and the backend can release the mapping. Keep a file slot
reserved while state `1` is pending. Let receipts drive the queue on this route,
including when the next clip was queued early. An estimated startup delay or
duration timer can advance the queue while the speaker is still talking.

| Receipt | AISS action |
| --- | --- |
| `1` | Keep waiting. |
| `2` | Publish `playing` once for lip sync. Wwise accepted the line. Device buffering can add delay. |
| `3` | Finish as `played`. Short clips can skip the observed `2`. |
| `4` or `-2` | Finish as `canceled` and end lip movement. Skip replay. |
| `-1` | Submission failed or was refused. Consider fallback only if the turn is still current. |
| `0` | The handle is unknown. End tracking without replay. |

The helper maps a stale request to `-2` and an immediate play refusal to `-1`.
A local `Report` result of `-3` means the INI write failed. Retry the report
without submitting audio again. On cancellation call `Cancel` with the saved
handle and keep polling for the final state. Clear handles on load. Bound all
waits, invalidate timed-out dispatches and avoid automatic replay on a missing
receipt, since the line may already have played.
