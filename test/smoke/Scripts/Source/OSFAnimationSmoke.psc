ScriptName OSFAnimationSmoke Native Hidden

Function Report(string runId, bool ready, string version, int token) Global Native
Function ReportEvent(int sceneHandle, int eventType, string cue) Global Native
Function ReportPeer(string runId, Actor peer) Global Native
Function ReportRetired(string runId) Global Native
Function ReportVoice(int handle, int observed, float seconds, bool stopped, int ended, bool refused, string version) Global Native

Function ProbeVoice(string token, int lengthBytes, bool raw) Global
    Actor player = Game.GetPlayer()
    if token != ""
        bool invalid = OSF.PlayVoiceFromMemory(player, token, -1) == 0 && OSF.PlayVoiceFromMemory(player, token, lengthBytes, 1.0, 24000, 0) == 0
        int memoryLine
        if raw
            memoryLine = OSF.PlayVoiceFromMemory(player, token, lengthBytes, 0.5, 24000, 1)
        else
            memoryLine = OSF.PlayVoiceFromMemory(player, token, lengthBytes)
        endif
        ; The producer may close the mapping as soon as this call returns.
        ReportVoice(memoryLine, OSF.GetVoiceState(memoryLine), OSF.GetVoiceDuration(memoryLine), false, 0, invalid, OSF.GetVersion())
        return
    endif
    bool refused = OSF.PlayVoice(player, "../bad.wav") == 0 && OSF.GetVoiceState(0) == 0 && OSF.GetVoiceDuration(0) == -1.0
    int handle = OSF.PlayVoice(player, "OSF/OneShot/play.wav")
    int tries = 0
    while OSF.GetVoiceState(handle) == 1 && tries < 80
        Utility.Wait(0.05)
        tries += 1
    endwhile
    int observed = OSF.GetVoiceState(handle)
    float seconds = OSF.GetVoiceDuration(handle)
    bool stopped = OSF.StopVoiceByHandle(handle)
    refused = refused && !OSF.StopVoiceByHandle(handle) && !OSF.StopVoiceByHandle(0)
    tries = 0
    while OSF.GetVoiceState(handle) == 2 && tries < 80
        Utility.Wait(0.05)
        tries += 1
    endwhile
    ReportVoice(handle, observed, seconds, stopped, OSF.GetVoiceState(handle), refused, OSF.GetVersion())
EndFunction

Function Probe(string runId) Global
    int token = OSF.RegisterSceneCallbackStatic("OSFAnimationSmoke", "OnSceneEvent")
    Report(runId, OSF.IsReady(), OSF.GetVersion(), token)
EndFunction

Function SpawnPeer(string runId) Global
    Actor player = Game.GetPlayer()
    Actor peer = player.PlaceActorAtMe(player.GetBaseObject() as ActorBase)
    ReportPeer(runId, peer)
EndFunction

Function RetirePeer(string runId, Actor peer) Global
    if peer != None
        peer.Disable()
        peer.Delete()
    endif
    ReportRetired(runId)
EndFunction

Function OnSceneEvent(OSFTypes:SceneEvent data) Global
    if data != None
        ReportEvent(data.sceneHandle, data.eventType, data.cue)
    endif
EndFunction
