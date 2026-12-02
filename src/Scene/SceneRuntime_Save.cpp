#include "Scene/SceneRuntime.h"
#include "Profiling/Profile.h"
#include "UI/FadeService.h"

namespace OSF::Scene
{
	void SceneRuntime::OnSaveBegin() { SetEquipmentSaveWindow(true); }
	void SceneRuntime::OnSaveEnd() { SetEquipmentSaveWindow(false); }
	void SceneRuntime::SetEquipmentSaveWindow(bool saving)
	{
		OSF_PROFILE_SCOPE("Save.EquipWindow");
		// Pending preparation is suspended, not cancelled. Inside the window the frame drain neither
		// starts nor ticks an attempt and covers do not expire; the suspended time is handed back
		// to every deadline when the window closes, so a save cannot end a scene mid-transition.
		const auto now = _preparationClock.Now();
		if (saving) {
			if (!_preparationSaving.exchange(true)) _preparationSaveBegan = now;
		} else if (_preparationSaving.exchange(false)) {
			const auto suspended = now - _preparationSaveBegan;
			std::vector<std::shared_ptr<PreparedTransition>> covers;
			{
				std::lock_guard l{ _lock };
				for (auto& slot : _slots) {
					if (slot.cover) covers.push_back(slot.cover);
					if (slot.preparation && slot.preparation->covered && slot.preparation != slot.cover) covers.push_back(slot.preparation);
				}
			}
			for (const auto& p : covers) {
				p->coverState.Extend(suspended);
				UI::FadeService::GetSingleton().ExtendTransition(p->coverToken, suspended);
			}
			_preparers.Extend(suspended);
		}
		// Temporarily suspend scene demands without consuming their claims.
		ActorState::Report(ActorState::Get().SetSaveWindow(saving), saving ? "suspend for save" : "resume after save");
	}
}
