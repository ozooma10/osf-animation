#include "Scene/FacePerformance.h"

#include "Scene/SceneEventRelay.h"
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
		constexpr std::string_view kPrefix = "osf.face.";

		// 1.16.244 Actor.ChangeAnimFaceArchetype calls 100510 to replace actor keywords,
		// then 100511 to resolve them. That resolver submits the keyword editor ID to 102388.
		// Its worker stores the accepted BSFixedString at face controller +0x3B0. Using the
		// presentation call leaves the reference's original keywords and save data alone.
		const RE::BSFixedString& Active(const Controller* a_controller)
		{
			return *reinterpret_cast<const RE::BSFixedString*>(a_controller + 0x3B0);
		}

		struct Track
		{
			std::int32_t scene;
			std::string node;
			RE::Actor* identity;
			Controller* controller;
			RE::BSFixedString previous;
			RE::BSFixedString applied;
			bool yielded{};
		};
		struct State
		{
			std::mutex                                mutex;
			std::unordered_map<RE::TESFormID, Track> tracks;
		};

		State& TracksState()
		{
			// Process lifetime: Track holds RE::BSFixedString and must not run during DLL_PROCESS_DETACH.
			static auto* const state = new State();
			return *state;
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

		bool Owns(const Track& a_track, Controller* a_controller)
		{
			return detail::Owns(a_track, a_controller, Active);
		}

		void Restore(RE::TESFormID a_id, const Track& a_track)
		{
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
			auto* controller = actor == a_track.identity ? ControllerFor(actor) : nullptr;
			if (!Owns(a_track, controller)) {
				REX::INFO("[Face] released scene={:#010x} actor={:08X} superseded or unloaded", a_track.scene, a_id);
				return;
			}
			const bool accepted = setArchetype(actor->currentProcess, actor, a_track.previous);
			const auto* after = ControllerFor(actor);
			if (accepted && after == controller && Active(after) == a_track.previous) {
				REX::INFO("[Face] restored scene={:#010x} actor={:08X} previous='{}' active='{}'",
					a_track.scene, a_id, a_track.previous.c_str(), Active(after).c_str());
			} else {
				REX::WARN("[Face] restore refused scene={:#010x} actor={:08X} previous='{}'",
					a_track.scene, a_id, a_track.previous.c_str());
			}
		}

		void Apply(const SceneEvent& a_event)
		{
			auto* actor = a_event.actor;
			auto* controller = ControllerFor(actor);
			if (!controller) return;
			const auto editorID = std::string_view(a_event.cue).substr(kPrefix.size());
			if (!editorID.starts_with("AnimFaceArchetype")) return;
			auto* keyword = RE::TESForm::LookupByEditorID<RE::BGSKeyword>(RE::BSFixedString(editorID));
			if (!keyword || keyword->formEditorID.empty()) {
				REX::WARN("[Face] unknown keyword '{}'", editorID);
				return;
			}
			const auto id = actor->GetFormID();
			const RE::BSFixedString desired(keyword->formEditorID.c_str());
			RE::BSFixedString previous = Active(controller);
			auto& tracks = TracksState().tracks;
			if (!tracks.contains(id) && previous.empty()) {
				// The asset resolver compares the requested C string against "AnimFaceArchetype".
				// Its null-string path is unsafe. Let vanilla resolve the actor's own keywords
				// (or its Neutral fallback) before taking ownership of an uninitialized face.
				refreshArchetype(actor);
				controller = ControllerFor(actor);
				previous = controller ? Active(controller) : RE::BSFixedString{};
				if (previous.empty()) {
					REX::WARN("[Face] skipped actor={:08X}: vanilla could not resolve a baseline", id);
					return;
				}
				REX::INFO("[Face] vanilla baseline actor={:08X} active='{}'", id, previous.c_str());
			}
			auto [it, fresh] = tracks.try_emplace(id, a_event.scene, a_event.node, actor, controller,
				previous, previous);
			auto& track = it->second;
			if (track.scene != a_event.scene || track.node != a_event.node) return;
			if (track.identity != actor || !Owns(track, controller)) {
				track.yielded = true; // another owner changed the face; yield for the rest of this node
				return;
			}
			const bool accepted = setArchetype(actor->currentProcess, actor, desired);
			const auto* after = ControllerFor(actor);
			if (!accepted || after != controller || Active(after) != desired) {
				REX::WARN("[Face] refused scene={:#010x} actor={:08X} target='{}'", track.scene, id, desired.c_str());
				if (fresh) tracks.erase(it);
				return;
			}
			track.applied = desired;
			REX::INFO("[Face] applied scene={:#010x} actor={:08X} role={} previous='{}' active='{}'",
				track.scene, id, a_event.role, track.previous.c_str(), Active(after).c_str());
		}
	}

	void Initialize(bool a_verifiedRuntime)
	{
		if (!a_verifiedRuntime) return;
		getController = reinterpret_cast<GetController>(Util::CodeAddress(REL::ID(102385)));
		setArchetype = reinterpret_cast<SetArchetype>(Util::CodeAddress(REL::ID(102388)));
		refreshArchetype = reinterpret_cast<RefreshArchetype>(Util::CodeAddress(REL::ID(100511)));
	}

	void OnEvent(const SceneEvent& a_event)
	{
		if (!getController || !setArchetype || !refreshArchetype) return;
		auto& state = TracksState();
		if (a_event.event == Event::kCue) {
			if (!a_event.cue.starts_with(kPrefix) || a_event.role.empty()) return;
			std::lock_guard lock(state.mutex);
			Apply(a_event);
		} else if (a_event.event == Event::kNodeExit || a_event.event == Event::kSceneEnd) {
			std::lock_guard lock(state.mutex);
			std::erase_if(state.tracks, [&](const auto& entry) {
				const auto& track = entry.second;
				if (track.scene != a_event.scene || (a_event.event == Event::kNodeExit && track.node != a_event.node)) return false;
				Restore(entry.first, track);
				return true;
			});
		}
	}

	void ReleaseBeforeLoad()
	{
		auto& state = TracksState();
		detail::ReleaseBeforeLoad(state.tracks, state.mutex, Restore);
	}

	void WorldReset()
	{
		auto& state = TracksState();
		std::lock_guard lock(state.mutex);
		state.tracks.clear(); // the old actors and their face controllers are being discarded
	}
}
