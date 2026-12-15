#include "Util/MonotonicClock.h"
#include "Util/NativeMainThreadQueue.h"
#include "Util/OptionalRelocation.h"
#include "Profiling/Profile.h"
#include "Input/InputRouting.h"
#include "Input/InputService.h"
#include "Input/SceneKeymap.h"
#include "Player/PlayerInputLockService.h"
#include "API/EngineSettings.h"
#include "API/OSFEngineAPI.h"

#include "SFSE/InputMap.h"
#include "REL/FHookStore.h"
#include "REL/THook.h"

#include "RE/B/BSInputEventReceiver.h"
#include "RE/B/BSInputEventUser.h"
#include "RE/C/Console.h"
#include "RE/M/Main.h"
#include "RE/U/UI.h"

#include <algorithm>
#include <cmath>

namespace OSF::Input
{
	static_assert(kRouteSuppressRawMouse == API::SuppressRawMouse);
	static_assert(kRouteConsumeThumbsticks == API::ConsumeThumbsticks);
	static_assert(kRouteConsumeGamepadAfterDispatch == API::ConsumeGamepadAfterDispatch);
	static_assert(kRouteAllowNativeFreeCamera == API::AllowNativeFreeCamera);
	static_assert(kRouteSuppressOrbitDpad == API::SuppressOrbitDpad);
	static_assert(kRouteSuppressOrbitShoulders == API::SuppressOrbitShoulders);
	static_assert(kRouteSuppressOrbitTriggers == API::SuppressOrbitTriggers);
	static_assert(kRouteSuppressOrbitThumbsticks == API::SuppressOrbitThumbsticks);
	static_assert(kRouteSuppressSceneMenu == API::SuppressSceneMenu);

	namespace
	{
		// `this` for PerformInputProcessing is the BSInputEventReceiver subobject (UI + 0x10), not the UI base.
		using PerformInputProcessing_t = void(RE::BSInputEventReceiver*, const RE::InputEvent*);

		// UI's BSInputEventReceiver subobject vtable. Pinned by ID: CommonLibSF regenerates RE::UI::VTABLE in
		// an arbitrary order, so no array index is stable.
		constexpr REL::ID kReceiverVtbl{ 475439 };

		// MouseMoveEvent: int32 x,y deltas follow the IDEvent base (0x38).
		constexpr std::ptrdiff_t kMouseMoveDeltaOffset = 0x38;
		// ThumbstickEvent (not modeled by CommonLibSF): idCode 0x0B/0x0C = left/right; float x/y at +0x38/+0x3C.
		constexpr std::ptrdiff_t kThumbstickIdOffset = 0x30;
		constexpr std::ptrdiff_t kThumbstickXOffset = 0x38;
		constexpr std::ptrdiff_t kThumbstickYOffset = 0x3C;
		constexpr std::int32_t   kDpadLeftId = 0x0004;
		constexpr std::int32_t   kDpadRightId = 0x0008;
		constexpr std::int32_t   kLeftThumbstickId = 0x0B;
		constexpr std::int32_t   kRightThumbstickId = 0x0C;
		constexpr std::int32_t   kLeftTriggerId = 0x09;
		constexpr std::int32_t   kRightTriggerId = 0x0A;
		constexpr std::int32_t   kLeftThumbId = 0x0040;
		constexpr std::int32_t   kLeftShoulderId = 0x0100;
		constexpr std::int32_t   kRightShoulderId = 0x0200;
		// Wheel = kMouse ButtonEvents: 0x800 up / 0x900 down, value = signed WHEEL_DELTA (±120), then a 0-value release.
		constexpr std::int32_t  kMouseRightButtonId = 1;
		constexpr std::int32_t  kMouseWheelUpId = 0x800;
		constexpr std::int32_t  kMouseWheelDownId = 0x900;
		constexpr float         kWheelNotch = 120.0f;
		constexpr std::uint64_t kDoubleClickWindowNs = 300'000'000ULL;
		constexpr float         kDoubleClickMaxTravel = 12.0f;
		// Mouse button idCode = button index (0 = left, 1 = right, 2 = middle, 3/4 = X1/X2).
		constexpr std::array<std::uint32_t, 5> kMouseVirtualKeys{ 1, 2, 4, 5, 6 };

		struct DirectorState
		{
			std::atomic_bool                        active{ false };
			std::mutex                              grantLock;  // guards grant + verbHandler
			Grant                                   grant;
			std::function<void(Verb, const Grant&)> verbHandler;
		};

		struct OrbitCaptureState
		{
			// The engine won't route input to a self-driven FreeFly state while the player is a pinned participant.
			std::atomic_bool           captureMouse{ false };
			std::atomic<std::uint64_t> captureGeneration{ 0 };
			std::atomic<std::uint32_t> inputRouting{ 0 };  // consumer-selected API::InputRouting flags
			std::atomic_bool           nativeFreeCamGamepad{ false };

			std::atomic<float> mouseDx{ 0.0f };
			std::atomic<float> mouseDy{ 0.0f };
			std::atomic<float> mouseWheel{ 0.0f };  // notches (+ = up / zoom in)
			std::atomic_bool   mouseRightHeld{ false };
			std::atomic_bool   orbitKeyW{ false };
			std::atomic_bool   orbitKeyS{ false };
			std::atomic_bool   orbitRecenter{ false };  // RMB double-click or 'R' press
			// Thunk-thread-only RMB double-click state (never mutated by SetMouseCapture).
			std::uint64_t      seenCaptureGeneration{ 0 };
			std::uint64_t      lastRmbPressNs{ 0 };
			float              rmbPressTravel{ 0.0f };

			std::atomic<float> padLeftX{ 0.0f };
			std::atomic<float> padLeftY{ 0.0f };
			std::atomic<float> padRightX{ 0.0f };
			std::atomic<float> padRightY{ 0.0f };
			std::atomic<float> padLeftTrigger{ 0.0f };
			std::atomic<float> padRightTrigger{ 0.0f };
			std::atomic_bool   padLeftShoulder{ false };
			std::atomic_bool   padRightShoulder{ false };
			std::atomic_bool   padLeftThumb{ false };
			std::atomic<int>   actorStep{ 0 };  // A/D or D-pad Left/Right presses

			void ResetGamepad() noexcept
			{
				padLeftX.store(0.0f, std::memory_order_relaxed);
				padLeftY.store(0.0f, std::memory_order_relaxed);
				padRightX.store(0.0f, std::memory_order_relaxed);
				padRightY.store(0.0f, std::memory_order_relaxed);
				padLeftTrigger.store(0.0f, std::memory_order_relaxed);
				padRightTrigger.store(0.0f, std::memory_order_relaxed);
				padLeftShoulder.store(false, std::memory_order_relaxed);
				padRightShoulder.store(false, std::memory_order_relaxed);
				padLeftThumb.store(false, std::memory_order_relaxed);
				actorStep.store(0, std::memory_order_relaxed);
			}

			void ResetMouseAndKeys() noexcept
			{
				mouseDx.store(0.0f, std::memory_order_relaxed);
				mouseDy.store(0.0f, std::memory_order_relaxed);
				mouseWheel.store(0.0f, std::memory_order_relaxed);
				mouseRightHeld.store(false, std::memory_order_relaxed);
				orbitKeyW.store(false, std::memory_order_relaxed);
				orbitKeyS.store(false, std::memory_order_relaxed);
				orbitRecenter.store(false, std::memory_order_relaxed);
			}

			[[nodiscard]] GamepadState ReadGamepad() const noexcept
			{
				return {
					.leftX = padLeftX.load(std::memory_order_relaxed),
					.leftY = padLeftY.load(std::memory_order_relaxed),
					.rightX = padRightX.load(std::memory_order_relaxed),
					.rightY = padRightY.load(std::memory_order_relaxed),
					.leftTrigger = padLeftTrigger.load(std::memory_order_relaxed),
					.rightTrigger = padRightTrigger.load(std::memory_order_relaxed),
					.leftShoulder = padLeftShoulder.load(std::memory_order_relaxed),
					.rightShoulder = padRightShoulder.load(std::memory_order_relaxed),
					.leftThumb = padLeftThumb.load(std::memory_order_relaxed),
				};
			}
		};

		using InputHook = REL::THookVFT<PerformInputProcessing_t>;
		std::optional<InputHook>& InputHookSlot()
		{
			(void)REL::FHookStore::GetSingleton();
			static std::optional<InputHook> hook;
			return hook;
		}
		DirectorState                                          g_director;
		OrbitCaptureState                                      g_orbit;
		JumpButtons                                             g_jumpButtons;  // input thread only
		std::atomic_bool                                        g_resetJumpButtons{};

		void CaptureThumbstick(const RE::InputEvent* a_event)
		{
			const auto* bytes = reinterpret_cast<const std::byte*>(a_event);
			const auto  id = *reinterpret_cast<const std::int32_t*>(bytes + kThumbstickIdOffset);
			const float x = *reinterpret_cast<const float*>(bytes + kThumbstickXOffset);
			const float y = *reinterpret_cast<const float*>(bytes + kThumbstickYOffset);
			if (id == kLeftThumbstickId) {
				g_orbit.padLeftX.store(x, std::memory_order_relaxed);
				g_orbit.padLeftY.store(y, std::memory_order_relaxed);
			} else if (id == kRightThumbstickId) {
				g_orbit.padRightX.store(x, std::memory_order_relaxed);
				g_orbit.padRightY.store(y, std::memory_order_relaxed);
			}
		}

		void CaptureGamepadButton(const RE::ButtonEvent* a_event, int& a_frameActorStep,
			const InputRoutingDecision& a_route)
		{
			const float value = std::clamp(a_event->value, 0.0f, 1.0f);
			switch (a_event->idCode) {
			case kLeftTriggerId:
				if (a_route.captureOrbitTriggers) {
					g_orbit.padLeftTrigger.store(value, std::memory_order_relaxed);
				}
				break;
			case kRightTriggerId:
				if (a_route.captureOrbitTriggers) {
					g_orbit.padRightTrigger.store(value, std::memory_order_relaxed);
				}
				break;
			case kLeftShoulderId:
				if (a_route.captureOrbitShoulders) {
					g_orbit.padLeftShoulder.store(value != 0.0f, std::memory_order_relaxed);
				}
				break;
			case kRightShoulderId:
				if (a_route.captureOrbitShoulders) {
					g_orbit.padRightShoulder.store(value != 0.0f, std::memory_order_relaxed);
				}
				break;
			case kLeftThumbId:
				if (a_route.captureOrbitShoulders) {
					g_orbit.padLeftThumb.store(value != 0.0f, std::memory_order_relaxed);
				}
				break;
			case kDpadLeftId:
				if (a_route.captureOrbitDpad && value > 0.0f && a_event->heldDownSecs == 0.0f) {
					--a_frameActorStep;
				}
				break;
			case kDpadRightId:
				if (a_route.captureOrbitDpad && value > 0.0f && a_event->heldDownSecs == 0.0f) {
					++a_frameActorStep;
				}
				break;
			default:
				break;
			}
		}

		// idCode and OSF Settings keys both use native Windows VK codes.
		Verb VerbForKeyboard(std::int32_t a_idCode)
		{
			return g_sceneKeymap.Lookup(static_cast<std::uint32_t>(a_idCode));
		}

		Verb VerbForGamepad(std::int32_t a_idCode)
		{
			const auto key = SFSE::InputMap::GamepadMaskToKeycode(static_cast<std::uint32_t>(a_idCode));
			return key == SFSE::InputMap::kGamepadButtonOffset_RIGHT_THUMB ? Verb::kFreecam : Verb::kNone;
		}

		void PostVerb(Verb a_verb)
		{
			OSF_PROFILE_SCOPE("Input.Dispatch");
			Grant                                   grant;
			std::function<void(Verb, const Grant&)> handler;
			{
				std::scoped_lock l{ g_director.grantLock };
				if (!CanUse(g_director.grant, a_verb) || !g_director.verbHandler) {
					return;
				}
				grant = g_director.grant;
				handler = g_director.verbHandler;
			}
			Util::NativeMainThreadQueue::Post([handler, a_verb, grant]() { handler(a_verb, grant); });
		}

		// Press edge only. Hot path stays light: copy the grant and post; scene work runs on the game thread.
		void MaybeDispatch(const RE::ButtonEvent* a_event)
		{
			if (a_event->value == 0.0f || a_event->heldDownSecs != 0.0f) {
				return;
			}
			Verb verb = Verb::kNone;
			if (a_event->deviceType == RE::InputEvent::DeviceType::kKeyboard) {
				verb = VerbForKeyboard(a_event->idCode);
			} else if (a_event->deviceType == RE::InputEvent::DeviceType::kMouse &&
			           static_cast<std::uint32_t>(a_event->idCode) < kMouseVirtualKeys.size()) {
				verb = g_sceneKeymap.Lookup(kMouseVirtualKeys[a_event->idCode]);
			} else if (a_event->deviceType == RE::InputEvent::DeviceType::kGamepad) {
				verb = VerbForGamepad(a_event->idCode);  // R3 mirrors MMB
			}
			if (verb != Verb::kNone) {
				PostVerb(verb);
			}
		}

		bool MenuOwnsInput()
		{
			if (auto* main = RE::Main::GetSingleton(); main && main->isGameMenuPaused) {
				return true;
			}
			if (auto* ui = RE::UI::GetSingleton()) {
				// Interned once; leaked so process teardown never releases into a destroyed string pool.
				static const auto* const consoleMenu = new RE::BSFixedString(RE::Console::MENU_NAME);
				return ui->IsMenuOpen(*consoleMenu);
			}
			return false;
		}

		bool CursorMenuOpen()
		{
			if (auto* ui = RE::UI::GetSingleton()) {
				for (const auto& menu : ui->menuStack) {
					if (menu && (menu->flags & RE::IMenu::Flag::ShowCursor) != 0) {
						return true;
					}
				}
			}
			return false;
		}

		void Thunk(RE::BSInputEventReceiver* a_this, const RE::InputEvent* a_queueHead)
		{
			if (g_resetJumpButtons.exchange(false, std::memory_order_acq_rel)) g_jumpButtons.Clear();
			const auto capGen = g_orbit.captureGeneration.load(std::memory_order_acquire);
			if (capGen != g_orbit.seenCaptureGeneration) {
				g_orbit.seenCaptureGeneration = capGen;
				g_orbit.lastRmbPressNs = 0;
				g_orbit.rmbPressTravel = 0.0f;
			}
			InputRoutingContext ctx;
			ctx.legacyButtons = g_director.active.load(std::memory_order_relaxed) && !API::UsesContextualSceneHotkeys();
			ctx.captureMouse = g_orbit.captureMouse.load(std::memory_order_acquire);
			ctx.routingFlags = g_orbit.inputRouting.load(std::memory_order_relaxed);
			ctx.nativeFreeCamGamepad = g_orbit.nativeFreeCamGamepad.load(std::memory_order_relaxed);
			ctx.playerLocked = Player::PlayerInputLockService::GetSingleton().IsPlayerInputLocked();
			// Idle frames skip the menu query; every consumer below is gated on one of these.
			const bool anyConsumer = ctx.playerLocked || ctx.legacyButtons || ctx.captureMouse ||
			                         (ctx.routingFlags & ~kRouteSuppressSceneMenu) != 0;
			ctx.menuOwnsInput = anyConsumer && MenuOwnsInput();
			ctx.cursorMenuOpen = (ctx.captureMouse || ctx.playerLocked) && !ctx.menuOwnsInput &&
			                     (ctx.routingFlags & kRouteSuppressRawMouse) == 0 && CursorMenuOpen();

			const InputRoutingDecision route = ComputeInputRouting(ctx);
			if (route.resetOrbitInputs) {
				g_orbit.ResetGamepad();
				g_orbit.mouseRightHeld.store(false, std::memory_order_relaxed);
				g_orbit.orbitKeyW.store(false, std::memory_order_relaxed);
				g_orbit.orbitKeyS.store(false, std::memory_order_relaxed);
				g_orbit.orbitRecenter.store(false, std::memory_order_relaxed);
				g_orbit.lastRmbPressNs = 0;
				g_orbit.rmbPressTravel = 0.0f;
			} else if (route.captureOrbit) {
				if (!route.captureOrbitThumbsticks) {
					g_orbit.padLeftX.store(0.0f, std::memory_order_relaxed);
					g_orbit.padLeftY.store(0.0f, std::memory_order_relaxed);
					g_orbit.padRightX.store(0.0f, std::memory_order_relaxed);
					g_orbit.padRightY.store(0.0f, std::memory_order_relaxed);
				}
				if (!route.captureOrbitShoulders) {
					g_orbit.padLeftShoulder.store(false, std::memory_order_relaxed);
					g_orbit.padRightShoulder.store(false, std::memory_order_relaxed);
					g_orbit.padLeftThumb.store(false, std::memory_order_relaxed);
				}
				if (!route.captureOrbitTriggers) {
					g_orbit.padLeftTrigger.store(0.0f, std::memory_order_relaxed);
					g_orbit.padRightTrigger.store(0.0f, std::memory_order_relaxed);
				}
			}
			if ((route.engaged && !ctx.menuOwnsInput) || g_jumpButtons.Held()) {
				OSF_PROFILE_SCOPE("Input.Engaged");
				float frameDx = 0.0f;
				float frameDy = 0.0f;
				float frameWheel = 0.0f;
				int   frameActorStep = 0;
				bool  frameRecenter = false;
				bool  rmbHeld = route.captureOrbit && g_orbit.mouseRightHeld.load(std::memory_order_relaxed);
				for (const auto* event = a_queueHead; event; event = event->next) {
					const auto et = event->eventType;
					if (et == RE::InputEvent::EventType::kDeviceConnect) g_jumpButtons.Clear();
					if (et == RE::InputEvent::EventType::kButton && (route.blockJump || g_jumpButtons.Held())) {
						const auto* btn = static_cast<const RE::ButtonEvent*>(event);
						// QUserEvent can return DISABLED under the movement layer. The
						// translated name still identifies Jump regardless of the binding.
						if (g_jumpButtons.Consume({ static_cast<std::uint32_t>(btn->deviceType), btn->deviceID, btn->idCode },
								btn->value > 0.0f, btn->heldDownSecs == 0.0f, btn->strUserEvent,
								route.blockJump && btn->status != RE::InputEvent::Status::kStop)) {
							const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
							continue;
						}
					}
					if (ctx.menuOwnsInput || !route.engaged) continue;
					if (ctx.captureMouse && et == RE::InputEvent::EventType::kDeviceConnect) {
						g_orbit.ResetGamepad();
						frameActorStep = 0;
					}
					if (route.captureOrbitThumbsticks && et == RE::InputEvent::EventType::kThumbstick &&
						event->deviceType == RE::InputEvent::DeviceType::kGamepad) {
						CaptureThumbstick(event);
						if (route.stopOrbitThumbsticks) {
							const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
							continue;
						}
					}
					// Requested thumbstick consumption must precede the receiver, where movement dispatch occurs.
					if (route.consumeThumbsticksPreDispatch && et == RE::InputEvent::EventType::kThumbstick &&
						event->deviceType == RE::InputEvent::DeviceType::kGamepad) {
						const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
						continue;
					}
					if (route.dispatchLegacyButtons && et == RE::InputEvent::EventType::kButton) {
						MaybeDispatch(static_cast<const RE::ButtonEvent*>(event));
					}
					if (!route.captureOrbit) {
						continue;
					}
					if (et == RE::InputEvent::EventType::kMouseMove) {
						const auto* d = reinterpret_cast<const std::int32_t*>(
							reinterpret_cast<const std::byte*>(event) + kMouseMoveDeltaOffset);
						const float dx = static_cast<float>(d[0]);
						const float dy = static_cast<float>(d[1]);
						frameDx += dx;
						frameDy += dy;
						if (rmbHeld) {
							g_orbit.rmbPressTravel += std::hypot(dx, dy);
						}
					} else if (et == RE::InputEvent::EventType::kButton) {
						const auto* btn = static_cast<const RE::ButtonEvent*>(event);
						if (btn->deviceType == RE::InputEvent::DeviceType::kGamepad) {
							CaptureGamepadButton(btn, frameActorStep, route);
						} else if (btn->deviceType == RE::InputEvent::DeviceType::kKeyboard) {
							const bool down = btn->value > 0.0f;
							const bool pressed = down && btn->heldDownSecs == 0.0f;
							switch (btn->idCode) {
							case 'W':
								g_orbit.orbitKeyW.store(down, std::memory_order_relaxed);
								break;
							case 'S':
								g_orbit.orbitKeyS.store(down, std::memory_order_relaxed);
								break;
							case 'A':
								if (pressed) --frameActorStep;
								break;
							case 'D':
								if (pressed) ++frameActorStep;
								break;
							case 'R':
								if (pressed) frameRecenter = true;
								break;
							default:
								break;
							}
						} else if (btn->deviceType == RE::InputEvent::DeviceType::kMouse) {
							if (btn->idCode == kMouseRightButtonId) {
								const bool down = btn->value > 0.0f;
								if (down && btn->heldDownSecs == 0.0f) {
									const std::uint64_t nowNs = Util::MonotonicNs();
									if (g_orbit.lastRmbPressNs != 0 && nowNs >= g_orbit.lastRmbPressNs &&
										(nowNs - g_orbit.lastRmbPressNs) <= kDoubleClickWindowNs &&
										g_orbit.rmbPressTravel <= kDoubleClickMaxTravel) {
										frameRecenter = true;
										g_orbit.lastRmbPressNs = 0;
									} else {
										g_orbit.lastRmbPressNs = nowNs;
									}
									g_orbit.rmbPressTravel = 0.0f;
								}
								rmbHeld = down;
								g_orbit.mouseRightHeld.store(down, std::memory_order_relaxed);
								const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
							} else if (btn->idCode == kMouseWheelUpId || btn->idCode == kMouseWheelDownId) {
								frameWheel += btn->value / kWheelNotch;
								const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
							}
						}
					}
				}
				if (frameDx != 0.0f) {
					g_orbit.mouseDx.fetch_add(frameDx, std::memory_order_relaxed);
				}
				if (frameDy != 0.0f) {
					g_orbit.mouseDy.fetch_add(frameDy, std::memory_order_relaxed);
				}
				if (frameWheel != 0.0f) {
					g_orbit.mouseWheel.fetch_add(frameWheel, std::memory_order_relaxed);
				}
				if (frameActorStep != 0) {
					g_orbit.actorStep.fetch_add(frameActorStep, std::memory_order_relaxed);
				}
				if (frameRecenter) {
					g_orbit.orbitRecenter.store(true, std::memory_order_relaxed);
				}
			}
			(*InputHookSlot())(a_this, a_queueHead);
			// Consumers may also request that downstream receivers do not reuse these events.
			if (route.consumeGamepadPostDispatch) {
				for (const auto* event = a_queueHead; event; event = event->next) {
					if (event->deviceType == RE::InputEvent::DeviceType::kGamepad) {
						const_cast<RE::InputEvent*>(event)->status = RE::InputEvent::Status::kStop;
					}
				}
			}
		}
	}

	InputService& InputService::GetSingleton()
	{
		static InputService instance;
		return instance;
	}

	bool InputService::VerifyUiLayout()
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			REX::ERROR("[Input] RE::UI singleton is null; layout unverifiable");
			return false;
		}

		// The live receiver vptr must equal AddressLib's vtable before anything writes to the UI object.
		auto*      receiver = static_cast<RE::BSInputEventReceiver*>(ui);
		const auto liveVptr = *reinterpret_cast<const std::uintptr_t*>(receiver);
		const auto rdata = REX::FModule::GetExecutingModule().GetSection(".rdata");
		const auto vtbl = Util::MappedAddress(kReceiverVtbl, rdata, 2 * sizeof(void*));
		if (!vtbl || liveVptr != vtbl) {
			REX::ERROR("[Input] UI layout guard FAILED — live BSInputEventReceiver vptr {:#x} != "
					   "AddressLib ID {} {:#x} (CommonLibSF layout or address library stale for "
					   "this game version); dumping all entries:",
				liveVptr, kReceiverVtbl.id(), vtbl);
			for (std::size_t i = 0; i < RE::UI::VTABLE.size(); ++i) {
				const auto entry = Util::MappedAddress(RE::UI::VTABLE[i], rdata);
				REX::ERROR("[Input]   UI::VTABLE[{:2}] (ID {}) = {:#x}{}",
					i, RE::UI::VTABLE[i].id(), entry,
					entry == liveVptr ? "  <-- matches live vptr" : "");
			}
			return false;
		}
		return true;
	}

	bool InputService::Install()
	{
		auto& hook = InputHookSlot();
		if (hook && hook->GetEnabled()) {
			return true;
		}
		if (!VerifyUiLayout()) {
			REX::ERROR("[Input] refusing to install (UI layout guard failed) — native input channel unavailable");
			return false;
		}

		// Slot 1 = PerformInputProcessing (0 = destructor).
		hook.emplace("[Input] UI::PerformInputProcessing", kReceiverVtbl, 1, &Thunk);
		if (!hook->Enable()) {
			hook.reset();
			return false;
		}
		REX::DEBUG("[Input] installed vfunc hook on UI::PerformInputProcessing");
		return true;
	}

	void InputService::OnSceneHotkey(const char*, const char* id, void*) noexcept
	{
		if (!id) {
			return;
		}
		for (const auto& key : kSceneKeys) {
			if (std::string_view(id) == key.ActionId()) {
				PostVerb(key.verb);
				return;
			}
		}
	}

	void InputService::SetVerbHandler(std::function<void(Verb, const Grant&)> a_handler)
	{
		std::scoped_lock l{ g_director.grantLock };
		g_director.verbHandler = std::move(a_handler);
	}

	void InputService::Engage(const Grant& a_grant)
	{
		Grant snapshot;
		{
			std::scoped_lock l{ g_director.grantLock };
			g_director.grant = a_grant;
			snapshot = g_director.grant;
		}
		API::SetSceneHotkeys(snapshot);
		g_director.active.store(true, std::memory_order_relaxed);
		REX::DEBUG("[Input] director channel engaged for scene {:#010x} (capabilities {:#x}, locked {})",
			a_grant.handle, a_grant.capabilities, a_grant.locked);
	}

	void InputService::Release(std::int32_t a_handle)
	{
		bool  cleared = false;
		Grant snapshot;
		{
			std::scoped_lock l{ g_director.grantLock };
			if (g_director.grant.handle == a_handle) {
				g_director.grant = Grant{};
				snapshot = g_director.grant;
				cleared = true;
			}
		}
		if (cleared) {
			API::SetSceneHotkeys(snapshot);
			g_director.active.store(false, std::memory_order_relaxed);
			REX::DEBUG("[Input] director channel released for scene {:#010x}", a_handle);
		}
	}

	void InputService::OnStopAll()
	{
		g_resetJumpButtons.store(true, std::memory_order_release);
		Grant snapshot;
		{
			std::scoped_lock l{ g_director.grantLock };
			g_director.grant = Grant{};
			snapshot = g_director.grant;
		}
		API::SetSceneHotkeys(snapshot);
		g_director.active.store(false, std::memory_order_relaxed);
		g_orbit.nativeFreeCamGamepad.store(false, std::memory_order_relaxed);
		SetInputRouting(0);
		SetMouseCapture(false);
	}

	void InputService::SetMouseCapture(bool a_on)
	{
		g_orbit.captureGeneration.fetch_add(1, std::memory_order_acq_rel);
		g_orbit.captureMouse.store(a_on, std::memory_order_release);
		g_orbit.ResetMouseAndKeys();
		g_orbit.ResetGamepad();
	}

	void InputService::InjectOrbitDelta(float a_dx, float a_dy, float a_wheel)
	{
		if (!g_orbit.captureMouse.load(std::memory_order_acquire)) {
			return;  // inactive input must not bank deltas
		}
		if (std::isfinite(a_dx) && a_dx != 0.0f) {
			g_orbit.mouseDx.fetch_add(a_dx, std::memory_order_relaxed);
		}
		if (std::isfinite(a_dy) && a_dy != 0.0f) {
			g_orbit.mouseDy.fetch_add(a_dy, std::memory_order_relaxed);
		}
		if (std::isfinite(a_wheel) && a_wheel != 0.0f) {
			g_orbit.mouseWheel.fetch_add(a_wheel, std::memory_order_relaxed);
		}
	}

	void InputService::SetInputRouting(std::uint32_t a_flags)
	{
		const auto masked = a_flags & kRouteSupportedMask;
		g_orbit.inputRouting.store(masked, std::memory_order_relaxed);
		Player::PlayerInputLockService::GetSingleton().SetSuppressSceneMenu((masked & kRouteSuppressSceneMenu) != 0);
	}

	void InputService::SetNativeFreeCamGamepad(bool a_on)
	{
		g_orbit.nativeFreeCamGamepad.store(a_on, std::memory_order_relaxed);
	}

	void InputService::DrainMouseDelta(float& a_dx, float& a_dy)
	{
		a_dx = g_orbit.mouseDx.exchange(0.0f, std::memory_order_relaxed);
		a_dy = g_orbit.mouseDy.exchange(0.0f, std::memory_order_relaxed);
	}

	void InputService::DrainWheelDelta(float& a_wheel)
	{
		a_wheel = g_orbit.mouseWheel.exchange(0.0f, std::memory_order_relaxed);
	}

	bool InputService::MouseRightHeld() const
	{
		return g_orbit.mouseRightHeld.load(std::memory_order_relaxed);
	}

	float InputService::OrbitFocusHeightInput() const
	{
		const float up = g_orbit.orbitKeyW.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
		const float down = g_orbit.orbitKeyS.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
		return up - down;
	}

	bool InputService::DrainOrbitRecenter()
	{
		return g_orbit.orbitRecenter.exchange(false, std::memory_order_relaxed);
	}

	int InputService::DrainOrbitActorStep()
	{
		return g_orbit.actorStep.exchange(0, std::memory_order_relaxed);
	}

	GamepadState InputService::ReadGamepadState() const
	{
		return g_orbit.ReadGamepad();
	}
}
