Scriptname LegacyGearCheck Hidden
; Run on a disposable save with the Data fixture, OSF Settings, Autonomous 1.2,
; Cumstellation 2 (vanilla body option) and OSF Attachments 1.0 with Robert S Body Replacer.
Function Check(string label, string name, bool result) Global
    Debug.TraceUser(label, "CHECK " + name + " " + result)
EndFunction

bool Function WaitPlaying(Actor subject, bool expected) Global
    int tries = 0
    while OSF.IsPlaying(subject) != expected && tries < 60
        Utility.Wait(0.1)
        tries += 1
    endwhile
    return OSF.IsPlaying(subject) == expected
EndFunction

Function Run(string label) Global
    Debug.OpenUserLog(label)
    Actor player = Game.GetPlayer()
    Actor[] cast = new Actor[1]
    cast[0] = player
    Form overlay = Game.GetFormFromFile(0x880, "x2357liquidoverlay.esm")
    Form attachment = Game.GetFormFromFile(0x804, "Robert S Body Replacer.esm")
    Form coat = Game.GetFormFromFile(0x28A5, "Starfield.esm")
    string legacy = "osfautonomous.solo.standing_touch"
    Check(label,"fixture",OSF.IsReady() && overlay && attachment && coat)
    if player.GetItemCount(coat) > 0
        player.RemoveItem(coat, player.GetItemCount(coat), true)
    endif
    if player.GetItemCount(overlay) == 0
        player.AddItem(overlay, 1, true)
    endif
    if player.GetItemCount(attachment) == 0
        player.AddItem(attachment, 1, true)
    endif
    int overlays = player.GetItemCount(overlay)
    int attachments = player.GetItemCount(attachment)
    player.UnequipItem(overlay, false, true)
    player.UnequipItem(attachment, false, true)
    Utility.Wait(0.5)
    Check(label,"initially_unworn",!player.IsEquipped(overlay) && !player.IsEquipped(attachment))
    int h = OSF.StartScene(cast, legacy)
    Check(label,"carried_items_equipped",h > 0 && WaitPlaying(player,true) && player.IsEquipped(overlay) && player.IsEquipped(attachment))
    Check(label,"stop_carried_scene",OSF.StopScene(h) && WaitPlaying(player,false))
    Utility.Wait(0.5)
    Check(label,"carried_items_restored",!player.IsEquipped(overlay) && !player.IsEquipped(attachment) && player.GetItemCount(overlay) == overlays && player.GetItemCount(attachment) == attachments)

    player.EquipItem(overlay, false, true)
    player.EquipItem(attachment, false, true)
    Utility.Wait(0.5)
    Check(label,"initially_worn",player.IsEquipped(overlay) && player.IsEquipped(attachment))
    h = OSF.StartScene(cast, legacy)
    Check(label,"worn_items_kept",h > 0 && WaitPlaying(player,true) && player.IsEquipped(overlay) && player.IsEquipped(attachment))
    Check(label,"worn_handoff_accepted",OSF.ReplaceScene(h, "legacygear.neutral"))
    int tries = 0
    while OSF.GetNode(h) != "legacygear.neutral" && tries < 60
        Utility.Wait(0.1)
        tries += 1
    endwhile
    Check(label,"worn_handoff_preserves_gear",OSF.GetNode(h) == "legacygear.neutral" && player.IsEquipped(overlay) && player.IsEquipped(attachment))
    Check(label,"stop_worn_scene",OSF.StopScene(h) && WaitPlaying(player,false))
    Utility.Wait(0.5)
    Check(label,"worn_items_restored",player.IsEquipped(overlay) && player.IsEquipped(attachment))
    player.UnequipItem(overlay, false, true)
    player.UnequipItem(attachment, false, true)
    Utility.Wait(0.5)

    h = OSF.StartScene(cast, legacy)
    Check(label,"cancel_pending",h > 0 && OSF.StopScene(h))
    Utility.Wait(1.0)
    Check(label,"cancel_restored",!OSF.IsPlaying(player) && !player.IsEquipped(overlay) && !player.IsEquipped(attachment))
    h = OSF.StartScene(cast, "legacygear.authored")
    Check(label,"authored_slot_wins",h > 0 && WaitPlaying(player,true) && player.IsEquipped(coat) && !player.IsEquipped(overlay))
    Check(label,"stop_authored_scene",OSF.StopScene(h) && WaitPlaying(player,false))
    h = OSF.StartScene(cast, legacy)
    Check(label,"handoff_start",h > 0 && WaitPlaying(player,true) && player.IsEquipped(overlay))
    Check(label,"handoff_accepted",OSF.ReplaceScene(h, "legacygear.neutral"))
    int ticks = 0
    while OSF.GetNode(h) != "legacygear.neutral" && ticks < 60
        Utility.Wait(0.1)
        ticks += 1
    endwhile
    Check(label,"handoff_releases_gear",OSF.GetNode(h) == "legacygear.neutral" && OSF.IsPlaying(player) && !player.IsEquipped(overlay) && !player.IsEquipped(attachment))
    Check(label,"stop_handoff",OSF.StopScene(h) && WaitPlaying(player,false))
    h = OSF.StartScene(cast, "legacygear.neutral")
    Check(label,"schema2_neutral",h > 0 && WaitPlaying(player,true) && !player.IsEquipped(overlay) && !player.IsEquipped(attachment))
    Check(label,"stop_neutral_scene",OSF.StopScene(h) && WaitPlaying(player,false))

    Check(label,"disable_legacy_gear",OSFSettings.SetBool("osf.animation.engine","gear.autoEquip",false))
    Utility.Wait(0.5)
    h = OSF.StartScene(cast, legacy)
    Check(label,"disabled_gear_skipped",h > 0 && WaitPlaying(player,true) && !player.IsEquipped(overlay) && !player.IsEquipped(attachment))
    Check(label,"stop_disabled_scene",OSF.StopScene(h) && WaitPlaying(player,false))
    Check(label,"restore_setting",OSFSettings.SetBool("osf.animation.engine","gear.autoEquip",true))
    Debug.TraceUser(label,"DONE")
    Debug.CloseUserLog(label)
EndFunction
