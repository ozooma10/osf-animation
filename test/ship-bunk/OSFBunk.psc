ScriptName OSFBunk Hidden

; Disposable console test on the production OSF Animation API.
; Stand beside a bunk in third person, then run cgf "OSFBunk.Start".
ObjectReference Function NearestBed(Actor player) Global
    Form bedKeyword = Game.GetFormFromFile(0x001FA760, "Starfield.esm") ; AnimFurnBed
    ObjectReference[] beds = player.FindAllReferencesWithKeyword(bedKeyword, 4.0)
    ObjectReference nearest
    float distance = 4.0
    int i = 0
    while beds && i < beds.Length
        ObjectReference bed = beds[i]
        if bed && bed.GetParentCell() == player.GetParentCell() && !bed.IsDisabled() && !bed.IsDeleted()
            float d = player.GetDistance(bed)
            if d < distance
                nearest = bed
                distance = d
            endif
        endif
        i += 1
    endwhile
    return nearest
EndFunction

Function Start() Global
    Actor player = Game.GetPlayer()
    SpaceshipReference ship = player.GetCurrentShipRef()
    if !ship || ship.IsLanded()
        Debug.Notification("Bunk test - board a ship in space first.")
        return
    endif
    if !OSF.IsReady() || OSF.IsPlaying(player)
        Debug.Notification("Bunk test - wait for OSF and end any active scene.")
        return
    endif
    ObjectReference bed = NearestBed(player)
    if !bed || bed.IsFurnitureInUse()
        Debug.Notification("Bunk test - stand beside an empty bed.")
        return
    endif
    Actor[] cast = new Actor[1]
    cast[0] = player
    OSFTypes:SceneOptions options = new OSFTypes:SceneOptions
    options.Anchor = bed
    options.FollowActorMode = 0
    options.PlayerInputLockMode = 1
    options.SceneControlsMode = 1
    options.FadeMode = 0
    options.Camera = "scene_orbit"
    int handle = OSF.StartScene(cast, "solo", options)
    if handle == 0
        Debug.Notification("Bunk test - OSF rejected the scene.")
        return
    endif
    Utility.Wait(1.0)
    if OSF.GetNode(handle) != "solo"
        Debug.Notification("Bunk test - scene did not stay active.")
        return
    endif
    Debug.Notification("Bunk test - turn, zoom, toggle free camera, then end the scene.")
    Utility.Wait(89.0)
    if OSF.GetNode(handle) == "solo"
        OSF.StopScene(handle)
    endif
EndFunction
