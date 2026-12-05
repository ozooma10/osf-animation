#include "Scene/SceneRuntime.h"
#include "Profiling/Profile.h"

namespace OSF::Scene
{
	void SceneRuntime::OnSaveBegin() { SetEquipmentSaveWindow(true); }
	void SceneRuntime::OnSaveEnd() { SetEquipmentSaveWindow(false); }
	void SceneRuntime::SetEquipmentSaveWindow(bool saving)
	{
		OSF_PROFILE_SCOPE("Save.EquipWindow");
		// Pending preparation is suspended, not cancelled. Inside the window TickPreparation neither
		// admits nor advances an attempt, and active frame time stands still (SaveSafety), so no
		// attempt, cover or held-fade deadline counts the save.
		_preparationSaving = saving;
		// Temporarily suspend scene demands without consuming their claims.
		ActorState::Report(ActorState::Get().SetSaveWindow(saving), saving ? "suspend for save" : "resume after save");
	}
}
