Scriptname OSFAISSVoiceExample Hidden

; Capture the dispatch when the quest accepts this response. Save the exact
; speaker reference, request, turn and current voice session alongside it.
String Function GetDispatch(String requestId, Int turnIndex, String speakerRefId) Global
    String folder = ".\\Data\\SFSE\\AISS\\responses\\"
    String dispatchId = CassiopeiaPapyrusExtender.ReadIni(folder, "latest_response", "response", "osf_dispatch")
    If dispatchId == "" || requestId == ""
        Return ""
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "latest_response", "response", "request_id") != requestId
        Return ""
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "latest_response", "response", "turn_index") != (turnIndex as String)
        Return ""
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "latest_response", "response", "speaker_ref_id") != speakerRefId
        Return ""
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "latest_response", "response", "osf_dispatch") != dispatchId
        Return ""
    EndIf
    Return dispatchId
EndFunction

; A previous turn may still own this record when the response arrives.
String Function CurrentVoice() Global
    Return CassiopeiaPapyrusExtender.ReadIni(".\\Data\\SFSE\\AISS\\audio\\", "tts_state", "tts", "osf_voice")
EndFunction

; The quest claims the matching dispatch once and guards against session changes.
; -4 is local to this example. A stale or invalid record must never be acknowledged.
Int Function Submit(String wire, String dispatchId, String sessionId, String requestId, Int turnIndex, String speakerRefId) Global
    If wire == "" || dispatchId == "" || sessionId == "" || requestId == ""
        Return -4
    EndIf
    String[] fields = CassiopeiaPapyrusExtender.SplitStr(wire, "|")
    If fields.Length != 5 || fields[0] != dispatchId || fields[1] != sessionId
        Return -4
    EndIf
    String folder = ".\\Data\\SFSE\\AISS\\audio\\"
    If CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "request_id") != requestId
        Return -4
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "turn_index") != (turnIndex as String)
        Return -4
    EndIf
    Actor speaker = None
    If speakerRefId != "" && speakerRefId != "00000000"
        speaker = Game.GetForm(CassiopeiaPapyrusExtender.HexToInt(speakerRefId)) as Actor
    EndIf
    If CurrentVoice() != wire
        Return -4
    EndIf
    If !speaker || speaker.IsDisabled() || speaker.IsDead()
        Return OSFVoice.CANCELLED()
    EndIf
    Return OSFVoice.PlayFromSharedMemory(speaker, dispatchId, fields[2] as Int, fields[3] as Float)
EndFunction

; Report only the current owner's result. Retry a failed write without replaying.
Int Function Report(String dispatchId, Int line) Global
    If dispatchId == "" || line < OSFVoice.CANCELLED()
        Return -4
    EndIf
    Int result = line
    Int durationMs = -1
    If line > 0
        result = OSFVoice.GetPlaybackState(line)
        Float seconds = OSFVoice.GetDuration(line)
        If seconds >= 0.0
            durationMs = (seconds * 1000.0) as Int
        EndIf
    ElseIf line == 0
        ; Immediate refusal. A queried 0 means unknown and must never trigger a replay.
        result = OSFVoice.FAILED()
    EndIf
    String value = dispatchId + "|" + (result as String) + "|" + (durationMs as String)
    If CassiopeiaPapyrusExtender.WriteIni(".\\Data\\SFSE\\AISS\\audio\\", "osf_voice_ack", "voice", "receipt", value)
        Return result
    EndIf
    Return -3
EndFunction

Bool Function Cancel(Int line) Global
    Return OSFVoice.StopByHandle(line)
EndFunction
