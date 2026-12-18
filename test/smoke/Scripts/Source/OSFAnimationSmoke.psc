ScriptName OSFAnimationSmoke Native Hidden

Function Report(string runId, bool ready, string version, int token) Global Native
Function ReportEvent(int sceneHandle, int eventType, string cue) Global Native
Function ReportPeer(string runId, Actor peer) Global Native
Function ReportRetired(string runId) Global Native
Function ReportVoice(int handle, int observed, float seconds, bool stopped, int ended, bool refused, string version) Global Native

Function ProbeVoice(string token, int lengthBytes, bool raw) Global
    Actor player = Game.GetPlayer()
    if token != ""
        bool invalid = OSFVoice.PlayFromSharedMemory(player, token, -1) == 0 && OSFVoice.PlayFromSharedMemory(player, token, lengthBytes, 1.0, 24000, 0) == 0
        int memoryLine
        if raw
            memoryLine = OSFVoice.PlayFromSharedMemory(player, token, lengthBytes, 0.5, 24000, 1)
        else
            memoryLine = OSFVoice.PlayFromSharedMemory(player, token, lengthBytes)
        endif
        ; The producer may close the mapping as soon as this call returns.
        ReportVoice(memoryLine, OSFVoice.GetPlaybackState(memoryLine), OSFVoice.GetDuration(memoryLine), false, 0, invalid, OSF.GetVersion())
        return
    endif
    bool refused = OSFVoice.PlayFile(player, "../bad.wav") == 0 && OSFVoice.GetPlaybackState(0) == OSFVoice.UNKNOWN() && OSFVoice.GetDuration(0) == -1.0
    refused = refused && !OSFVoice.StopForActor(None) && OSFVoice.CANCELLED() == -2 && OSFVoice.FAILED() == -1
    refused = refused && OSFVoice.FINISHED() == 3 && OSFVoice.INTERRUPTED() == 4
    int handle = OSFVoice.PlayFile(player, "OSF/OneShot/play.wav")
    int tries = 0
    while OSFVoice.GetPlaybackState(handle) == OSFVoice.PENDING() && tries < 80
        Utility.Wait(0.05)
        tries += 1
    endwhile
    int observed = OSFVoice.GetPlaybackState(handle)
    float seconds = OSFVoice.GetDuration(handle)
    bool stopped = OSFVoice.StopByHandle(handle)
    refused = refused && !OSFVoice.StopByHandle(handle) && !OSFVoice.StopByHandle(0)
    tries = 0
    while OSFVoice.GetPlaybackState(handle) == OSFVoice.PLAYING() && tries < 80
        Utility.Wait(0.05)
        tries += 1
    endwhile
    ReportVoice(handle, observed, seconds, stopped, OSFVoice.GetPlaybackState(handle), refused, OSF.GetVersion())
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
