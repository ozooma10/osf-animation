# Voice playback from memory

OSF Animation 2.2.0 accepts one complete clip per call. OSF copies the bytes before returning.
A new request for the same actor replaces pending work, so send a whole line at once.

| Input (1 byte to 16 MiB) | Sample rate | Channels |
| --- | --- | --- |
| WAV, MP3 or FLAC including the header | 0 | 0 |
| Interleaved signed PCM16 little-endian, whole frames | 8,000–96,000 Hz | 1 or 2 |

## External generator and Papyrus

Create a mapping named `Local\OSFVoice_<token>` in the game's Windows session.
Use a fresh token of 1–64 lowercase ASCII letters, digits, underscores or hyphens.

```csharp
using System;
using System.IO.MemoryMappedFiles;

string token = Guid.NewGuid().ToString("N");
using var mapping = MemoryMappedFile.CreateNew(@"Local\OSFVoice_" + token, audio.Length);
using (var view = mapping.CreateViewStream())
    view.Write(audio, 0, audio.Length);
// Send token and audio.Length to the quest. Wait for its reply before leaving this scope.
```

Keep the mapping open and unchanged until the quest acknowledges the call or the request expires.
Pass only the token and exact byte count for encoded audio.

```papyrus
Int line = OSFVoice.PlayFromSharedMemory(speaker, token, byteCount)
```

For raw 24 kHz mono PCM, use `OSFVoice.PlayFromSharedMemory(speaker, token, byteCount, 1.0, 24000, 1)`.
Acknowledge the call even if it returns `0`. See the [AISS example](examples/aiss-voice/README.md)
for queue handling and fallback.

## Native C++

Request [engine services 1.1](../src/API/OSFEngineAPI.h) for all standalone voice functions.
Start and stop playback on the game thread. You can query state and duration on any thread.

```cpp
if (const auto* api = OSF::API::RequestEngineAPI(0x00010001)) {
    if (!encoded.empty() && encoded.size() <= (16u << 20)) {
        const auto line = api->PlayVoiceFromMemory(speaker, encoded.data(),
            static_cast<std::uint32_t>(encoded.size()), 1.0f, 0, 0);
        // Keep a positive handle for GetVoiceState, GetVoiceDuration and StopVoiceByHandle.
    }
}
```

Both APIs use the [same playback states as file playback](API.md#standalone-actor-speech).
A zero handle means refusal. A positive handle can still fail during decoding or submission.
