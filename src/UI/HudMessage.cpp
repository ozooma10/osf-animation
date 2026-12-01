#include "UI/HudMessage.h"

#include <string>

namespace OSF::UI::HudMessage
{
	namespace
	{
		// a_isWarning selects the HUD warning styling.
		bool Fire(std::string_view a_text, bool a_isWarning, bool a_canThrottle = true)
		{
			auto* source = RE::ShowHUDMessageEvent::GetEventSource();
			if (!source) {
				if (a_canThrottle) REX::DEBUG("[UI] no ShowHUDMessageEvent source yet — dropped '{}'", a_text);
				return false;
			}
			// Use the same native event as Papyrus Debug.Notification.
			const std::string       text{ a_text };
			RE::ShowHUDMessageEvent  ev{};
			ev.text = RE::BSFixedString(text.c_str());
			ev.sound = RE::BSFixedString();
			ev.canThrottle = a_canThrottle;
			ev.isWarning = a_isWarning;
			source->Notify(ev);
			return true;
		}
	}

	void Show(std::string_view a_text)
	{
		Fire(a_text, false);
	}

	void Warning(std::string_view a_text)
	{
		Fire(a_text, true);
	}

	bool TryUnthrottledWarning(std::string_view a_text)
	{
		return Fire(a_text, true, false);
	}

	void Error(std::string_view a_text)
	{
		Fire("OSF error: " + std::string{ a_text }, true);
	}
}
