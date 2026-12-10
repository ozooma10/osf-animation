Scriptname PackAnimationCheck Hidden
Function Check(string label,string name,bool value) Global
    Debug.TraceUser(label,"CHECK "+name+" "+value)
EndFunction
bool Function Play(string id) Global
    Actor p=Game.GetPlayer()
    Actor[] cast=new Actor[1]
    cast[0]=p
    int h=OSF.StartScene(cast,id)
    Utility.Wait(0.5)
    bool active=h>0 && OSF.IsPlaying(p) && OSF.GetNode(h)==id
    bool stop=OSF.StopScene(h)
    Utility.Wait(1.0)
    return active && stop && !OSF.IsPlaying(p)
EndFunction
Function Run(string label) Global
    Debug.OpenUserLog(label)
    Check(label,"runtime_ready",OSF.IsReady())
    Check(label,"vanilla_cower",Play("vanilla/common/cower"))
    Check(label,"immersion_wave",Play("immersion/emote/wave"))
    Debug.TraceUser(label,"DONE")
    Debug.CloseUserLog(label)
EndFunction
