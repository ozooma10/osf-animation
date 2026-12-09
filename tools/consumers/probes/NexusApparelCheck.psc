Scriptname NexusApparelCheck Hidden
Function Check(string label, string name, bool observed) Global
    Debug.TraceUser(label, "CHECK " + name + " " + observed)
EndFunction
bool Function CheckPolicy(Actor player, Form coat, string sceneId, int mode, bool expectWorn) Global
    Actor[] cast = new Actor[1]
    cast[0] = player
    OSFTypes:SceneOptions opts = new OSFTypes:SceneOptions
    opts.StripMode = mode
    int h = OSF.StartScene(cast,sceneId,opts)
    if h <= 0
        return false
    endif
    int i = 0
    while !OSF.IsPlaying(player) && i < 80
        Utility.Wait(0.1)
        i += 1
    endwhile
    bool observed = OSF.IsPlaying(player) && player.IsEquipped(coat) == expectWorn
    bool stopped = OSF.StopScene(h)
    i = 0
    while (OSF.IsPlaying(player) || !player.IsEquipped(coat)) && i < 80
        Utility.Wait(0.1)
        i += 1
    endwhile
    return observed && stopped && !OSF.IsPlaying(player) && player.IsEquipped(coat)
EndFunction
Function Run(string label) Global
    Debug.OpenUserLog(label)
    Actor player = Game.GetPlayer()
    Form coat = Game.GetFormFromFile(0x28A5, "Starfield.esm")
    if player.GetItemCount(coat) == 0
        player.AddItem(coat,1,true)
    endif
    player.EquipItem(coat,false,true)
    int i = 0
    while !player.IsEquipped(coat) && i < 50
        Utility.Wait(0.1)
        i += 1
    endwhile
    Check(label,"fixture_ready",OSF.IsReady() && coat && player.IsEquipped(coat))
    Actor[] cast = new Actor[1]
    cast[0] = player
    int h = OSF.StartScene(cast,"osfautonomous.solo.standing_touch")
    Check(label,"handle",h > 0)
    i = 0
    while !OSF.IsPlaying(player) && i < 90
        Utility.Wait(0.1)
        i += 1
    endwhile
    Utility.Wait(1.5)
    Check(label,"playing",OSF.IsPlaying(player))
    Debug.TraceUser(label,"WORN_DURING " + player.IsEquipped(coat))
    Check(label,"stop",OSF.StopScene(h))
    i = 0
    while (OSF.IsPlaying(player) || !player.IsEquipped(coat)) && i < 80
        Utility.Wait(0.1)
        i += 1
    endwhile
    Check(label,"restored",!OSF.IsPlaying(player) && player.IsEquipped(coat))
    Check(label,"legacy_aiss_remains_clothed",CheckPolicy(player,coat,"x2357.social.hands_on_hips",-1,true))
    Check(label,"autonomous_forced_off",CheckPolicy(player,coat,"osfautonomous.solo.standing_touch",0,true))
    Check(label,"aiss_forced_on",CheckPolicy(player,coat,"x2357.social.hands_on_hips",1,false))
    Check(label,"new_schema_neutral",CheckPolicy(player,coat,"osf.fix.neutral",1,true))
    h = OSF.StartScene(cast,"osfautonomous.solo.standing_touch")
    bool cancelled = h > 0 && OSF.StopScene(h)
    Utility.Wait(1.0)
    Check(label,"cancel_before_playback",cancelled && !OSF.IsPlaying(player) && player.IsEquipped(coat))
    Debug.TraceUser(label,"DONE")
    Debug.CloseUserLog(label)
EndFunction
