ScriptName OSFKissProbe Hidden

; Sarah/Barrett will otherwise put their unique spacesuit back on in this cell.
; Set both costume policies in this unsaved fixture. The vanilla actor values are
; the same conditions used by the game's helmet/suit rendering rules.
Function ShowBaseBody(Actor subject, Outfit emptyOutfit) Global
    subject.SetOutfit(emptyOutfit)
    subject.RemoveAllItems(None, false, false)
    subject.UnequipAll()
    subject.SetValue(Game.GetFormFromFile(0xA73F8, "Starfield.esm") as ActorValue, 0.0)
    subject.SetValue(Game.GetFormFromFile(0xB120E, "Starfield.esm") as ActorValue, 1.0)
    subject.SetValue(Game.GetFormFromFile(0xB120B, "Starfield.esm") as ActorValue, 1.0)
    subject.SetValue(Game.GetFormFromFile(0xB120D, "Starfield.esm") as ActorValue, 1.0)
EndFunction

; Known adult Starfield.esm refs from the private baseline. The player observes
; from the side in first person, clear of both actors and their head models.
bool Function StageCast(string token, bool sff, bool haters, bool scaled, bool refreshAppearance = true) Global
    string logName = "OSFKissProbe"
    Debug.OpenUserLog(logName)
    Actor partnerA = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    Actor partnerB = Game.GetFormFromFile(0x5788, "Starfield.esm") as Actor
    Actor observer = Game.GetPlayer()
    if !OSF.IsReady() || partnerA == None || partnerB == None || partnerA.IsChild() || partnerB.IsChild()
        Debug.TraceUser(logName, "REFUSED|" + token + "|actors-or-engine")
        return false
    endif
    if Game.IsPluginInstalled("SFF_Body_Replacer.esm") != sff || Game.IsPluginInstalled("Haters Body.esm") != haters
        Debug.TraceUser(logName, "REFUSED|" + token + "|wrong-body-plugins")
        return false
    endif
    if partnerA.GetLeveledActorBase().GetSex() != 1 || partnerB.GetLeveledActorBase().GetSex() != 0
        Debug.TraceUser(logName, "REFUSED|" + token + "|unexpected-sex")
        return false
    endif
    if OSF.IsPlaying(partnerA) || OSF.IsPlaying(partnerB)
        Debug.TraceUser(logName, "REFUSED|" + token + "|occupied")
        return false
    endif
    Game.ForceFirstPerson()
    partnerA.Enable()
    partnerB.Enable()
    partnerA.MoveTo(observer, 1.55, 0.0, 0.0, false)
    partnerB.MoveTo(partnerA)
    partnerA.SetAngle(0.0, 0.0, 0.0)
    partnerB.SetAngle(0.0, 0.0, 0.0)
    observer.SetAngle(5.0, 0.0, 90.0)
    partnerA.SetRestrained(true)
    partnerB.SetRestrained(true)
    if scaled
        partnerA.SetScale(0.95)
        partnerB.SetScale(1.05)
        Utility.Wait(0.5)
        if Math.Abs(partnerA.GetScale() - 0.95) > 0.011 || Math.Abs(partnerB.GetScale() - 1.05) > 0.011
            Debug.TraceUser(logName, "REFUSED|" + token + "|scale|" + partnerA.GetScale() + "|" + partnerB.GetScale())
            return false
        endif
    endif
    ; Expose each profile's winning base bodies for the visual comparison, including
    ; Haters' neutral naked_m replacement. This applies only to this disposable save.
    Outfit emptyOutfit = Game.GetFormFromFile(0x3B38F2, "Starfield.esm") as Outfit
    if emptyOutfit == None
        Debug.TraceUser(logName, "REFUSED|" + token + "|missing-empty-outfit")
        return false
    endif
    if refreshAppearance
        ShowBaseBody(partnerA, emptyOutfit)
        ShowBaseBody(partnerB, emptyOutfit)
    endif
    int waits = 0
    while (!partnerA.Is3DLoaded() || !partnerB.Is3DLoaded()) && waits < 100
        Utility.Wait(0.1)
        waits += 1
    endwhile
    if !partnerA.Is3DLoaded() || !partnerB.Is3DLoaded()
        Debug.TraceUser(logName, "REFUSED|" + token + "|no-3d")
        return false
    endif
    Debug.TraceUser(logName, "CAST|" + token + "|" + partnerA.GetFormID() + "|" + partnerB.GetFormID() + "|" + partnerA.GetScale() + "|" + partnerB.GetScale() + "|" + sff)
    return true
EndFunction

Function Begin(string token, string node, bool replacers, bool scaled) Global
    if !StageCast(token, replacers, replacers, scaled)
        return
    endif
    Actor partnerA = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    Actor partnerB = Game.GetFormFromFile(0x5788, "Starfield.esm") as Actor
    Actor[] actors = new Actor[2]
    actors[0] = partnerA
    actors[1] = partnerB
    string logName = "OSFKissProbe"
    int waits
    OSFTypes:SceneOptions opts = new OSFTypes:SceneOptions
    opts.Camera = "none"
    opts.PlayerInputLockMode = OSF.OFF()
    int handle = OSF.StartScene(actors, node, opts)
    waits = 0
    while handle > 0 && (!OSF.IsPlaying(partnerA) || !OSF.IsPlaying(partnerB)) && waits < 150
        Utility.Wait(0.1)
        waits += 1
    endwhile
    if handle <= 0 || !OSF.IsPlaying(partnerA) || !OSF.IsPlaying(partnerB) || OSF.GetNode(handle) != node
        Debug.TraceUser(logName, "REFUSED|" + token + "|start|" + handle)
        return
    endif
    Debug.TraceUser(logName, "ACTIVE|" + token + "|" + node + "|" + handle)
EndFunction

Function EndCase(string token) Global
    Actor partnerA = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    Actor partnerB = Game.GetFormFromFile(0x5788, "Starfield.esm") as Actor
    if OSF.IsPlaying(partnerB)
        OSF.StopSceneForActor(partnerB)
    endif
    int waits = 0
    while (OSF.IsPlaying(partnerA) || OSF.IsPlaying(partnerB)) && waits < 150
        Utility.Wait(0.1)
        waits += 1
    endwhile
    partnerA.SetRestrained(false)
    partnerB.SetRestrained(false)
    if OSF.IsPlaying(partnerA) || OSF.IsPlaying(partnerB)
        Debug.TraceUser("OSFKissProbe", "REFUSED|" + token + "|release")
    else
        Debug.TraceUser("OSFKissProbe", "RELEASED|" + token)
    endif
EndFunction

Function FrameWide(string token) Global
    Actor partnerA = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    Actor observer = Game.GetPlayer()
    if !OSF.IsPlaying(partnerA)
        return
    endif
    observer.MoveTo(partnerA, -3.8, 0.0, 0.0, false)
    ; The player's asynchronous move can briefly restore the previous camera
    ; heading. Set the side view after the loading transition has completed.
    Utility.Wait(1.5)
    observer.SetAngle(11.0, 0.0, 90.0)
    Utility.Wait(0.25)
    observer.SetAngle(11.0, 0.0, 90.0)
    Debug.TraceUser("OSFKissProbe", "WIDE|" + token + "|" + observer.GetAngleZ())
EndFunction

Function FrameIdle(string token, bool close) Global
    Actor partnerA = Game.GetFormFromFile(0x5986, "Starfield.esm") as Actor
    Actor partnerB = Game.GetFormFromFile(0x5788, "Starfield.esm") as Actor
    Actor observer = Game.GetPlayer()
    if OSF.IsPlaying(partnerA) || OSF.IsPlaying(partnerB)
        Debug.TraceUser("OSFKissProbe", "REFUSED|" + token + "|idle-still-playing")
        return
    endif
    partnerA.SetRestrained(true)
    partnerB.SetRestrained(true)
    ; Keep the observer in the same cell and orientation used for Kiss 3. Separate
    ; the idle participants, whose pre-playback fixture coordinates are coincident.
    float distance = 1.55
    if close
        distance = 0.90
    endif
    partnerA.MoveTo(observer, distance, 0.0, 0.0, false)
    partnerB.MoveTo(observer, 1.55, 0.85, 0.0, false)
    partnerA.SetAngle(0.0, 0.0, 0.0)
    partnerB.SetAngle(0.0, 0.0, 180.0)
    observer.SetAngle(5.0, 0.0, 90.0)
    Debug.TraceUser("OSFKissProbe", "IDLE|" + token + "|" + partnerA.GetFormID() + "|" + partnerB.GetFormID() + "|" + close)
EndFunction
