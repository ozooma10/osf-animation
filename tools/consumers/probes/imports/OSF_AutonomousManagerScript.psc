; Compile-only declarations for the installed OSF Autonomous NPC Interactions
; manager quest script. Never deploy this stub or its PEX: the real mod's
; compiled script is staged at runtime and its signatures are what the probes
; actually exercise. Eligibility is a diagnostic helper some probe builds call;
; if the installed version lacks it the probe's trace line degrades gracefully.
Scriptname OSF_AutonomousManagerScript extends Quest
Function TryStartScene(Actor akActorA, Actor akActorB)
EndFunction
Function TryStartSoloScene(Actor[] eligible)
EndFunction
Function EmergencyStopAll()
EndFunction
Function AuditActiveScenes()
EndFunction
bool Function IsBoundInstance()
    return false
EndFunction
string Function Eligibility(Actor akActor)
    return ""
EndFunction
