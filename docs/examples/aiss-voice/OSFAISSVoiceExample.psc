Scriptname OSFAISSVoiceExample Hidden

; Example for an AISS quest timer. The backend owns tts_state.ini.
; Call once per fresh dispatch, after checking the game session and OSF version.
; Pass the actor from the matching response, never a substitute speaker.
Int Function Submit(Actor speaker, String requestId, Int turnIndex, String dispatchId) Global
    String folder = ".\\Data\\SFSE\\AISS\\audio\\"
    If !speaker || requestId == "" || dispatchId == ""
        Return -2
    EndIf
    If CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "osf_dispatch") != dispatchId
        Return -2
    EndIf
    String request = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "request_id")
    String turn = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "turn_index")
    String refId = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "speaker_ref_id")
    String provider = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "provider")
    String status = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "status")
    String ready = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "ready")
    If request != requestId || turn != (turnIndex as String) || ready != "1" || status != "ready" || provider == "" || provider == "none"
        Return -2
    EndIf
    If refId == "" || CassiopeiaPapyrusExtender.HexToInt(refId) != speaker.GetFormID() || speaker.IsDisabled() || speaker.IsDead()
        Return -2
    EndIf
    String source = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "osf_source")
    Int byteCount = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "osf_bytes") as Int
    String gain = CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "osf_volume")
    If gain == ""
        Return -2
    EndIf
    Float volume = gain as Float
    ; Each key is read separately. Recheck the dispatch before starting a line.
    If CassiopeiaPapyrusExtender.ReadIni(folder, "tts_state", "tts", "osf_dispatch") != dispatchId
        Return -2
    EndIf
    If source == "memory"
        Return OSF.PlayVoiceFromMemory(speaker, dispatchId, byteCount, volume)
    ElseIf source == "slot"
        Return OSF.PlayVoice(speaker, "SFSE/AISS/audio/osf_voice_00.mp3", volume)
    EndIf
    Return -2
EndFunction

; Call on submission and again from the quest timer. Return the reported OSF state.
; -3 is local to this example and means retry the write without resubmitting audio.
Int Function Report(String dispatchId, Int line) Global
    Int result = line
    Int durationMs = -1
    If line > 0
        result = OSF.GetVoiceState(line)
        Float seconds = OSF.GetVoiceDuration(line)
        If seconds >= 0.0
            durationMs = (seconds * 1000.0) as Int
        EndIf
    ElseIf line == 0
        ; Immediate refusal. A queried 0 means unknown and must never trigger a replay.
        result = -1
    EndIf
    String value = dispatchId + "|" + (result as String) + "|" + (durationMs as String)
    If CassiopeiaPapyrusExtender.WriteIni(".\\Data\\SFSE\\AISS\\audio\\", "osf_voice_ack", "voice", "receipt", value)
        Return result
    EndIf
    Return -3
EndFunction

; Use the handle kept with the cancelled turn. Poll until terminal even if stop returns false.
Bool Function Cancel(Int line) Global
    Return OSF.StopVoiceByHandle(line)
EndFunction
