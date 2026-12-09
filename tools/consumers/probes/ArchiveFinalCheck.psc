Scriptname ArchiveFinalCheck Hidden
; AISS 5.0 playback plus registered-gear auto-equip for the Cumstellation
; add-on and OSF Attachments.
Function Check(string label, string name, bool passed) Global
    Debug.TraceUser(label,"CHECK "+name+" "+passed)
EndFunction
bool Function WaitPlaying(Actor subject) Global
    int ticks = 0
    while !OSF.IsPlaying(subject) && ticks < 80
        Utility.Wait(0.1)
        ticks += 1
    endwhile
    return OSF.IsPlaying(subject)
EndFunction
Function Run(string label) Global
    Debug.OpenUserLog(label)
    Actor player = Game.GetPlayer()
    Actor peer = Game.GetFormFromFile(0x5986,"Starfield.esm") as Actor
    peer.Enable()
    peer.MoveTo(player)
    Utility.Wait(1.0)
    Actor[] cast = new Actor[1]
    cast[0] = player
    Form gear = Game.GetFormFromFile(0x880,"x2357liquidoverlay.esm")
    Quest overlay = Game.GetFormFromFile(0x800,"x2357liquidoverlay.esm") as Quest
    Check(label,"overlay_quest",gear && overlay && overlay.IsRunning())
    if player.GetItemCount(gear) == 0
        player.AddItem(gear,1,true)
    endif
    player.UnequipItem(gear,false,true)
    Utility.Wait(0.5)
    Check(label,"overlay_starts_unworn",!player.IsEquipped(gear) && player.GetItemCount(gear)>0)
    Form attachment = Game.GetFormFromFile(0x804,"Robert S Body Replacer.esm")
    if player.GetItemCount(attachment) == 0
        player.AddItem(attachment,1,true)
    endif
    player.UnequipItem(attachment,false,true)
    Utility.Wait(0.5)
    Check(label,"attachments_start_unworn",attachment && !player.IsEquipped(attachment) && player.GetItemCount(attachment)>0)
    int h = OSF.StartScene(cast,"osfautonomous.solo.standing_touch")
    WaitPlaying(player)
    Utility.Wait(1.0)
    Check(label,"overlay_scene_playing",h > 0 && OSF.IsPlaying(player))
    Check(label,"overlay_registered_gear_equipped",player.IsEquipped(gear))
    Check(label,"attachments_registered_gear_equipped",player.IsEquipped(attachment))
    OSF.StopScene(h)
    Utility.Wait(1.0)
    Check(label,"overlay_scene_cleanup",!OSF.IsPlaying(player))
    h = User:x2357aissactions.AISSStartSceneById(cast,"x2357.animo.club.type01",None,"","",player,peer,false)
    WaitPlaying(player)
    Check(label,"aiss5_dance",h>0 && OSF.IsPlaying(player))
    Check(label,"aiss5_dance_node",OSF.GetNode(h)=="x2357.animo.club.type01")
    OSF.StopScene(h)
    Utility.Wait(1.0)
    Actor[] pair = new Actor[2]
    pair[0] = peer
    pair[1] = player
    h = User:x2357aissactions.AISSStartSceneById(pair,"x2357.social.walkup_brief_hug",None,"","",player,peer,false)
    WaitPlaying(player)
    WaitPlaying(peer)
    Check(label,"aiss5_pair",h>0 && OSF.IsPlaying(player) && OSF.IsPlaying(peer))
    OSF.StopScene(h)
    Utility.Wait(1.0)
    Check(label,"aiss5_cleanup",!OSF.IsPlaying(player) && !OSF.IsPlaying(peer))
    OSFCompanionsManager manager = Game.GetFormFromFile(0x800,"OSFCompanions.esm") as OSFCompanionsManager
    peer.SetPosition(player.GetPositionX()+0.7,player.GetPositionY(),player.GetPositionZ())
    Debug.TraceUser(label,"COORDS "+player.GetSpacePosition()+" / "+peer.GetSpacePosition())
    Debug.TraceUser(label,"ELIGIBILITY "+manager.Eligibility(peer))
    Check(label,"companions_request",OSFCompanions.HugSarah())
    int ticks = 0
    while !OSF.IsPlaying(player) && ticks < 35
        Utility.Wait(0.1)
        ticks += 1
    endwhile
    Check(label,"companions_playing",OSF.IsPlaying(player) && OSF.IsPlaying(peer))
    Check(label,"companions_stop",OSFCompanions.Stop())
    Utility.Wait(1.0)
    Check(label,"companions_cleanup",!OSF.IsPlaying(player) && !OSF.IsPlaying(peer))
    Debug.TraceUser(label,"DONE")
    Debug.CloseUserLog(label)
EndFunction
