#include "Audio/WwiseBackend.h"
#include "Audio/OneShotMedia.h"
#include "Util/MonotonicClock.h"
#include "Util/OptionalRelocation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace OSF::Audio::Wwise
{
    namespace
    {
        // Raw AK entry points, traced from the game's own registration/teardown.
        // 1.16.244: RegisterGameObj = 150401, UnregisterGameObj = 150436.
        // Do NOT use the historical CommonLib StopAll binding at 150401: it registers.
        using ObjectFn = std::uint32_t (*)(std::uint64_t);
        ObjectFn registerObject{}, unregisterObject{};
        bool supported{};
        // Emitters live while their actor stays loaded: a loop or long clip can outlast any idle
        // limit, and nothing reports when a sound ends. Only a full registry evicts, oldest cue first.
        constexpr std::size_t kMaxEmitters = 256;
        constexpr std::uint64_t kNamespace = 0x4F53464100000000ull;
        std::uint32_t nextObject = 1; // Never reused, including across world replacement.
        struct Emitter {
            std::uint32_t actor; RE::Actor* identity;
            std::uint64_t lastUseMs{};
            RE::BGSAudio::AkSoundPosition position{};  // last sent to Wwise
#ifdef OSF_ANIMATION_SMOKE
            std::uint64_t updates{};
#endif
        };

        // Nine plain floats, no padding: a bitwise compare is exact and skips the unchanged case.
        bool SamePosition(const RE::BGSAudio::AkSoundPosition& a, const RE::BGSAudio::AkSoundPosition& b)
        {
            return std::memcmp(&a, &b, sizeof(a)) == 0;
        }
        std::unordered_map<std::uint64_t, Emitter> emitters;

        // Called only on the verified frame drain. Identity is compared, never dereferenced;
        // form lookup resolves current lifetime and the loaded-data read lock verifies 3D.
        bool Position(RE::Actor* actor, RE::BGSAudio::AkSoundPosition& out)
        {
            if (!actor || !actor->parentCell) return false;
            const auto loaded = actor->loadedData.LockRead();
            if (!*loaded || !(*loaded)->data3D) return false;
            const auto p = actor->data.location;
            const auto heading = actor->data.angle.z;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(heading)) return false;
            // Native converter 0x140F195E0: game XYZ -> Wwise XZY, without a scale.
            out = {{-std::sin(heading), 0, std::cos(heading)}, {0, 1, 0}, {p.x, p.z, p.y}};
            return true;
        }
    }

    void InitializeRoleEmitters()
    {
        const auto reg = Util::CodeAddress(REL::ID(150401));
        const auto unreg = Util::CodeAddress(REL::ID(150436));
        const auto pos = Util::CodeAddress(REL::ID(150420));
        if (!reg || !unreg || !pos) {
            REX::WARN("[Audio] role emitter native entry points unavailable");
            return;
        }
        registerObject = reinterpret_cast<ObjectFn>(reg);
        unregisterObject = reinterpret_cast<ObjectFn>(unreg);
        supported = true;
    }

    static EmitterResult PrepareEmitter(RE::Actor* actor)
    {
        RE::BGSAudio::AkSoundPosition position{};
        if (!Position(actor,position)) return std::unexpected(EmitterError::ActorUnavailable);
        if (!supported) return std::unexpected(EmitterError::BackendFailure);
        const auto now = Util::MonotonicMs();
        for (auto& [id, emitter] : emitters) {
            if (emitter.actor == actor->formID && emitter.identity == actor) {
                emitter.lastUseMs = now;
                if (SamePosition(position, emitter.position)) return id;
                if (RE::BGSAudio::AkSoundEngine::SetPosition(id,position) != 1) return std::unexpected(EmitterError::BackendFailure);
                emitter.position = position;
                return id;
            }
        }
        if (!nextObject) return std::unexpected(EmitterError::BackendFailure);
        if (emitters.size() >= kMaxEmitters) {
            // Unregistering stops whatever still plays on it; a stale playing ID stops harmlessly.
            const auto oldest = std::min_element(emitters.begin(), emitters.end(),
                [](const auto& a, const auto& b) { return a.second.lastUseMs < b.second.lastUseMs; });
            REX::DEBUG("[Audio] role emitters full; evicting {:#x} for actor {:08X}", oldest->first, oldest->second.actor);
            OneShotMedia::InterruptEmitter(oldest->first);
            unregisterObject(oldest->first);
            emitters.erase(oldest);
        }
        const auto id = kNamespace | nextObject++;
        if (registerObject(id) != 1) return std::unexpected(EmitterError::BackendFailure);
        if (RE::BGSAudio::AkSoundEngine::SetPosition(id,position) != 1) {
            unregisterObject(id);
            return std::unexpected(EmitterError::BackendFailure);
        }
        emitters.emplace(id,Emitter{actor->formID,actor,now,position});
#ifdef OSF_ANIMATION_SMOKE
        emitters.at(id).updates = 1;
#endif
        REX::DEBUG("[Audio] registered role emitter {:#x} for actor {:08X}",id,actor->formID);
        return id;
    }

    std::uint64_t PrepareRoleEmitter(RE::Actor* actor)
    {
        return PrepareEmitter(actor).value_or(0);
    }

    EmitterResult PrepareVoiceEmitter(std::uint32_t actorId)
    {
        auto* form = RE::TESForm::LookupByID(actorId);
        return PrepareEmitter(form ? form->As<RE::Actor>() : nullptr);
    }

    bool RoleEmitterCurrent(std::uint64_t id) { return !id || emitters.contains(id); }

    std::vector<RetiredEmitter> TickRoleEmitters()
    {
        std::vector<RetiredEmitter> retired;
        for (auto it = emitters.begin(); it != emitters.end();) {
            auto* form = RE::TESForm::LookupByID(it->second.actor);
            auto* actor = form ? form->As<RE::Actor>() : nullptr;
            RE::BGSAudio::AkSoundPosition position{};
            // A stationary actor sends nothing; Wwise keeps the last position.
            const bool unavailable = actor != it->second.identity || !Position(actor,position);
            if (unavailable ||
                (!SamePosition(position, it->second.position) && RE::BGSAudio::AkSoundEngine::SetPosition(it->first,position) != 1)) {
                retired.push_back({it->first, unavailable ? EmitterError::ActorUnavailable : EmitterError::BackendFailure});
                OneShotMedia::InterruptEmitter(it->first);
                unregisterObject(it->first);
                it = emitters.erase(it);
            } else {
                it->second.position = position;
#ifdef OSF_ANIMATION_SMOKE
                ++it->second.updates;
#endif
                ++it;
            }
        }
        return retired;
    }

#ifdef OSF_ANIMATION_SMOKE
    std::vector<EmitterObservation> ObserveRoleEmitters()
    {
        std::vector<EmitterObservation> result;
        for (const auto& [id,e] : emitters) result.push_back({id,e.actor,e.position,e.updates});
        return result;
    }
#endif

    void ResetRoleEmitters()
    {
        for (const auto& [id, emitter] : emitters) { (void)emitter; unregisterObject(id); }
        emitters.clear();
    }
}
