#include "Preparation/Coordinator.h"
#include "Profiling/Profile.h"

#include <algorithm>
#include <limits>

namespace OSF::Preparation
{
    Token Coordinator::Next() { return _next && _next != std::numeric_limits<Token>::max() ? _next++ : 0; }
    Token Coordinator::Register(Provider provider)
    {
		if (!provider.invoke || !provider.finish || bool(provider.commit) != bool(provider.release) || !provider.timeoutMs || provider.timeoutMs > 5000)
			return 0;
		const auto id = Next();
        if (id) _providers.emplace(id, std::move(provider));
        return id;
    }
    bool Coordinator::Unregister(Token provider)
    {
        if (!_providers.erase(provider)) return false;
        std::vector<Token> cancel;
        for (const auto& [id, a] : _attempts)
            if (std::any_of(a->providers.begin(), a->providers.end(), [&](const auto& e) { return e.token == provider; }))
                cancel.push_back(id);
        for (auto id : cancel) Cancel(id, Outcome::OwnerWithdrawn);
        return true;
    }
    Token Coordinator::Begin(Context context, Hooks hooks)
    {
        if (_resetting || !context.scene || context.actors.empty() || !hooks.valid || !hooks.preflight ||
            !hooks.apply || !hooks.ready || !hooks.commit || !hooks.finish) return 0;
        if (std::any_of(_attempts.begin(), _attempts.end(), [&](const auto& e) { return e.second->context.scene == context.scene; })) return 0;
        const auto now = _nowMs();
        const auto id = Next();
        if (!id) return 0;
        auto a = std::make_shared<Attempt>();
        context.attempt = id;
        context.provider = 0;
        a->context = std::move(context); a->hooks = std::move(hooks);
        std::uint32_t timeout = 5000;
        for (const auto& [token, provider] : _providers) {
            a->providers.push_back({token, provider});
            timeout = std::min(timeout, provider.timeoutMs);
        }
        std::stable_sort(a->providers.begin(), a->providers.end(), [](const auto& x, const auto& y) {
            return x.provider.order < y.provider.order;
        });
        a->deadline = now + timeout;
        _attempts.emplace(id, a);
        return id;
    }
    std::optional<Outcome> Coordinator::Invalidated(const Attempt& a)
    {
        if (a.hooks.valid()) return std::nullopt;
        return a.hooks.invalidReason ? a.hooks.invalidReason() : Outcome::Cancelled;
    }
    bool Coordinator::Valid(const std::shared_ptr<Attempt>& a)
    {
        if (a->cancelled || !Contains(a->context.attempt)) return false;
        if (const auto reason = Invalidated(*a)) {
            a->cancelled = reason;
            return false;
        }
        return !a->cancelled && Contains(a->context.attempt);
    }
	std::optional<Token> Coordinator::CurrentProvider(Token attempt, std::optional<Phase> phase) const
	{
        const auto it = _attempts.find(attempt);
		if (it == _attempts.end() || (phase && it->second->phase != *phase) || !it->second->context.provider || it->second->cancelled)
			return {};
		return it->second->context.provider;
    }
	std::vector<Token> Coordinator::Providers(Token attempt) const
	{
		std::vector<Token> out;
		const auto         it = _attempts.find(attempt);
		if (it != _attempts.end())
			for (const auto& e : it->second->providers) out.push_back(e.token);
		return out;
	}
	void Coordinator::Finish(const std::shared_ptr<Attempt>& a, Outcome outcome)
    {
        OSF_PROFILE_SCOPE("Prep.Coordinator.Finish");
        if (a->finishing) return;
        a->finishing = true;
        _attempts.erase(a->context.attempt); // callbacks cannot cancel/re-publish this attempt
        // End publication leases before provider finalizers, rollback, and scene events.
        for (auto i = a->commitPrefix; i-- > 0;) {
            a->context.provider = a->providers[i].token;
            const auto& release = a->providers[i].provider.release;
            if (release) try { release(a->context); } catch (...) {}
        }
        // A finalizer may invalidate the attempt (cancel, reset); later finalizers see that outcome.
        for (auto i = a->entered; i-- > 0;) {
            a->context.provider = a->providers[i].token;
            outcome = Invalidated(*a).value_or(outcome);
            try { a->providers[i].provider.finish(a->context, outcome); } catch (...) {}
        }
        try {
            outcome = Invalidated(*a).value_or(outcome);
            a->hooks.finish(outcome, a->applied);
        } catch (...) {}
	}
    bool Coordinator::Cancel(Token attempt, Outcome reason)
    {
        const auto it = _attempts.find(attempt);
        if (it == _attempts.end()) return false;
        const auto a = it->second;
        a->cancelled = reason;
        if (!a->pumping) Finish(a, reason);
        return true;
    }
    void Coordinator::Reset()
    {
        if (_resetting) return;
        _resetting = true;
        std::vector<Token> ids;
        for (const auto& [id, a] : _attempts) ids.push_back(id);
        for (auto id : ids) Cancel(id, Outcome::WorldReset);
        _resetting = false;
        // Registrations survive; attempt tokens never recycle.
    }
    bool Coordinator::CanContinue(const std::shared_ptr<Attempt>& a)
    {
        if (!Valid(a)) return false;
        if (_nowMs() < a->deadline) return true;
        a->cancelled = Outcome::TimedOut;
        return false;
    }
    void Coordinator::Advance(const std::shared_ptr<Attempt>& a)
    {
        if (!CanContinue(a)) return;
        if (a->phase == Phase::Plan) {
            for (const auto& entry : a->providers) {
                ++a->entered;
                a->context.provider = entry.token;
                const auto decision = OSF_PROFILE_CALL("Prep.Provider.Plan", entry.provider.invoke(a->context, Phase::Plan));
                a->context.provider = 0;
                if (!CanContinue(a)) return;
                if (decision != Decision::Approve) { a->cancelled = Outcome::Vetoed; return; }
            }
            const bool accepted = a->hooks.preflight();
            if (!CanContinue(a)) return;
            if (!accepted) { a->cancelled = Outcome::Vetoed; return; }
            a->applied = true;
            const bool applied = OSF_PROFILE_CALL("Prep.Phase.Apply", a->hooks.apply());
            if (!CanContinue(a)) return;
            if (!applied) { a->cancelled = Outcome::Failed; return; }
            a->phase = Phase::Ready;
        }
        const auto ready = OSF_PROFILE_CALL("Prep.Phase.Ready", a->hooks.ready());
        if (!CanContinue(a) || ready == Decision::Pending) return;
        if (ready != Decision::Approve) { a->cancelled = Outcome::Failed; return; }
        bool pending = false;
        for (const auto& entry : a->providers) {
            a->context.provider = entry.token;
            const auto decision = OSF_PROFILE_CALL("Prep.Provider.Ready", entry.provider.invoke(a->context, Phase::Ready));
            a->context.provider = 0;
            if (!CanContinue(a)) return;
            if (decision == Decision::Pending) pending = true;
            else if (decision != Decision::Approve) { a->cancelled = Outcome::Failed; return; }
        }
        if (pending) return;

        a->phase = Phase::Commit;
        const bool reconciled = !a->hooks.beforeCommit || a->hooks.beforeCommit();
        if (!CanContinue(a)) return;
        if (!reconciled) { a->cancelled = Outcome::Failed; return; }
        for (const auto& entry : a->providers) {
            ++a->commitPrefix; // even a refusing or throwing callback gets its release
            if (!entry.provider.commit) continue;
            a->context.provider = entry.token;
            const bool approved = OSF_PROFILE_CALL("Prep.Provider.Commit", entry.provider.commit(a->context));
            a->context.provider = 0;
            if (!CanContinue(a)) return;
            if (!approved) { a->cancelled = Outcome::Failed; return; }
        }
        const bool current = !a->hooks.checkCommit || a->hooks.checkCommit();
        if (!CanContinue(a)) return;
        if (!current) { a->cancelled = Outcome::Failed; return; }
        // A publication which starts on time may finish after the deadline.
        const bool committed = a->hooks.commit();
        if (Valid(a)) Finish(a, committed ? Outcome::Committed : Outcome::Failed);
    }
    void Coordinator::Pump(const std::shared_ptr<Attempt>& a)
    {
        OSF_PROFILE_SCOPE("Prep.Coordinator.Pump");
        a->pumping = true;
        try { Advance(a); } catch (...) { a->cancelled = Outcome::Failed; }
        a->context.provider = 0;
        a->pumping = false;
        if (Contains(a->context.attempt) && a->cancelled) Finish(a, *a->cancelled);
    }
    void Coordinator::Tick()
    {
        OSF_PROFILE_SCOPE("Prep.Coordinator.Tick");
        if (_ticking) return;
        _ticking = true;
		struct Guard
		{
			bool& flag;
			~Guard() { flag = false; }
		} guard{ _ticking };
		std::vector<std::shared_ptr<Attempt>> batch;
        for (const auto& [id, a] : _attempts) batch.push_back(a);
        for (const auto& a : batch) if (Contains(a->context.attempt)) Pump(a);
    }
}
