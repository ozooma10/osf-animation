ScriptName OSFProfileSession Hidden

Function Run(string tag, int count, string sceneId, string firstPersonState) Global
    Debug.OpenUserLog("OSFProfileSession")
    Actor player = Game.GetPlayer()
    Weapon previous = None
    Form cutter = None
    int addedCutter = 0
    bool wasDrawn = player.IsWeaponDrawn()
    Actor[] actors = new Actor[1]
    if count == 2
        actors = new Actor[2]
    elseif count == 8
        actors = new Actor[8]
    endif
    actors[0] = player
    int i = 1
    while i < count
        actors[i] = player.PlaceActorAtMe(player.GetBaseObject() as ActorBase)
        if actors[i]
            actors[i].SetPosition(player.GetPositionX() + (i % 4) * 0.8, player.GetPositionY() + (i / 4) * 0.8, player.GetPositionZ())
        endif
        i += 1
    endwhile
    if sceneId == "profile.contact" && actors[1]
        Form suit = Game.GetFormFromFile(0x4E78, "Starfield.esm")
        actors[1].AddItem(suit, 1, true)
        actors[1].EquipItem(suit, false, true)
    endif
    if sceneId == "profile.first"
        previous = player.GetEquippedWeapon()
        if firstPersonState == "Readied"
            cutter = Game.GetFormFromFile(0x16758, "Starfield.esm")
            if player.GetItemCount(cutter) == 0
                player.AddItem(cutter, 1, true)
                addedCutter = 1
            endif
            player.EquipItem(cutter, false, true)
            player.DrawWeapon()
        else
            player.SheatheWeapon()
        endif
    endif
    if sceneId == "profile.camera"
        Game.ForceFirstPerson()
    elseif sceneId != "profile.first"
        Game.ForceThirdPerson()
    endif
    Utility.Wait(3.0)
    if sceneId == "profile.first"
        Game.ForceFirstPerson()
    endif
    OSFTypes:SceneOptions opts = new OSFTypes:SceneOptions
    if sceneId == "profile.scene"
        opts.Anchor = player
    endif
    int token = OSF.RegisterSceneCallbackStatic("OSFProfileSession", "OnEvent")
    int handle = OSF.StartScene(actors, sceneId, opts)
    int wait = 0
    while handle != 0 && !OSF.IsPlaying(player) && wait < 100
        Utility.Wait(0.2)
        wait += 1
    endwhile
    int playing = 0
    i = 0
    while i < count
        if actors[i] && OSF.IsPlaying(actors[i])
            playing += 1
        endif
        i += 1
    endwhile
    Debug.TraceUser("OSFProfileSession", "READY|" + tag + "|" + handle + "|" + playing)
    if sceneId == "profile.scene" && handle != 0
        Utility.Wait(1.5)
        Debug.TraceUser("OSFProfileSession", "NAVIGATE|" + tag + "|" + OSF.NavigateScene(handle, "next"))
    endif
    wait = 0
    while handle != 0 && OSF.IsPlaying(player) && wait < 180
        Utility.Wait(0.5)
        wait += 1
    endwhile
    if handle != 0 && OSF.IsPlaying(player)
        OSF.StopScene(handle)
    endif
    OSF.UnregisterSceneCallback(token)
    if sceneId == "profile.first"
        if cutter && player.IsEquipped(cutter)
            player.UnequipItem(cutter, false, true)
        endif
        if addedCutter
            player.RemoveItem(cutter, addedCutter, true)
        endif
        if previous
            player.EquipItem(previous, false, true)
        endif
        if wasDrawn
            player.DrawWeapon()
        else
            player.SheatheWeapon()
        endif
    endif
    Utility.Wait(3.0)
    i = 1
    while i < count
        if actors[i]
            actors[i].Disable()
            actors[i].Delete()
        endif
        i += 1
    endwhile
    Debug.TraceUser("OSFProfileSession", "DONE|" + tag)
EndFunction

Function Probe(string tag, int handle) Global
    Actor player = Game.GetPlayer()
    Debug.TraceUser("OSFProfileSession", "PROBE|" + tag + "|" + OSF.GetSceneStage(handle) + "|" + OSF.IsPlaying(player) + "|" + player.IsWeaponDrawn())
EndFunction

Function OnEvent(OSFTypes:SceneEvent data) Global
    ; Exercise the production relay without per-cue logging.
EndFunction

Function ReloadAndMatch(string tag) Global
    Debug.OpenUserLog("OSFProfileSession")
    Actor[] actors = new Actor[1]
    actors[0] = Game.GetPlayer()
    string[] tags = new string[1]
    tags[0] = tag
    string[] empty = new string[0]
    string before = OSF.FindSceneByQuery(actors, tags, empty, empty, empty)
    Debug.TraceUser("OSFProfileSession", "BEFORE|" + tag + "|" + before)
    int nodes = OSF.ReloadPacks()
    Debug.TraceUser("OSFProfileSession", "RELOAD|" + tag + "|" + nodes)
    If nodes <= 0
        Return
    EndIf
    string result = OSF.FindSceneByQuery(actors, tags, empty, empty, empty)
    Debug.TraceUser("OSFProfileSession", "MATCH|" + tag + "|" + result)
EndFunction
