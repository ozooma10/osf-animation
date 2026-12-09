#include "Scene/FacePerformance.h"

#include "Scene/SceneEventRelay.h"
#include "Scene/SceneRuntime.h"
#include "RE/B/BGSKeyword.h"
#include "Util/OptionalRelocation.h"

namespace OSF::Scene::FacePerformance
{
	namespace
	{
		using Controller = std::byte;
		using GetController = Controller* (*)(RE::AIProcess*, RE::Actor*);
		using SetArchetype = bool (*)(RE::AIProcess*, RE::Actor*, const RE::BSFixedString&);
		using RefreshArchetype = void (*)(RE::Actor*);
		GetController getController{};
		SetArchetype setArchetype{};
		RefreshArchetype refreshArchetype{};

		// 1.16.244 Actor.ChangeAnimFaceArchetype calls 100510 to replace actor keywords,
		// then 100511 to resolve them. That resolver submits the keyword editor ID to 102388.
		// Its worker stores the accepted BSFixedString at face controller +0x3B0. Using the
		// presentation call leaves the reference's original keywords and save data alone.
		const RE::BSFixedString& Active(const Controller* a_controller)
		{
			return *reinterpret_cast<const RE::BSFixedString*>(a_controller + 0x3B0);
		}

		using Store = detail::ChannelStore<RE::TESFormID, RE::Actor*, Controller*, RE::BSFixedString>;

		Store& FaceStore()
		{
			// Process lifetime: tracks hold RE::BSFixedString and must not run during DLL_PROCESS_DETACH.
			static auto* const store = new Store();
			return *store;
		}

		Controller* ControllerFor(RE::Actor* a_actor)
		{
			if (!a_actor || !a_actor->currentProcess || !a_actor->parentCell) return nullptr;
			{
				const auto loaded = a_actor->loadedData.LockRead();
				if (!*loaded || !(*loaded)->data3D) return nullptr;
			}
			return getController(a_actor->currentProcess, a_actor);
		}

		void RestoreActor(RE::TESFormID a_id, const Store::ActorTrack& a_track)
		{
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
			auto* controller = actor == a_track.identity ? ControllerFor(actor) : nullptr;
			if (!detail::Owns(a_track, controller, Active)) {
				if (a_track.lastScene != 0) {
					REX::INFO("[Face] released scene={:#010x} actor={:08X} superseded or unloaded", a_track.lastScene, a_id);
				} else {
					REX::INFO("[Face] released actor={:08X} superseded or unloaded", a_id);
				}
				return;
			}
			const bool accepted = setArchetype(actor->currentProcess, actor, a_track.previous);
			const auto* after = ControllerFor(actor);
			if (accepted && after == controller && Active(after) == a_track.previous) {
				if (a_track.lastScene != 0) {
					REX::INFO("[Face] restored scene={:#010x} actor={:08X} previous='{}' active='{}'",
						a_track.lastScene, a_id, a_track.previous.c_str(), Active(after).c_str());
				} else {
					REX::INFO("[Face] restored actor={:08X} previous='{}' active='{}'",
						a_id, a_track.previous.c_str(), Active(after).c_str());
				}
			} else {
				if (a_track.lastScene != 0) {
					REX::WARN("[Face] restore refused scene={:#010x} actor={:08X} previous='{}'",
						a_track.lastScene, a_id, a_track.previous.c_str());
				} else {
					REX::WARN("[Face] restore refused actor={:08X} previous='{}'",
						a_id, a_track.previous.c_str());
				}
			}
		}

		struct RuntimeBackend
		{
			const RE::BSFixedString& (*readActive)(const Controller*) = &Active;

			Controller* controllerFor(RE::Actor* a_actor) const { return ControllerFor(a_actor); }
			RE::Actor*  lookupActor(RE::TESFormID a_id) const { return RE::TESForm::LookupByID<RE::Actor>(a_id); }

			void refreshBaseline(RE::Actor* a_actor) const
			{
				// The asset resolver compares the requested C string against "AnimFaceArchetype".
				// Its null-string path is unsafe. Let vanilla resolve the actor's own keywords
				// (or its Neutral fallback) before taking ownership of an uninitialized face.
				refreshArchetype(a_actor);
			}

			void onMissingBaseline(RE::TESFormID a_id) const
			{
				REX::WARN("[Face] skipped actor={:08X}: vanilla could not resolve a baseline", a_id);
			}

			void onResolvedBaseline(RE::TESFormID a_id, const RE::BSFixedString& a_previous) const
			{
				REX::INFO("[Face] vanilla baseline actor={:08X} active='{}'", a_id, a_previous.c_str());
			}

			bool apply(RE::Actor* a_actor, Controller* a_controller, const RE::BSFixedString& a_desired) const
			{
				const bool accepted = setArchetype(a_actor->currentProcess, a_actor, a_desired);
				const auto* after = ControllerFor(a_actor);
				if (!accepted || after != a_controller || Active(after) != a_desired) {
					REX::WARN("[Face] refused actor={:08X} target='{}'", a_actor->GetFormID(), a_desired.c_str());
					return false;
				}
				REX::DEBUG("[Face] applied actor={:08X} active='{}'", a_actor->GetFormID(), Active(after).c_str());
				return true;
			}

			void restore(RE::TESFormID a_id, const Store::ActorTrack& a_track) const
			{
				RestoreActor(a_id, a_track);
			}
		};

		std::optional<RE::BSFixedString> ResolveArchetypeKeyword(std::string_view a_input)
		{
			const auto editorID = detail::NormalizeArchetype(a_input);
			if (editorID.empty()) return std::nullopt;
			auto* keyword = RE::TESForm::LookupByEditorID<RE::BGSKeyword>(RE::BSFixedString(editorID));
			if (!keyword || keyword->formEditorID.empty()) {
				REX::WARN("[Face] unknown keyword '{}'", editorID);
				return std::nullopt;
			}
			return RE::BSFixedString(keyword->formEditorID.c_str());
		}
	}

	void Initialize(bool a_verifiedRuntime)
	{
		if (!a_verifiedRuntime) return;
		getController = reinterpret_cast<GetController>(Util::CodeAddress(REL::ID(102385)));
		setArchetype = reinterpret_cast<SetArchetype>(Util::CodeAddress(REL::ID(102388)));
		refreshArchetype = reinterpret_cast<RefreshArchetype>(Util::CodeAddress(REL::ID(100511)));
	}

	bool IsAvailable() noexcept
	{
		return getController && setArchetype && refreshArchetype;
	}

	void OnEvent(const SceneEvent& a_event)
	{
		if (!IsAvailable()) return;
		RuntimeBackend backend;
		if (a_event.event == Event::kCue) {
			if (!a_event.actor || !a_event.cue.starts_with(detail::kCuePrefix) || a_event.role.empty()) return;
			const auto desired = ResolveArchetypeKeyword(a_event.cue);
			if (!desired) return;
			RE::BSFixedString previous;
			if (FaceStore().ApplyAuthored(a_event.scene, a_event.node, a_event.actor->GetFormID(), a_event.actor, *desired, backend, &previous)) {
				REX::INFO("[Face] applied scene={:#010x} actor={:08X} role={} previous='{}' active='{}'",
					a_event.scene, a_event.actor->GetFormID(), a_event.role, previous.c_str(), desired->c_str());
			}
		} else if (a_event.event == Event::kNodeExit) {
			FaceStore().OnNodeExit(a_event.scene, a_event.node, backend);
		} else if (a_event.event == Event::kSceneEnd) {
			FaceStore().OnSceneEnd(a_event.scene, backend);
		}
	}

	std::uint64_t CreateChannel(std::int32_t a_scene, std::int32_t a_priority)
	{
		if (!IsAvailable()) return 0;
		return FaceStore().CreateChannel(a_scene, a_priority,
			[](std::int32_t a_id) { return SceneRuntime::GetSingleton().IsLive(a_id); });
	}

	bool SetChannelArchetype(std::uint64_t a_channel, RE::Actor* a_actor, std::string_view a_archetype)
	{
		if (!IsAvailable() || !a_channel || !a_actor) return false;
		RuntimeBackend backend;
		if (a_archetype.empty()) {
			return FaceStore().ClearChannel(a_channel, a_actor->GetFormID(), backend);
		}
		const auto desired = ResolveArchetypeKeyword(a_archetype);
		if (!desired) return false;
		return FaceStore().SetChannelArchetype(a_channel, a_actor->GetFormID(), a_actor, *desired, backend);
	}

	bool ClearChannel(std::uint64_t a_channel, RE::Actor* a_actor)
	{
		if (!IsAvailable() || !a_channel) return false;
		RuntimeBackend backend;
		return FaceStore().ClearChannel(a_channel,
			a_actor ? std::optional<RE::TESFormID>{ a_actor->GetFormID() } : std::nullopt, backend);
	}

	bool CloseChannel(std::uint64_t a_channel)
	{
		if (!IsAvailable() || !a_channel) return false;
		RuntimeBackend backend;
		return FaceStore().CloseChannel(a_channel, backend);
	}

	void ReleaseBeforeLoad()
	{
		if (!IsAvailable()) return;
		FaceStore().ReleaseBeforeLoad(&RestoreActor);
	}

	void WorldReset()
	{
		FaceStore().WorldReset(); // the old actors and their face controllers are being discarded
	}
}
