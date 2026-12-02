#include "Scene/SceneRuntime.h"
#include "Profiling/Profile.h"

namespace OSF::Scene
{
	void SceneRuntime::OnSaveBegin() { SetEquipmentSaveWindow(true); }
	void SceneRuntime::OnSaveEnd() { SetEquipmentSaveWindow(false); }
	void SceneRuntime::SetEquipmentSaveWindow(bool saving)
	{
		OSF_PROFILE_SCOPE("Save.EquipWindow");
		// Pending preparation is suspended, not cancelled. Inside the window the frame drain neither
		// starts nor ticks an attempt, and the preparation clock stands still, so no attempt or cover
		// deadline counts the save. The fade caps stop with it (SaveSafety), so a save cannot end a
		// scene mid-transition.
		if (_preparationSaving.exchange(saving) != saving)
			_preparationClock.SetPaused(saving);
		// Temporarily suspend scene demands without consuming their claims.
		ActorState::Report(ActorState::Get().SetSaveWindow(saving), saving ? "suspend for save" : "resume after save");
	}
}
