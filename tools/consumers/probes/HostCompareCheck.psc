Scriptname HostCompareCheck Hidden
Function Check(string label, string name, bool result) Global
    Debug.TraceUser(label,"CHECK "+name+" "+result)
EndFunction
bool Function WaitPlay(Actor subject, bool value) Global
    int ticks = 0
    while OSF.IsPlaying(subject) != value && ticks < 45
        Utility.Wait(0.1)
        ticks += 1
    endwhile
    return OSF.IsPlaying(subject) == value
EndFunction
Function Run(string label) Global
    Debug.OpenUserLog(label)
    Actor player = Game.GetPlayer()
    Actor peer = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    peer.Enable()
    peer.MoveTo(player)
    Utility.Wait(1.5)
    peer.SetPosition(player.GetPositionX()+0.7,player.GetPositionY(),player.GetPositionZ())
    Check(label,"ready",OSF.IsReady() && peer.Is3DLoaded())
    OSFCompanionsManager manager = Game.GetFormFromFile(0x800,"OSFCompanions.esm") as OSFCompanionsManager
    Check(label,"companions_quest",manager != None)
    if manager
        Debug.TraceUser(label,"ELIGIBILITY "+manager.Eligibility(peer))
    endif
    Check(label,"companions_request",OSFCompanions.HugSarah())
    Check(label,"companions_playing",WaitPlay(player,true) && OSF.IsPlaying(peer))
    Check(label,"companions_stop",OSFCompanions.Stop() && WaitPlay(player,false))
    bool ready = OSFIntimacy.IsReady()
    Check(label,"intimacy_ready",ready)
    if ready
        OSFIntimacy.SetActorConfiguration(player, "{\"body\":\"haters\",\"access\":{\"hands.free\":true,\"legs.spread\":true,\"access.oral\":true,\"access.anal\":true}}")
        OSFIntimacy.SetActorConfiguration(peer, "{\"body\":null,\"access\":{\"access.vaginal\":true,\"legs.spread\":true}}")
    endif
    OSFSeduce.Bridge(peer,player)
    Check(label,"seduce_playing",WaitPlay(player,true) && OSF.IsPlaying(peer))
    int encounter = OSFIntimacy.GetEncounterForActor(player)
    Check(label,"seduce_owner",encounter > 0 && OSFIntimacy.GetEncounterOwner(encounter) == "OSFSeduce")
    if encounter > 0
        OSFIntimacy.StopEncounter(encounter)
        WaitPlay(player,false)
    endif
    Check(label,"defeat_request",OSFDefeat.DefeatActor(player,peer))
    Utility.Wait(2.0)
    Check(label,"defeat_state",OSFDefeat.IsDefeated(player))
    Check(label,"defeat_animation",WaitPlay(player,true))
    Check(label,"defeat_recover_request",OSFDefeat.RecoverActor(player))
    Utility.Wait(2.0)
    Check(label,"defeat_recovered",!OSFDefeat.IsDefeated(player) && !OSF.IsPlaying(player))
    SuitProtocolNative.DebugDumpProtocol()
    Check(label,"suit_helmet_pose",SuitProtocolNative.ToggleHelmetHold())
    Utility.Wait(1.0)
    Debug.TraceUser(label,"SUIT_PLAYING "+OSF.IsPlaying(player))
    Debug.TraceUser(label,"DONE")
    Debug.CloseUserLog(label)
EndFunction
