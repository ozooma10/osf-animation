ScriptName OSFVoice Native Hidden

; Standalone actor speech in OSF Animation 2.2.0. No scene required.
; Use OSF.IsReady() and OSF.GetVersion() to check the installed framework.

; Play a complete loose file relative to Data.
; Returns a positive temporary handle, or 0 if refused. Never save handles across loads.
; One line per actor. New requests supersede pending lines. Volume 0..1, ignored for raw WEM.
int Function PlayFile(Actor akActor, string asFile, float afVolume = 1.0) Global Native

; Copy one complete clip (up to 16 MiB) from Local\OSFVoice_<token> before returning.
; Pass just the token (1-64 lowercase ASCII letters, digits, _ or -) and the exact byte count.
; WAV/MP3/FLAC use the defaults. Raw interleaved signed PCM16 LE needs Hz and 1 or 2 channels.
; Returns the same kind of handle as PlayFile. A zero result means refusal.
int Function PlayFromSharedMemory(Actor akActor, string asToken, int aiBytes, float afVolume = 1.0, int aiSampleRate = 0, int aiChannels = 0) Global Native

; -2 cancelled before posting, -1 failed, 0 unknown, 1 pending, 2 posted to Wwise.
; 3 finished without an OSF stop, 4 interrupted after posting. Both require the Wwise end callback.
; Keep the file unchanged while pending. Only the last 256 terminal outcomes are retained.
int Function GetPlaybackState(int aiVoice) Global Native

; Full clip length in seconds or -1 if unavailable. WEM duration can arrive after posting.
float Function GetDuration(int aiVoice) Global Native

; Cancel this pending line or request a stop of this playing line only. Other handles are unaffected.
; False for invalid, expired, ended or already stopping handles. A posted line stays PLAYING until its end.
bool Function StopByHandle(int aiVoice) Global Native

; Stops the actor's standalone voice and cancels pending speech. False for None.
bool Function StopForActor(Actor akActor) Global Native

; Playback states returned by GetPlaybackState. Only PENDING and PLAYING are active.
int Function CANCELLED() Global
    return -2
EndFunction
int Function FAILED() Global
    return -1
EndFunction
int Function UNKNOWN() Global
    return 0
EndFunction
int Function PENDING() Global
    return 1
EndFunction
int Function PLAYING() Global
    return 2
EndFunction
int Function FINISHED() Global
    return 3
EndFunction
int Function INTERRUPTED() Global
    return 4
EndFunction
