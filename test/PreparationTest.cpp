#include "Check.h"
#include "Preparation/Coordinator.h"
#include "Scene/PreparationPolicy.h"
#include "Scene/TransitionCover.h"
#include <stdexcept>
using namespace OSF::Preparation;

namespace
{
	void CheckPreflightDeadline()
	{
		std::uint64_t now = 100;
		Coordinator coordinator{ [&] { return now; } };
		int plans = 0, preflights = 0, writes = 0, providerFinishes = 0, hostFinishes = 0;
		coordinator.Register({ 0, 50,
			[&](const Context&, Phase phase) {
				CHECK(phase == Phase::Plan);
				++plans;
				return Decision::Approve;
			},
			[&](const Context&, Outcome outcome) {
				CHECK(outcome == Outcome::TimedOut);
				++providerFinishes;
			} });
		Hooks hooks;
		hooks.valid = [] { return true; };
		hooks.preflight = [&] { ++preflights; now += 150; return true; };
		hooks.apply = hooks.commit = [&] { ++writes; return true; };
		hooks.ready = [] { return Decision::Approve; };
		hooks.finish = [&](Outcome outcome, bool applied) {
			CHECK(outcome == Outcome::TimedOut && !applied);
			++hostFinishes;
		};
		for (int scene : { 1, 2 }) {
			Context ctx;
			ctx.scene = scene;
			ctx.actors = { 14 };
			CHECK(coordinator.Begin(ctx, hooks));
		}
		coordinator.Tick();
		CHECK(plans == 1 && preflights == 1 && writes == 0);
		CHECK(providerFinishes == 1 && hostFinishes == 2 && !coordinator.PendingCount());
	}

	void CheckPublicationDeadline(bool expireBeforeCommit)
	{
		std::uint64_t now = 100;
		Coordinator coordinator{ [&] { return now; } };
		const auto expected = expireBeforeCommit ? Outcome::TimedOut : Outcome::Committed;
		int leases = 0, releases = 0, commits = 0, finishes = 0;
		Token provider{};
		provider = coordinator.Register({ 0, 50,
			[](const Context&, Phase) { return Decision::Approve; },
			[&](const Context&, Outcome outcome) { CHECK(outcome == expected && leases == 0); },
			[&](const Context&) { ++leases; return true; },
			[&](const Context&) { --leases; ++releases; } });
		Hooks hooks;
		hooks.valid = hooks.preflight = hooks.apply = [] { return true; };
		hooks.ready = [] { return Decision::Approve; };
		hooks.checkCommit = [&] {
			CHECK(leases == 1);
			now = expireBeforeCommit ? 150 : 149;
			return true;
		};
		hooks.commit = [&] {
			++commits;
			now = 151;
			return true;
		};
		hooks.finish = [&](Outcome outcome, bool applied) {
			CHECK(outcome == expected && applied && !leases);
			++finishes;
		};
		Context ctx;
		ctx.scene = 1;
		ctx.actors = { 14 };
		CHECK(coordinator.Begin(ctx, hooks));
		coordinator.Tick();
		CHECK(commits == (expireBeforeCommit ? 0 : 1));
		CHECK(finishes == 1 && releases == 1 && !coordinator.PendingCount());
	}
}

int main()
{
	CheckPreflightDeadline();
	CheckPublicationDeadline(true);
	CheckPublicationDeadline(false);
	// A one-shot automatic boundary cannot be replayed after a refusal. Exercise
	// both coordinator failure paths using the same resume policy as the runtime.
	for (auto kind : { Kind::Transition })
	for (auto origin : { OSF::Scene::TransitionOrigin::Caller, OSF::Scene::TransitionOrigin::ManualEdge, OSF::Scene::TransitionOrigin::TimedCue,
	         OSF::Scene::TransitionOrigin::PlaybackCompletion }) {
		for (bool timeout : { false, true }) {
			std::uint64_t now = 0;
			Coordinator c{ [&] { return now; } };
			bool resumed = false, terminated = false;
			int writes = 0;
			c.Register({ 0, 10, [&](const Context&, Phase) { if (timeout) now = 10; return Decision::Veto; },
				[](const Context&, Outcome) {} });
			Context ctx; ctx.scene = 1; ctx.kind = kind; ctx.actors = { 14 };
			c.Begin(ctx, { [] { return true; }, [] { return true; }, [&] { ++writes; return true; },
				[] { return Decision::Approve; }, [&] { ++writes; return true; },
				[&](Outcome outcome, bool applied) {
					CHECK(outcome == (timeout ? Outcome::TimedOut : Outcome::Vetoed));
					resumed = OSF::Scene::MayResumePreparedSource(ctx.kind,
						OSF::Scene::IsAutomaticTransition(origin), false, applied, false);
					terminated = !resumed;
				} });
			c.Tick();
			if (timeout) { now = 10; c.Tick(); }
			CHECK(!writes && !c.PendingCount());
			CHECK(resumed == (!OSF::Scene::IsAutomaticTransition(origin)));
			CHECK(terminated == (OSF::Scene::IsAutomaticTransition(origin)));
		}
	}
    {
        OSF::Scene::TransitionCover cover{.started=1000};
        CHECK(!cover.PreparationReady(1299));
        CHECK(cover.PreparationReady(1300));
        CHECK(!cover.CanReveal(true));
        cover.Committed();
        CHECK(!cover.CanReveal(false)); // elapsed time alone never proves a stamped pose
        CHECK(cover.CanReveal(true)); // clip time need not advance
        CHECK(!cover.Expired(5999) && cover.Expired(6000));
        cover.Revealing(5500);
        CHECK(!cover.Finished(5999) && cover.Finished(6000));
        OSF::Scene::TransitionCover delayed{.started=1000};
        CHECK(!delayed.PreparationReady(6000)); // stalled frame cannot start a late handoff
    }
    // Frame time moves only on Advance, and a stalled frame counts at most one clamp step.
    {
        std::uint64_t raw = 1000;
        OSF::Util::FrameTime clock{ 100, [&] { return raw; } };
        clock.Advance();
        CHECK(clock.Now() == 0 && clock.ActiveNow() == 0);
        raw = 1016; CHECK(clock.Now() == 0); // reads within a frame agree
        clock.Advance(); CHECK(clock.Now() == 16);
        raw = 7016; clock.Advance(); CHECK(clock.Now() == 116); // six-second focus loss
        raw = 7000; clock.Advance(); CHECK(clock.Now() == 116); // never runs backwards
        raw = 7050; clock.Advance(); CHECK(clock.Now() == 150 && clock.ActiveNow() == 150);
    }
    // A save window, however many frames it spans, does not count against a pending attempt,
    // while plain frame time (the save-window bound) keeps running.
    {
        std::uint64_t raw = 1000;
        OSF::Util::FrameTime clock{ 100, [&] { return raw; } };
        clock.Advance();
        Coordinator c{ [&] { return clock.ActiveNow(); } };
        Outcome got = Outcome::Committed;
        c.Register({ 0, 100, [](const Context&, Phase phase) { return phase == Phase::Ready ? Decision::Pending : Decision::Approve; },
            [](const Context&, Outcome) {} });
        Context ctx; ctx.scene = 1; ctx.actors = { 14 };
        c.Begin(ctx, { [] { return true; }, [] { return true; }, [] { return true; },
            [] { return Decision::Approve; }, [] { return true; }, [&](Outcome outcome, bool) { got = outcome; } });
        c.Tick();
        raw += 50; clock.Advance();
        clock.SetSuspended(true);
        for (int frame = 0; frame < 300; ++frame) { raw += 16; clock.Advance(); CHECK(clock.ActiveNow() == 50); }
        CHECK(clock.Now() == 50 + 300 * 16);
        clock.SetSuspended(false);
        raw += 16; clock.Advance(); c.Tick();
        CHECK(c.PendingCount() == 1 && clock.ActiveNow() == 66);
        raw += 50; clock.Advance(); c.Tick();
        CHECK(!c.PendingCount() && got == Outcome::TimedOut);
    }
    for (auto kind : {Kind::Start, Kind::Transition, Kind::Stage, Kind::Refresh}) {
        Coordinator c{ [] { return 0; } }; std::vector<int> calls; int polls=0; Outcome result=Outcome::Failed;
        auto provider=c.Register({0,5000,
            [&](const Context& ctx, Phase phase) {
                CHECK(ctx.kind==kind && ctx.actors==std::vector<std::uint32_t>{14});
                calls.push_back(static_cast<int>(phase));
                if (phase==Phase::Ready && ++polls==1) return Decision::Pending;
                return Decision::Approve;
            }, [&](const Context&, Outcome o) { result=o; calls.push_back(8); }});
        CHECK(provider);
        Context ctx; ctx.scene=1; ctx.kind=kind; ctx.actors={14}; ctx.toNode="next";
        Hooks h{[]{return true;}, [&]{calls.push_back(4);return true;}, [&]{calls.push_back(5);return true;},
            []{return Decision::Approve;}, [&]{calls.push_back(6);return true;}, [&](Outcome o,bool applied){CHECK(applied && o==result);calls.push_back(9);}};
        auto a=c.Begin(ctx,h); CHECK(a); CHECK(!c.Begin(ctx,h));
        ctx.toNode="changed"; c.Tick();
        CHECK(c.Contains(a) && calls==std::vector<int>({0,4,5,1}));
        c.Tick();
        CHECK(!c.Contains(a) && result==Outcome::Committed && calls==std::vector<int>({0,4,5,1,1,6,8,9}));
    }
    for (auto outcome : {Outcome::Vetoed,Outcome::TimedOut,Outcome::OwnerWithdrawn,Outcome::Cancelled,Outcome::WorldReset}) {
        std::uint64_t now = 0;
        Coordinator c{ [&] { return now; } }; int writes=0, finishes=0; Outcome got=Outcome::Committed;
        auto provider=c.Register({0,10,[&](const Context&,Phase phase) { return outcome==Outcome::Vetoed ? Decision::Veto : phase==Phase::Plan ? Decision::Approve : Decision::Pending; },
            [&](const Context&,Outcome o){++finishes;got=o;}});
        Context ctx;ctx.scene=2;ctx.actors={1};
        auto a=c.Begin(ctx,{[]{return true;},[]{return true;},[&]{++writes;return true;},[]{return Decision::Approve;},
            [&]{++writes;return true;},[&](Outcome o,bool applied){CHECK(applied == (outcome!=Outcome::Vetoed));got=o;}});
        c.Tick();
        if (outcome == Outcome::TimedOut) { now = 10; c.Tick(); }
        if(outcome==Outcome::OwnerWithdrawn)CHECK(c.Unregister(provider));
        if(outcome==Outcome::Cancelled)CHECK(c.Cancel(a));
        if(outcome==Outcome::WorldReset)c.Reset();
        CHECK(!c.Contains(a) && writes==(outcome!=Outcome::Vetoed) && finishes==1 && got==outcome);
    }
    {
        Coordinator c{ [] { return 0; } };Token a=0;int committed=0,finished=0;
        c.Register({0,100,[&](const Context&,Phase p) { if(p==Phase::Ready)c.Cancel(a);return Decision::Approve; },
            [&](const Context&,Outcome o){CHECK(o==Outcome::Cancelled);++finished;}});
        Context ctx;ctx.scene=1;ctx.actors={1};
        a=c.Begin(ctx,{[]{return true;},[]{return true;},[]{return true;},[]{return Decision::Approve;},
            [&]{++committed;return true;},[&](Outcome,bool applied){CHECK(applied);++finished;}});
        c.Tick();CHECK(!committed && finished==2 && !c.Contains(a));
    }
    {
        Coordinator c{ [] { return 0; } };bool live=true;int commit=0;
        c.Register({0,100,[&](const Context&,Phase p){if(p==Phase::Ready)live=false;return Decision::Approve;},
            [](const Context&,Outcome o){CHECK(o==Outcome::Cancelled);}});
        Context ctx;ctx.scene=1;ctx.actors={1};
        c.Begin(ctx,{[&]{return live;},[]{return true;},[]{return true;},[]{return Decision::Approve;},
            [&]{++commit;return true;},[](Outcome,bool){}});
        c.Tick();CHECK(!commit && c.PendingCount()==0);
    }
    for (bool throws : {false,true}) {
        Coordinator c{ [] { return 0; } }; int finish=0; bool applied=false;
        Context ctx;ctx.scene=1;ctx.actors={1};
        c.Begin(ctx,{[]{return true;},[]{return true;},[]{return true;},[]{return Decision::Approve;},
            [&]() -> bool {if(throws)throw std::runtime_error("playback failure");return false;},
            [&](Outcome o,bool mutated){CHECK(o==Outcome::Failed);applied=mutated;++finish;}});
        c.Tick();CHECK(finish==1 && applied && c.PendingCount()==0);
    }
    {
        Coordinator c{ [] { return 0; } };std::vector<int> order;
        for (int priority : {2,1,1})
            c.Register({priority,100,[&,priority](const Context&,Phase p){if(p==Phase::Plan)order.push_back(priority);return Decision::Approve;},
                [](const Context&,Outcome){}});
        Context ctx;ctx.scene=1;ctx.actors={1};
        c.Begin(ctx,{[]{return true;},[]{return true;},[]{return true;},[]{return Decision::Approve;},[]{return true;},[](Outcome,bool){}});
        c.Tick();CHECK(order==std::vector<int>({1,1,2}));
    }

	// A reset in one callback changes all later finalizers to WorldReset; no commit follows.
	for (auto resetPhase : { Phase::Plan, Phase::Ready }) {
		Coordinator c{ [] { return 0; } };
		bool        live = true;
		int         commit = 0;
		Outcome     result = Outcome::Failed;
		c.Register({ 0, 100,
			[&](const Context& ctx, Phase phase) {
				CHECK(c.CurrentProvider(ctx.attempt, phase).has_value());
				CHECK(c.Providers(ctx.attempt).size() == 1);
				if (phase == resetPhase)
					live = false;
				return Decision::Approve;
			},
			[&](const Context&, Outcome outcome) { CHECK(outcome == Outcome::WorldReset); } });
		Context ctx;
		ctx.scene = 1;
		ctx.actors = { 1 };
		Hooks h{ [&] { return live; }, [] { return true; }, [] { return true; }, [] { return Decision::Approve; },
			[&] {
				++commit;
				return true;
			},
			[&](Outcome o, bool) { result = o; }, [] { return Outcome::WorldReset; } };
		auto  id = c.Begin(ctx, h);
		c.Tick();
		CHECK(result == Outcome::WorldReset && !commit && !c.CurrentProvider(id) && c.Providers(id).empty());
	}
	{
		Coordinator          c{ [] { return 0; } };
		bool                 live = true;
		std::vector<Outcome> results;
		c.Register({ 0, 100, [](const Context&, Phase) { return Decision::Approve; }, [&](const Context&, Outcome o) { results.push_back(o); } });
		c.Register({ 1, 100, [](const Context&, Phase) { return Decision::Approve; },
			[&](const Context&, Outcome o) {
				results.push_back(o);
				live = false;
			} });
		Context ctx;
		ctx.scene = 1;
		ctx.actors = { 1 };
		c.Begin(ctx, { [&] { return live; }, [] { return true; }, [] { return true; }, [] { return Decision::Approve; }, [] { return true; }, [&](Outcome o, bool) { results.push_back(o); }, [] { return Outcome::WorldReset; } });
		c.Tick();
		CHECK(results == std::vector<Outcome>({ Outcome::Committed, Outcome::WorldReset, Outcome::WorldReset }));
	}
	{
		Coordinator c{ [] { return 0; } };
		Token       provider = 0;
		int         commits = 0, finishes = 0;
		provider = c.Register({ 0, 100,
			[&](const Context&, Phase p) {
				if (p == Phase::Ready)
					CHECK(c.Unregister(provider));
				return Decision::Approve;
			},
			[&](const Context&, Outcome o) {
				CHECK(o == Outcome::OwnerWithdrawn);
				++finishes;
			} });
		Context ctx;
		ctx.scene = 1;
		ctx.actors = { 1 };
		c.Begin(ctx,
			{ [] { return true; }, [] { return true; }, [] { return true; }, [] { return Decision::Approve; },
				[&] {
					++commits;
					return true;
				},
				[](Outcome o, bool applied) { CHECK(o == Outcome::OwnerWithdrawn && applied); } });
		c.Tick();
		CHECK(!commits && finishes == 1 && !c.PendingCount());
	}
	{
		Coordinator c{ [] { return 0; } };
		int         commits = 0;
		Context     first;
		first.scene = 1;
		first.actors = { 1 };
		auto second = first;
		second.scene = 2;
		Hooks h{ [] { return true; }, [] { return true; }, [] { return true; }, [] { return Decision::Approve; },
			[&] {
				++commits;
				return true;
			},
			[](Outcome, bool) {} };
		auto  outer = h;
		outer.finish = [&](Outcome, bool) {
			CHECK(c.Begin(second, h));
			c.Tick();
			CHECK(commits == 1);
		};
		c.Begin(first, outer);
		c.Tick();
		CHECK(commits == 1 && c.PendingCount() == 1);
		c.Tick();
		CHECK(commits == 2 && !c.PendingCount());
		CHECK(!c.Register({ 0, 5001, [](const Context&, Phase) { return Decision::Approve; }, [](const Context&, Outcome) {} }));
	}

    // Final validation is a barrier for all four entry paths. The production coordinator
    // must never publish after a later provider, reconciliation, or guard changes state.
    for (auto kind : {Kind::Start,Kind::Transition,Kind::Stage,Kind::Refresh}) for (int fault=0;fault<13;++fault) {
        Coordinator c{ [] { return 0; } }; Token provider{}; int revision=1, validated{}, leases{}, commits{}, releases{}, finishes{};
        Outcome result=Outcome::Committed; std::vector<int> order;
        provider=c.Register({100,5000,[&](const Context&,Phase phase) {
            if (phase == Phase::Ready) validated=revision;
            return Decision::Approve;
        },[&](const Context&,Outcome){CHECK(!leases);++finishes;order.push_back(5);},
        [&](const Context& ctx) {
            CHECK(ctx.provider == provider && c.CurrentProvider(ctx.attempt,Phase::Commit)==provider);
            ++leases; order.push_back(1);
            if(fault==3) ++revision;
            if(fault==4) return false;
            if(fault==5) throw std::runtime_error("commit check");
            if(fault==6) c.Cancel(ctx.attempt);
            if(fault==7) c.Reset();
            if(fault==8) c.Unregister(provider);
            return revision==validated;
        },[&](const Context&){--leases;++releases;order.push_back(4);}});
        c.Register({200,5000,[&](const Context&,Phase phase) {
            if(phase==Phase::Ready && fault==1) ++revision;
            return Decision::Approve;
        },[&](const Context&,Outcome){CHECK(!leases);++finishes;},
        [&](const Context&){++leases;order.push_back(2);if(fault==12)++revision;return fault!=11;},
        [&](const Context&){--leases;++releases;order.push_back(3);}});
        Context ctx;ctx.scene=1;ctx.actors={20};ctx.kind=kind;
        Hooks h{[]{return true;},[]{return true;},[]{return true;},[]{return Decision::Approve;},
            [&]{CHECK(leases==2);++commits;if(fault==10)throw std::runtime_error("commit");return fault!=9;},
            [&](Outcome o,bool applied){CHECK(applied && !leases && finishes==2);result=o;}};
        h.beforeCommit=[&]{CHECK(!leases);if(fault==2)++revision;return true;};
        h.checkCommit=[&]{CHECK(leases==2);return revision==validated;};
        const auto id=c.Begin(ctx,h);c.Tick();
        CHECK(!c.Contains(id) && !leases && finishes==2);
        CHECK((result==Outcome::Committed)==(fault==0));
        CHECK(commits==((fault==0 || fault==9 || fault==10)?1:0));
        CHECK(releases==((fault==0 || fault>=9)?2:1));
        if(releases==2) CHECK(order==std::vector<int>({1,2,3,4,5}));
        else CHECK(order==std::vector<int>({1,4,5}));
        if(fault==6) CHECK(result==Outcome::Cancelled);
        if(fault==7) CHECK(result==Outcome::WorldReset);
        if(fault==8) CHECK(result==Outcome::OwnerWithdrawn);
    }
	// All approvals must come from one drain; an early approval can become pending.
	{
		Coordinator c{[]{return 0;}};
		int drain=0, polls=0, commits=0;
		for (int provider : {1,2})
			c.Register({provider,100,[&,provider](const Context&,Phase phase) {
				if (phase==Phase::Plan) return Decision::Approve;
				++polls;
				return drain==provider ? Decision::Pending : Decision::Approve;
			}, [](const Context&,Outcome){}});
		Context ctx; ctx.scene=1; ctx.actors={1};
		c.Begin(ctx,{[]{return true;},[]{return true;},[]{return true;},[]{return Decision::Approve;},
			[&]{++commits;return true;},[](Outcome,bool){}});
		for (drain=1;drain<=3;++drain) {
			c.Tick();
			CHECK(commits==(drain==3) && polls==2*drain);
		}
	}
	// Refresh resumes untouched source on preflight refusal, and terminates conservatively once applied or cancelled.
	{
		CHECK(OSF::Scene::MayResumePreparedSource(Kind::Refresh, false, false, false, false));
		CHECK(!OSF::Scene::MayResumePreparedSource(Kind::Refresh, false, false, true, false));
		CHECK(!OSF::Scene::MayResumePreparedSource(Kind::Refresh, false, true, false, false));
	}
	// Pending stop latch preserves first explicit cause, escalates Interrupted, and consumes once.
	{
		enum class Cause { Completed = 0, Cancelled = 1, Interrupted = 2 };
		OSF::Scene::PendingStopLatch<Cause> latch;
		Cause out = Cause::Cancelled;
		CHECK(!latch.Consume(out));
		latch.Latch(Cause::Completed, Cause::Interrupted);
		latch.Latch(Cause::Cancelled, Cause::Interrupted); // earlier explicit Completed is not downgraded
		CHECK(latch.pending && latch.cause == Cause::Completed);
		latch.Latch(Cause::Interrupted, Cause::Interrupted); // emergency Interrupted escalates
		CHECK(latch.Consume(out) && out == Cause::Interrupted && !latch.pending);
		CHECK(!latch.Consume(out));

		std::optional<Cause> slot;
		OSF::Scene::RecordStopCause(slot, Cause::Completed, Cause::Interrupted);
		OSF::Scene::RecordStopCause(slot, Cause::Cancelled, Cause::Interrupted);
		CHECK(slot && *slot == Cause::Completed);
		OSF::Scene::RecordStopCause(slot, Cause::Interrupted, Cause::Interrupted);
		CHECK(slot && *slot == Cause::Interrupted);
	}
	return OSF::Test::Finish("preparation");
}
