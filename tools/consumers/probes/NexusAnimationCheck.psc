Scriptname NexusAnimationCheck Hidden
Function Check(string logName, string label, bool result) Global
    Debug.TraceUser(logName, "CHECK " + label + " " + result)
EndFunction
bool Function Playing(Actor a, bool expected) Global
    int i = 0
    while OSF.IsPlaying(a) != expected && i < 90
        Utility.Wait(0.05)
        i += 1
    endwhile
    return OSF.IsPlaying(a) == expected
EndFunction
Function Run(string logName) Global
    Debug.OpenUserLog(logName)
    Actor player = Game.GetPlayer()
    Actor peer = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    peer.Enable()
    peer.MoveTo(player)
    int i = 0
    while !peer.Is3DLoaded() && i < 120
        Utility.Wait(0.1)
        i += 1
    endwhile
    Check(logName,"fixture_ready",OSF.IsReady() && peer.Is3DLoaded())
    Actor[] solo = new Actor[1]
    solo[0] = peer
    Actor[] pair = new Actor[2]
    pair[0] = peer
    pair[1] = player
    int h = User:x2357aissactions.AISSStartSceneById(solo,"x2357.social.hands_on_hips",None,"","",player,peer)
    Check(logName,"aiss_solo_admitted",h > 0)
    Check(logName,"aiss_solo_playing",Playing(peer,true))
    Check(logName,"aiss_solo_node",OSF.GetNode(h) == "x2357.social.hands_on_hips")
    Check(logName,"aiss_solo_stop",OSF.StopScene(h))
    Check(logName,"aiss_solo_stopped",Playing(peer,false))
    h = User:x2357aissactions.AISSStartSceneById(pair,"x2357.social.walkup_brief_hug",None,"","",player,peer)
    Check(logName,"aiss_pair_admitted",h > 0)
    Check(logName,"aiss_pair_playing",Playing(peer,true) && Playing(player,true))
    Check(logName,"aiss_pair_node",OSF.GetNode(h) == "x2357.social.walkup_brief_hug")
    Check(logName,"aiss_pair_stop",OSF.StopScene(h))
    Check(logName,"aiss_pair_stopped",Playing(peer,false) && Playing(player,false))
    h = User:x2357aissactions.AISSStartSceneById(solo,"nexus.check.missing",None,"","",player,peer)
    Check(logName,"aiss_invalid_id",h == 0 && !OSF.IsPlaying(peer))
    h = OSF.StartScene(solo,"osfautonomous.solo.standing_touch")
    Check(logName,"autonomous_authored_admitted",h > 0)
    Check(logName,"autonomous_authored_playing",Playing(peer,true))
    Check(logName,"autonomous_authored_stop",OSF.StopScene(h))
    Check(logName,"autonomous_authored_stopped",Playing(peer,false))
    OSF_AutonomousManagerScript manager = Game.GetFormFromFile(0x801,"OSFAutonomous.esm") as OSF_AutonomousManagerScript
    Check(logName,"autonomous_quest",manager && manager.IsBoundInstance())
    if manager
        Check(logName,"autonomous_test_settings",OSFSettings.SetBool("osf.autonomous","bSoloDowntime",true) && OSFSettings.SetFloat("osf.autonomous","fSoloChance",100.0) && OSFSettings.SetBool("osf.autonomous","bSoloPrivateOnly",false) && OSFSettings.SetBool("osf.autonomous","bStopOnPlayerWalkIn",false))
        manager.TryStartSoloScene(solo)
        Check(logName,"autonomous_manager_playing",Playing(peer,true))
        manager.AuditActiveScenes()
        Check(logName,"autonomous_manager_retains",OSF.IsPlaying(peer))
        manager.EmergencyStopAll()
        Check(logName,"autonomous_cleanup",Playing(peer,false))
    endif
    Debug.TraceUser(logName,"DONE")
EndFunction
