#pragma once

#include "Util/MonotonicClock.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace OSF::Preparation
{
    using Token = std::uint64_t;
    enum class Kind : std::uint32_t { Start, Transition, Stage };
    enum class Origin : std::uint32_t { Caller, ManualEdge, TimedCue, PlaybackCompletion };
    enum class Phase : std::uint32_t { Plan, Ready, Commit };
    enum class Decision : std::uint32_t { Approve, Pending, Veto };
    enum class Outcome : std::uint32_t { Committed, Vetoed, Failed, Cancelled, TimedOut, OwnerWithdrawn, WorldReset };
    struct Context {
        Token attempt{}, provider{};
        std::int32_t scene{};
        Kind kind{};
        Origin origin{};
        bool covered{};
        std::string fromNode, toNode;
        std::int32_t fromStage{-1}, toStage{-1};
        std::vector<std::uint32_t> actors;
    };
    struct Provider {
        std::int32_t order{};
        std::uint32_t timeoutMs{5000};
        std::function<Decision(const Context&, Phase)> invoke;
        std::function<void(const Context&, Outcome)> finish;
        std::function<bool(const Context&)> commit;
        std::function<void(const Context&)> release;
    };
    struct Hooks {
        std::function<bool()> valid; // identity/generation check after every external callback
        std::function<bool()> preflight; // all collected plans, before any mutation
        std::function<bool()> apply;
        std::function<Decision()> ready;
        std::function<bool()> commit;
        std::function<void(Outcome, bool)> finish; // bool: application began, so rollback may be needed
		std::function<Outcome()>           invalidReason;  // optional: distinguish world reset from ordinary cancellation
        std::function<bool()> beforeCommit; // final reconciliation, before guard acquisition
        std::function<bool()> checkCommit; // memory-only check after every guard acquired
	};

    // Serial frame-drain coordinator. Callbacks run without internal locks and may cancel,
    // reset, unregister, or enqueue other attempts. Tick never recursively pumps new work.
    class Coordinator {
    public:
        explicit Coordinator(std::function<std::uint64_t()> nowMs = Util::MonotonicMs) : _nowMs(std::move(nowMs)) {}
        Token Register(Provider provider);
        bool Unregister(Token provider);
        Token Begin(Context context, Hooks hooks);
        void Tick();
        bool Cancel(Token attempt, Outcome reason = Outcome::Cancelled);
        void Reset();
        // Time during which the owner did not tick (a save window) is handed back to every pending attempt.
        void Extend(std::uint64_t ms) { for (auto& [id, a] : _attempts) a->deadline += ms; }
        bool Contains(Token attempt) const { return _attempts.contains(attempt); }
        std::size_t PendingCount() const { return _attempts.size(); }
		std::optional<Token> CurrentProvider(Token attempt, std::optional<Phase> phase = {}) const;
		std::vector<Token>   Providers(Token attempt) const;

	private:
        struct Entry { Token token; Provider provider; };
        struct Attempt {
            Context context;
            Hooks hooks;
            std::vector<Entry> providers;
            std::size_t entered{}, commitPrefix{};
            Phase phase{Phase::Plan};
            std::uint64_t deadline{};
            std::optional<Outcome> cancelled;
            bool applied{}, pumping{}, finishing{};
        };
        Token Next();
        // nullopt while the owner still recognizes the attempt; otherwise the outcome to report.
        static std::optional<Outcome> Invalidated(const Attempt&);
        bool Valid(const std::shared_ptr<Attempt>&);
        bool CanContinue(const std::shared_ptr<Attempt>&);
        void Advance(const std::shared_ptr<Attempt>&);
        void Pump(const std::shared_ptr<Attempt>&);
        void Finish(const std::shared_ptr<Attempt>&, Outcome);
        std::function<std::uint64_t()> _nowMs;
        Token _next{1};
        bool _ticking{}, _resetting{};
        std::map<Token, Provider> _providers;
        std::map<Token, std::shared_ptr<Attempt>> _attempts;
    };
}
