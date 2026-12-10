#include "Scene/SceneRuntime.h"
#include "Animation/GraphManager.h"
#include "Profiling/Profile.h"
#include "UI/FadeService.h"

namespace OSF::Scene {
    void SceneRuntime::ReleaseCover(const std::shared_ptr<PreparedTransition>& p) {
        if (p->coverReleased) return;
        p->coverReleased = true;
        UI::FadeService::GetSingleton().EndTransition(p->coverToken);
        bool resume{};
        {
            std::lock_guard lock{_lock};
            if (auto* s = Resolve(p->context.scene); s && s->cover == p) {
                s->cover.reset();
                if (!s->preparation) s->transitioning = false;
                resume = p->committed && !p->reset && !p->cancelled && s->playbackId == p->published;
            }
        }
        if (resume) {
            Animation::GraphManager::GetSingleton().HoldForPreparation(p->cast.front(),p->published,false);
            if (!p->cancelled) NotifySceneObserver();
        }
        if (!p->cancelled && !p->reset) FlushPendingStop(p->context.scene);
    }
    bool SceneRuntime::PollCover(const std::shared_ptr<PreparedTransition>& p) {
        OSF_PROFILE_SCOPE("Scene.PollCover");
        if (p->coverReleased) return false;
        bool live{};
        {
            std::lock_guard lock{_lock};
            const auto* s = Resolve(p->context.scene);
            live = s && s->cover == p;
        }
        if (p->reset || !live) { ReleaseCover(p); return false; }
        // Nothing is revealed inside a save window; its deadlines do not run there either.
        if (_preparationSaving && !p->cancelled) return true;
        const auto now = PreparationNow();
        auto& fade = UI::FadeService::GetSingleton();
        const bool expired = p->coverState.Expired(now) || !fade.OwnsTransition(p->coverToken);
        if (p->cancelled || expired) {
            if (expired) { p->timedOut = true; p->failureReason = "transition-cover-timeout"; p->interrupted = true; }
            p->cancelled = true;
            if (!p->committed && p->context.attempt)
                _preparers.Cancel(p->context.attempt, expired ? Preparation::Outcome::TimedOut : Preparation::Outcome::Cancelled);
            ReleaseCover(p);
            if (p->committed) StopWithCause(p->context.scene,
                expired ? TerminationCause::kInterrupted : p->cancelCause.value_or(TerminationCause::kCancelled));
            // A not-yet-admitted preparation observes cancellation on its next StartPreparation.
            return false;
        }
        if (p->coverState.CanReveal(Animation::GraphManager::GetSingleton().SceneBlendComplete(p->cast,p->published))) {
            if (fade.RevealTransition(p->coverToken)) p->coverState.Revealing(now);
        }
        if (p->coverState.Finished(now)) { ReleaseCover(p); return false; }
        return true;
    }
}
