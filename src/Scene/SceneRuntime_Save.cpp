#include "Scene/SceneRuntime.h"
#include "Profiling/Profile.h"

namespace OSF::Scene
{
	void SceneRuntime::OnSaveBegin() { SetEquipmentSaveWindow(true); }
	void SceneRuntime::OnSaveEnd() { SetEquipmentSaveWindow(false); }
	void SceneRuntime::SetEquipmentSaveWindow(bool saving)
	{
		OSF_PROFILE_SCOPE("Save.EquipWindow");
		_preparationSaving = saving;
		if (saving) {
			std::lock_guard l{ _lock };
			for (auto& slot : _slots)
				if (slot.preparation)
					slot.preparation->cancelled = true;
		}
		// Temporarily suspend scene demands without consuming their claims.
		ActorState::Report(ActorState::Get().SetSaveWindow(saving), saving ? "suspend for save" : "resume after save");
	}
}
