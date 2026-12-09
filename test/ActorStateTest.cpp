#include "ActorState/Store.h"
#include "API/ActorStateAPI.h"
#include "Check.h"
#include "Preparation/Coordinator.h"
#include "Preparation/EquipmentPlan.h"

#include <algorithm>
#include <array>
#include <map>
using namespace OSF::ActorState;

struct Fake final : Backend {
	std::map<Actor, std::vector<Item>> actors;
	std::map<Object, Item> forms{{1,{1,0,1}},{2,{2,0,1}},{3,{3,0,2}},{4,{4,0,4}}};
	int writes{}, failWrite{-1};
	bool unavailable{};
	int loseReadAfterWrite{-1};
	std::optional<std::vector<Item>> Read(Actor a) override { if (unavailable) return {}; return actors[a]; }
	std::optional<Item> Describe(Object o) override { if (!forms.contains(o)) return {}; return forms[o]; }
	Item& Get(Actor a, Object o) {
		auto& items = actors[a];
		auto it = std::find_if(items.begin(),items.end(),[&](auto& i){return i.object==o;});
		if (it == items.end()) { items.push_back(forms.at(o)); return items.back(); }
		return *it;
	}
	bool SetWorn(Actor a,Object o,bool worn) override {
		++writes; if (writes == loseReadAfterWrite) unavailable = true; if (writes == failWrite) return false;
		Get(a,o).worn = worn; return true;
	}
	bool Add(Actor a,Object o) override { ++writes; if (writes == loseReadAfterWrite) unavailable = true; if (writes == failWrite) return false; ++Get(a,o).count; return true; }
	bool Remove(Actor a,Object o) override { ++writes; if (writes == loseReadAfterWrite) unavailable = true; if (writes == failWrite) return false; --Get(a,o).count; return true; }
	void Seed(Actor a,Object o,bool worn=true) { Get(a,o).count=1; Get(a,o).worn=worn; }
};
Request Equip(Object o, std::uint32_t group=1) { return {10,o,Operation::Equip,group,true}; }
Request Hide(Object o, std::uint32_t group=2) { return {10,o,Operation::HideOptional,group,false}; }
Request Preserve(Object o) { return {10,o,Operation::Preserve,3,false}; }

int main()
{
	{
		Fake f;
		Store store(f);
		auto state = store.InspectEquipment(10,1);
		CHECK(state && state->item.slots == 1 && !state->item.count && !state->item.worn);
		f.Seed(10,1); f.Seed(10,2); f.Seed(10,3);
		state = store.InspectEquipment(10,1);
		CHECK(state && state->item.worn && state->conflictingWornSlots == 1);
		f.Get(10,2).skin = true;
		CHECK(store.InspectEquipment(10,1)->conflictingWornSlots == 0);
		f.Get(10,2).skin = false; f.Get(10,2).worn = false;
		CHECK(store.InspectEquipment(10,1)->conflictingWornSlots == 0);
		CHECK(f.writes == 0);
		f.unavailable = true;
		CHECK(!store.InspectEquipment(10,1));
		CHECK(!store.InspectEquipment(10,999) && !store.InspectEquipment(0,1));
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto scene=s.CreateScope(42), device=s.CreateScope(100);
		auto body=s.Acquire(scene,Equip(2)); CHECK(body);
		CHECK(!f.Get(10,1).worn && f.Get(10,2).worn);
		auto belt=s.Acquire(device,Equip(3)); CHECK(belt);
		CHECK(s.CloseSession(42)==Status::Ok);
		CHECK(f.Get(10,1).worn && !f.Get(10,2).count && f.Get(10,3).worn);
		CHECK(s.HasScope(device) && !s.HasScope(scene));
		CHECK(s.CloseScope(device)==Status::Ok && !f.Get(10,3).count);
		CHECK(s.PendingActorCount()==0);
	}
	{
		Fake f; Store s(f);
		auto a=s.CreateScope(1), b=s.CreateScope(100);
		auto x=s.Acquire(a,Equip(2)), y=s.Acquire(b,Equip(2)); CHECK(x && y);
		CHECK(f.Get(10,2).count==1);
		CHECK(s.Release(a,y.handle)==Status::Invalid);
		CHECK(s.CloseScope(a)==Status::Ok && f.Get(10,2).worn);
		CHECK(s.Release(b,y.handle)==Status::Ok && !f.Get(10,2).count);
		CHECK(s.Release(b,y.handle)==Status::Invalid);
	}
	for (bool worn : {false,true}) {
		Fake f; f.Seed(10,2,worn); Store s(f);
		auto a=s.CreateScope(1);
		CHECK(s.Acquire(a,Equip(2)));
		CHECK(s.CloseScope(a)==Status::Ok);
		CHECK(f.Get(10,2).count==1 && f.Get(10,2).worn==worn);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto a=s.CreateScope(1), b=s.CreateScope(100);
		CHECK(s.Acquire(a,Hide(1)));
		CHECK(s.Acquire(b,Preserve(1)));
		CHECK(f.Get(10,1).worn);
		CHECK(s.Acquire(a,{10,1,Operation::Hide,4}).status==Status::Conflict);
		CHECK(s.ReleaseGroup(a,2)==Status::Ok && f.Get(10,1).worn);
		CHECK(s.CloseScope(a)==Status::Ok && f.Get(10,1).worn);
		CHECK(s.CloseScope(b)==Status::Ok && f.Get(10,1).worn);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto a=s.CreateScope(1), b=s.CreateScope(2);
		CHECK(s.Acquire(a,Hide(1))); CHECK(s.Acquire(b,Hide(1)));
		CHECK(s.CloseScope(a)==Status::Ok && !f.Get(10,1).worn);
		CHECK(s.CloseScope(b)==Status::Ok && f.Get(10,1).worn);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto a=s.CreateScope(1), b=s.CreateScope(100);
		CHECK(s.Acquire(a,Equip(2)));
		auto before=f.writes;
		CHECK(s.Acquire(b,Equip(1)).status==Status::Conflict && f.writes==before);
		CHECK(s.Acquire(a,Equip(1),true));
		CHECK(!f.Get(10,2).count && f.Get(10,1).worn);
		CHECK(s.CloseScope(a)==Status::Ok && f.Get(10,1).worn);
	}
	{
		Fake f; Store s(f);
		auto a=s.CreateScope(1);
		auto x=s.Acquire(a,Equip(2));
		auto before=f.writes;
		auto again=s.Acquire(a,Equip(2)); CHECK(again.handle==x.handle && f.writes==before && s.ClaimCount()==1);
		CHECK(s.Acquire(a,Equip(3,9)));
		CHECK(s.ReleaseGroup(a,1)==Status::Ok && !f.Get(10,2).count && f.Get(10,3).worn);
		CHECK(s.CloseScope(a)==Status::Ok && !f.Get(10,3).count);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto a=s.CreateScope(1), b=s.CreateScope(100);
		CHECK(s.Acquire(a,Hide(1))); CHECK(s.Acquire(a,Equip(2))); CHECK(s.Acquire(b,Equip(3)));
		CHECK(s.SetSaveWindow(true)==Status::Ok);
		CHECK(f.Get(10,1).worn && !f.Get(10,2).count && !f.Get(10,3).worn);
		CHECK(s.Acquire(a,Equip(4)).status==Status::Unavailable);
		CHECK(s.SetSaveWindow(false)==Status::Ok);
		CHECK(!f.Get(10,1).worn && f.Get(10,2).worn && f.Get(10,3).worn);
		CHECK(s.SetSaveWindow(true)==Status::Ok);
		CHECK(s.CloseScope(a)==Status::Ok);
		CHECK(s.SetSaveWindow(false)==Status::Ok && !f.Get(10,2).count && f.Get(10,1).worn);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto a=s.CreateScope(1);
		CHECK(s.Acquire(a,Hide(1)));
		f.Seed(10,2); // unregistered device equipped while the original apparel is hidden
		CHECK(s.CloseScope(a)==Status::Ok);
		CHECK(f.Get(10,2).worn && !f.Get(10,1).worn);
	}
	{
		Fake f; Store s(f);
		auto a=s.CreateScope(1);
		CHECK(s.Acquire(a,Equip(2)));
		f.Get(10,2).count=2; // ambiguous third-party inventory mutation: don't destroy its copy
		CHECK(s.CloseScope(a)==Status::Ok && f.Get(10,2).count==2);
		CHECK(s.ExternalChanges()==1);
	}
	for (int fail : {1,2,3}) {
		Fake f; f.Seed(10,1); f.failWrite=fail; Store s(f);
		auto a=s.CreateScope(1);
		CHECK(!s.Acquire(a,Equip(2)));
		CHECK(s.ClaimCount()==0);
		CHECK(s.CloseScope(a)==Status::Ok);
		CHECK(f.Get(10,1).worn && !f.Get(10,2).count);
	}
	{
		Fake f; Store s(f);
		auto a=s.CreateScope(1); auto x=s.Acquire(a,Equip(2)); CHECK(x);
		f.unavailable=true;
		CHECK(s.CloseScope(a)==Status::Unavailable && s.PendingActorCount()==1);
		f.unavailable=false;
		CHECK(s.Reconcile(10)==Status::Ok && !f.Get(10,2).count);
	}
	{
		Fake f; Store s(f);
		auto a=s.CreateScope(100); auto x=s.Acquire(a,Equip(2)); CHECK(x);
		auto before=f.writes;
		s.Reset();
		auto b=s.CreateScope(100);
		CHECK(b!=a && s.Release(b,x.handle)==Status::Invalid);
		CHECK(s.ClaimCount()==0 && s.PendingActorCount()==0 && f.writes==before);
		CHECK(!s.CreateScope(0));
		CHECK(s.Acquire(b,{10,4,Operation::Preserve}).status==Status::Missing);
	}
	// First change succeeds; the second loses inventory readback mid-write.
	// Termination must recover both actors, including the one with no surviving claim.
	{
		Fake f; f.Seed(10,1); f.Seed(11,1); Store store(f);
		const auto scene = store.CreateScope(42);
		CHECK(store.Acquire(scene, {11,1,Operation::Equip,1}));
		f.loseReadAfterWrite = f.writes + 4;
		CHECK(store.ApplyPlan({{scene, Equip(2)}, {scene,{11,2,Operation::Equip,1,true},false,true}}) != Status::Ok);
		f.unavailable = false;
		CHECK(store.CloseSession(42) == Status::Ok);
		CHECK(f.Get(10,1).worn && f.Get(11,1).worn);
		CHECK(!f.Get(10,2).count && !f.Get(11,2).count && !store.PendingActorCount());
	}
	{
		Fake f; f.Seed(10,1); f.Seed(10,2,false); f.Seed(10,4,false); Store store(f);
		const auto scene = store.CreateScope(42);
		std::vector<Status> outcomes;
		CHECK(store.ApplyPlan({{scene,Preserve(1)}, {scene,{10,3,Operation::Equip},false,false,true},
			{scene,{10,2,Operation::Equip},false,false,true}, {scene,{10,4,Operation::Equip},false,false,true}}, &outcomes) == Status::Ok);
		CHECK(outcomes == std::vector<Status>({Status::Ok,Status::Missing,Status::Conflict,Status::Ok}));
		// The authored preserve at index 0 is excluded. Results follow submission order
		// even when plan priority puts another provider between two of these requests.
		OSF::Preparation::EquipmentPlan first, second;
		OSF::API::ActorEquipmentRequest request;
		CHECK(first.Add(request) && first.Add(request) && second.Add(request));
		first.requests[0].changeIndex = 3;
		first.requests[1].changeIndex = 1;
		second.requests[0].changeIndex = 2;
		first.Applied(outcomes);
		second.Applied(outcomes);
		using OSF::API::ActorStateStatus;
		CHECK(first.results.size()==2 && second.results.size()==1);
		CHECK(first.results[0].request==&first.requests[0].request && first.results[0].status==ActorStateStatus::Ok);
		CHECK(first.results[1].status==ActorStateStatus::Missing && second.results[0].status==ActorStateStatus::Conflict);

	}
	for (int lost : {1, 2, 3}) {
		Fake f; f.Seed(10,1); f.loseReadAfterWrite=lost; Store s(f);
		auto scope=s.CreateScope(1);
		CHECK(!s.Acquire(scope,Equip(2)));
		CHECK(s.PendingActorCount()==1);
		f.unavailable=false;
		CHECK(s.CloseScope(scope)==Status::Ok);
		CHECK(f.Get(10,1).worn && !f.Get(10,2).count);
		CHECK(s.ExternalChanges()==0);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto scope=s.CreateScope(1);
		CHECK(s.Acquire(scope,Equip(2)));
		CHECK(s.SetSaveWindow(true)==Status::Ok && f.Get(10,1).worn);
		CHECK(s.SetSaveWindow(false)==Status::Ok && f.Get(10,2).worn && !f.Get(10,1).worn);
		CHECK(s.SetSaveWindow(true)==Status::Ok);
		f.Get(10,1).worn=false;
		f.forms[4].slots=1; f.Seed(10,4); // a new device takes the slot during the save window
		CHECK(s.SetSaveWindow(false)==Status::Conflict);
		CHECK(f.Get(10,4).worn && !f.Get(10,2).worn);
		CHECK(s.CloseScope(scope)==Status::Ok);
		CHECK(f.Get(10,4).worn && !f.Get(10,2).count && !f.Get(10,1).worn);
	}
	// A later authored cue can displace optional gear owned by the same scene.
	{
		Fake f; f.Seed(10,1); Store s(f);
		const auto scene = s.CreateScope(1), other = s.CreateScope(2);
		const Request gear{10,1,Operation::Equip,4}, authored{10,2,Operation::Equip,3,true};
		CHECK(s.Acquire(scene,gear));
		CHECK(s.Acquire(other,authored,true,gear.group).status == Status::Conflict);
		CHECK(s.Acquire(scene,authored,true,gear.group));
		CHECK(!s.Owns(scene,10,1,gear.group) && f.Get(10,2).worn);
		CHECK(s.CloseScope(scene) == Status::Ok && !f.Get(10,2).count);
	}
	for (int lost : {1,2}) {
		Fake f; Store s(f);
		auto scope=s.CreateScope(1);
		CHECK(s.Acquire(scope,Equip(2)));
		f.loseReadAfterWrite=f.writes+lost;
		CHECK(s.CloseScope(scope)==Status::Failed);
		f.unavailable=false;
		CHECK(s.Reconcile(10)==Status::Ok && !f.Get(10,2).count);
		CHECK(s.PendingActorCount()==0 && s.ExternalChanges()==0);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto scope=s.CreateScope(1), device=s.CreateScope(100);
		auto gear=s.Acquire(scope,{10,1,Operation::Equip,1}); CHECK(gear);
		auto protectedGear=s.Acquire(device,Preserve(1)); CHECK(protectedGear);
		CHECK(s.Acquire(scope,Equip(2),true).status==Status::Conflict);
		CHECK(s.Owns(scope,10,1,1) && f.Get(10,1).worn);
		CHECK(s.CloseScope(device)==Status::Ok);
		// Failed replacement restores the replaced claim.
		f.failWrite=f.writes+1;
		CHECK(!s.Acquire(scope,Equip(2),true));
		CHECK(s.Owns(scope,10,1,1) && f.Get(10,1).worn);
		CHECK(s.Acquire(scope,Equip(2),true));
		CHECK(!s.Owns(scope,10,1,1) && !f.Get(10,1).worn && f.Get(10,2).worn);
		CHECK(s.Acquire(scope,{10,3,Operation::Equip,4,true}));
		CHECK(s.ReleaseGroup(scope,1)==Status::Ok && f.Get(10,3).worn && f.Get(10,1).worn);
		CHECK(s.CloseScope(scope)==Status::Ok && !f.Get(10,3).count);
	}
    {
        Fake f;f.Seed(10,1);Store s(f);
        auto scene=s.CreateScope(1), device=s.CreateScope(100);
        CHECK(s.Acquire(scene,Equip(2)));
        std::vector<Store::Change> plan{{scene,Equip(1),false,true,false}};
        const auto writes=f.writes;
        CHECK(s.PreviewPlan(plan)==Status::Ok && f.writes==writes && f.Get(10,2).worn);
        CHECK(s.ApplyPlan(plan)==Status::Ok && f.Get(10,1).worn);
        CHECK(s.Acquire(device,Equip(3)));
        CHECK(s.CloseScope(scene)==Status::Ok && f.Get(10,1).worn && f.Get(10,3).worn);
        CHECK(s.CloseScope(device)==Status::Ok);
    }

	for (auto outcome : { OSF::Preparation::Outcome::Committed, OSF::Preparation::Outcome::TimedOut, OSF::Preparation::Outcome::WorldReset, OSF::Preparation::Outcome::Failed }) {
		using namespace OSF::Preparation;
		Fake f;
		f.Seed(10, 1);
		Store       store(f);
		std::uint64_t now = 0;
		Coordinator coordinator{ [&] { return now; } };
		auto        scene = store.CreateScope(9);
		auto        device = store.CreateScope(100);
		CHECK(store.Acquire(scene, Equip(2)));
		std::vector<Store::Change> changes{ { scene, { 0, 0, Operation::Equip, 1 }, true, false, false },  // authored exit unequip
			{ scene, Equip(1), false, false, false } };                                                    // required destination item

		bool                       ready = false, world = true;
		int                        commits = 0;
		Outcome                    got = Outcome::Vetoed;
		coordinator.Register({ 0, 100,
			[&](const Context&, Phase phase) {
				if (phase == Phase::Ready)
					return ready ? Decision::Approve : Decision::Pending;
				return Decision::Approve;
			},
			[](const Context&, Outcome) {} });
		Context ctx;
		ctx.scene = 9;
		ctx.actors = { 10 };
		coordinator.Begin(ctx,
			{ [&] { return world; },
				[&] {
					auto writes = f.writes;
					auto status = store.PreviewPlan(changes);
					CHECK(writes == f.writes);
					return status == Status::Ok;
				},
				[&] {
					return store.ApplyPlan(changes) == Status::Ok;
				},
				[] { return Decision::Approve; },
				[&] {
					++commits;
					return outcome != Outcome::Failed;
				},
				[&](Outcome o, bool applied) {
					got = o;
					CHECK(applied);
					if (o != Outcome::WorldReset && o != Outcome::Committed)
						CHECK(store.CloseScope(scene) == Status::Ok);
				},
				[] { return Outcome::WorldReset; } });
		coordinator.Tick();
		CHECK(commits == 0 && coordinator.PendingCount() == 1 && f.Get(10, 1).worn);
		CHECK(store.Acquire(device, Equip(3)));  // unrelated persistent change while waiting
		if (outcome == Outcome::WorldReset) {
			auto writes = f.writes;
			world = false;
			store.Reset();
			coordinator.Tick();
			CHECK(f.writes == writes && store.ClaimCount() == 0);
		} else {
			ready = outcome != Outcome::TimedOut;
			now = ready ? 2 : 100;
			coordinator.Tick();
			CHECK(f.Get(10, 3).worn && f.Get(10, 3).count == 1);
			CHECK(f.Get(10, 1).worn);
		}
		CHECK(got == outcome && !coordinator.PendingCount());
		CHECK(commits == ((outcome == Outcome::Committed || outcome == Outcome::Failed) ? 1 : 0));
	}
	{
		Fake  f;
		Store store(f);
		auto  scene = store.CreateScope(1), device = store.CreateScope(100);
		CHECK(store.Acquire(device, Equip(1)));
		auto writes = f.writes;
		CHECK(store.PreviewPlan({ { scene, Equip(2), false, false, false } }) == Status::Conflict);
		CHECK(f.writes == writes && f.Get(10, 1).worn);  // refusal never displaces a persistent owner
	}
	{
		Fake f;
		f.Seed(10, 1);
		Store store(f);
		const auto scene = store.CreateScope(1);
		const auto device = store.CreateScope(100);
		CHECK(store.Acquire(scene, Equip(2)));
		CHECK(store.Acquire(device, Equip(3)));
		const auto revision = store.ReadRevision(10);
		const auto cursor = store.Since(0).cursor;
		const auto writes = f.writes;
		const std::vector<Store::Change> changes{
			{ scene, { 0, 0, Operation::Equip, 1 }, true },
			{ scene, Equip(1) },
			{ scene, { 10, 3, Operation::Hide, 5 }, false, false, true },
			{ scene, Equip(4) }
		};
		const auto marker = store.CreateScope(100);
		CHECK(store.PreviewPlan(changes) == Status::Ok);
		CHECK(store.CreateScope(100) == marker + 1);
		CHECK(store.ClaimCount() == 2 && store.PendingActorCount() == 1);
		CHECK(store.Owns(scene, 10, 2, 1) && !store.Owns(scene, 10, 1, 1));
		CHECK(f.writes == writes && f.Get(10, 2).worn && !f.Get(10, 1).worn);
		CHECK(store.ReadRevision(10) == revision && store.Since(cursor).events.empty());
		CHECK(store.SetSaveWindow(true) == Status::Ok);
		CHECK(store.PreviewPlan({ { scene, Equip(4) } }) == Status::Unavailable);
		CHECK(store.PreviewPlan({ { device, Equip(4) } }) == Status::Unavailable);
		CHECK(store.SetSaveWindow(false) == Status::Ok);
		CHECK(store.ApplyPlan(changes) == Status::Ok && f.Get(10, 1).worn && f.Get(10, 4).worn);
	}
	// Revision delivery is independent of consumers and engine events.
	{
		Fake f; f.Seed(10,1); Store s(f);
		const auto initial=s.ReadRevision(10);
		CHECK(initial.world && !initial.ownership && !initial.equipment && s.Since(0).events.empty());
		auto a=s.CreateScope(100), b=s.CreateScope(100);
		CHECK(s.ReadRevision(10)==initial);
		CHECK(s.InspectEquipment(10,1));
		auto observed=s.ReadRevision(10); auto cursor=s.Since(0).cursor;
		CHECK(!observed.equipment && !observed.ownership && f.writes==0);
		auto x=s.Acquire(a,Preserve(1)); CHECK(x);
		auto owned=s.ReadRevision(10);
		CHECK(owned.ownership==1 && owned.equipment==observed.equipment);
		auto changes=s.Since(cursor);
		CHECK(changes.events.size()==1 && changes.events[0].actor==10 && changes.events[0].cause==RevisionCause::Ownership && changes.events[0].revision==owned);
		cursor=changes.cursor;
		CHECK(s.Acquire(a,Preserve(1)).handle==x.handle && s.ReadRevision(10)==owned);
		CHECK(s.Release(b,x.handle)==Status::Invalid && s.ReleaseGroup(a,99)==Status::Ok && s.Since(cursor).events.empty());
		CHECK(s.Acquire(b,Preserve(1)) && s.ReadRevision(10).ownership==2 && f.writes==0);
		CHECK(s.CloseScope(a)==Status::Ok && s.ReadRevision(10).ownership==3 && f.Get(10,1).worn);
		CHECK(s.ReadRevision(20)==initial);
		f.Seed(20,3); CHECK(s.Acquire(b,{20,3,Operation::Preserve}));
		CHECK(s.ReadRevision(10).ownership==3 && s.ReadRevision(20).ownership==1);
		f.unavailable=true; cursor=s.Since(0).cursor;
		CHECK(s.CloseScope(b)==Status::Unavailable && s.ReadRevision(10).ownership==4 && s.ReadRevision(20).ownership==2);
		changes=s.Since(cursor);
		CHECK(std::any_of(changes.events.begin(),changes.events.end(),[](auto& e){return e.actor==10 && e.cause==RevisionCause::Ownership;}));
		f.unavailable=false; CHECK(s.Reconcile(10)==Status::Ok);
	}
	{
		Fake f; f.Seed(10,1); f.Seed(10,3); Store s(f);
		CHECK(s.InspectEquipment(10,1)); auto revision=s.ReadRevision(10);
		std::reverse(f.actors[10].begin(),f.actors[10].end());
		CHECK(s.InspectEquipment(10,1) && s.ReadRevision(10)==revision);
		f.Get(10,3).worn=false; // includes other forms in this actor's observed inventory
		CHECK(s.InspectEquipment(10,1) && s.ReadRevision(10).equipment>revision.equipment && f.writes==0);
		revision=s.ReadRevision(10); f.unavailable=true;
		CHECK(!s.InspectEquipment(10,1) && s.ReadRevision(10).equipment>revision.equipment);
		revision=s.ReadRevision(10);
		CHECK(!s.InspectEquipment(10,1) && s.ReadRevision(10)==revision);
		f.unavailable=false;
		CHECK(s.InspectEquipment(10,1) && s.ReadRevision(10).equipment>revision.equipment);
	}
	{
		Fake f; f.Seed(10,1); Store s(f);
		auto scene=s.CreateScope(1), persistent=s.CreateScope(100);
		CHECK(s.Acquire(scene,Preserve(1)) && s.Acquire(persistent,Preserve(1)));
		auto revision=s.ReadRevision(10); auto cursor=s.Since(0).cursor;
		CHECK(s.PreviewPlan({{scene,Equip(2),false,true}})==Status::Conflict);
		CHECK(s.PreviewPlan({{scene,Equip(3),false,true}})==Status::Ok);
		CHECK(s.ReadRevision(10)==revision && s.Since(cursor).events.empty() && f.writes==0);
		CHECK(s.SetSaveWindow(true)==Status::Ok && s.ReadRevision(10).ownership==revision.ownership+1 && f.writes==0);
		revision=s.ReadRevision(10);
		CHECK(s.SetSaveWindow(true)==Status::Ok && s.ReadRevision(10)==revision);
		CHECK(s.SetSaveWindow(false)==Status::Ok && s.ReadRevision(10).ownership==revision.ownership+1);
		CHECK(s.Acquire(scene,Equip(3))); revision=s.ReadRevision(10);
		CHECK(s.ReleaseGroup(scene,1)==Status::Ok && s.ReadRevision(10).ownership>revision.ownership && s.ReadRevision(10).equipment>revision.equipment);
		CHECK(s.HasScope(persistent) && f.Get(10,1).worn);
		CHECK(s.CloseSession(1)==Status::Ok && s.HasScope(persistent));
		revision=s.ReadRevision(10);
		CHECK(s.SetSaveWindow(true)==Status::Ok && s.SetSaveWindow(false)==Status::Ok);
		const auto writes=f.writes; cursor=s.Since(0).cursor; s.Reset();
		CHECK(s.ReadRevision(10).world!=revision.world && !s.ReadRevision(10).ownership && !s.ReadRevision(10).equipment && f.writes==writes);
		auto events=s.Since(cursor);
		CHECK(events.events.size()==1 && !events.events[0].actor && events.events[0].cause==RevisionCause::Reset && events.world==s.ReadRevision(10).world);
	}
	for (int lost : {1,2,3}) {
		Fake f; f.Seed(10,1); Store s(f); CHECK(s.InspectEquipment(10,1));
		auto revision=s.ReadRevision(10); auto scope=s.CreateScope(100);
		f.loseReadAfterWrite=lost;
		CHECK(!s.Acquire(scope,Equip(2)) && !s.ClaimCount());
		CHECK(s.ReadRevision(10).ownership>revision.ownership && s.ReadRevision(10).equipment>revision.equipment);
		f.unavailable=false; revision=s.ReadRevision(10);
		CHECK(s.Reconcile(10)==Status::Ok && s.ReadRevision(10).equipment>revision.equipment);
	}
	{
		Fake f; f.Seed(10,1); Store s(f); CHECK(s.InspectEquipment(10,1));
		const auto cursor=s.Since(0).cursor;
		for (std::size_t i=0;i<kNotificationLimit+1;++i) { f.Get(10,1).worn=!f.Get(10,1).worn; CHECK(s.InspectEquipment(10,1)); }
		const auto latest=s.Since(cursor);
		CHECK(latest.resnapshot && latest.events.empty());
		CHECK(s.Since(latest.cursor+1).resnapshot && s.Since(latest.cursor).events.empty());
		CHECK(!s.Since(latest.cursor-kNotificationLimit).resnapshot && s.Since(latest.cursor-kNotificationLimit).events.size()==kNotificationLimit);
	}
    {
        Fake f; f.Seed(10,1); f.Seed(10,2,false); Store s(f);
        auto owner=s.CreateScope(100);
        auto scene=s.CreateScope(1);
        CHECK(s.Acquire(owner,Preserve(1)));
        std::vector<Status> results;
        std::vector<Store::Change> changes{{scene,{10,2,Operation::Equip,0,false},false,false,true}};
        CHECK(s.ApplyPlan(changes,&results)==Status::Ok && results==std::vector{Status::Conflict});
        CHECK(f.Get(10,1).worn && !f.Get(10,2).worn && s.ClaimCount()==1);
        changes[0].request.object=3;
        CHECK(s.ApplyPlan(changes,&results)==Status::Ok && results==std::vector{Status::Missing});
        CHECK(!f.Get(10,3).count);
        CHECK(s.CloseScope(owner)==Status::Ok);
        changes[0].request.object=2; f.failWrite=f.writes+1;
        CHECK(s.ApplyPlan(changes,&results)==Status::Failed && results==std::vector{Status::Failed});
        CHECK(f.Get(10,1).worn && !f.Get(10,2).worn);
        const auto writes=f.writes; const auto inventory=s.InspectInventory(10);
        CHECK(inventory && inventory->size()==3 && f.writes==writes);
        f.unavailable=true;
        CHECK(!s.InspectInventory(10) && s.ApplyPlan(changes,&results)==Status::Unavailable);
    }
	// A group released and requested again in one plan nets out: the engine is not asked to
	// re-equip and strip the same items. Only what the new plan dropped is restored.
	{
		Fake f; f.Seed(10,1); f.Seed(10,3); Store s(f);
		const auto scene = s.CreateScope(1);
		CHECK(s.Acquire(scene,Hide(1,4)) && s.Acquire(scene,Hide(3,4)) && !f.Get(10,1).worn && !f.Get(10,3).worn);
		const auto writes = f.writes;
		const Store::Change release{scene,{0,0,Operation::Equip,4},true};
		std::vector<Status> results;
		CHECK(s.ApplyPlan({release,{scene,Hide(1,4)},{scene,Hide(3,4)}},&results)==Status::Ok);
		CHECK(results==std::vector<Status>(3,Status::Ok) && f.writes==writes && !f.Get(10,1).worn && !f.Get(10,3).worn);
		CHECK(s.ApplyPlan({release,{scene,Hide(3,4)}})==Status::Ok);
		CHECK(f.writes==writes+1 && f.Get(10,1).worn && !f.Get(10,3).worn);
		CHECK(s.CloseScope(scene)==Status::Ok && f.Get(10,3).worn && !s.PendingActorCount());
	}
	// A failed engine pass undoes every ownership edit the plan made on that actor.
	{
		Fake f; f.Seed(10,1); f.Seed(10,3); Store s(f);
		const auto scene = s.CreateScope(1);
		CHECK(s.Acquire(scene,Hide(1,4)));
		std::vector<Status> results;
		f.failWrite = f.writes + 1;
		CHECK(s.ApplyPlan({{scene,{0,0,Operation::Equip,4},true},{scene,Hide(3,4)}},&results)==Status::Failed);
		CHECK(results==std::vector<Status>(2,Status::Failed) && s.Owns(scene,10,1,4) && !s.Owns(scene,10,3,4));
		CHECK(!f.Get(10,1).worn && f.Get(10,3).worn);
		CHECK(s.CloseScope(scene)==Status::Ok && f.Get(10,1).worn && f.Get(10,3).worn);
	}
	// An optional request sees an item an earlier change in the same plan adds, in preview and apply alike.
	{
		Fake f; Store s(f);
		const auto scene = s.CreateScope(1);
		const std::vector<Store::Change> plan{{scene,Equip(2)},{scene,Hide(2,5),false,false,true}};
		std::vector<Status> results;
		CHECK(s.PreviewPlan(plan)==Status::Ok);
		CHECK(s.ApplyPlan(plan,&results)==Status::Ok && results==std::vector<Status>(2,Status::Ok));
		CHECK(f.Get(10,2).count==1 && f.Get(10,2).worn);
		CHECK(s.CloseScope(scene)==Status::Ok && !f.Get(10,2).count);
	}
	// A transient copy the plan releases is gone for later requests in that plan until re-added.
	{
		Fake f; Store s(f);
		const auto scene = s.CreateScope(1);
		CHECK(s.Acquire(scene,Equip(2)) && f.Get(10,2).count==1 && f.Get(10,2).worn);
		const Store::Change release{scene,{0,0,Operation::Equip,1},true};
		CHECK(s.ApplyPlan({release,{scene,Hide(2,5)},{scene,Equip(2)}})==Status::Missing);
		CHECK(s.ApplyPlan({release,{scene,Equip(2)},{scene,Hide(2,5)}})==Status::Ok && f.Get(10,2).count==1 && f.Get(10,2).worn);
		CHECK(s.CloseScope(scene)==Status::Ok && !f.Get(10,2).count);
	}
	// Spacesuit/helmet drawn-visibility boolean algebra matches Starfield.esm condition forms.
	{
		using OSF::API::ActorStateAPI::detail::EvaluateSpacesuitVisibility;
		using OSF::API::VisibilityHelmetDrawn;
		using OSF::API::VisibilitySpacesuitDrawn;

		int helmetEvals = 0;
		const auto eval = [&](std::array<bool, 7> suit, std::array<bool, 4> helmet) {
			helmetEvals = 0;
			return EvaluateSpacesuitVisibility(
				[&](std::size_t i) { return suit[i]; },
				[&](std::size_t i) { ++helmetEvals; return helmet[i]; });
		};
		// Suit hidden (all OR items 3..6 false) -> helmet is never drawn and short-circuits.
		CHECK(eval({ true, true, true, false, false, false, false }, { true, true, true, true }) == 0u && helmetEvals == 0);
		// Suit hidden by any required AND item 0..2 -> 0.
		CHECK(eval({ true, false, true, true, false, false, false }, { true, true, true, true }) == 0u && helmetEvals == 0);
		// Suit shown via any one of OR items 3..6, helmet hidden by one AND item -> suit only.
		for (std::size_t k = 3; k < 7; ++k) {
			std::array<bool, 7> suit{ true, true, true, false, false, false, false };
			suit[k] = true;
			CHECK(eval(suit, { true, true, false, true }) == VisibilitySpacesuitDrawn);
			CHECK(eval(suit, { true, true, true, true }) == (VisibilitySpacesuitDrawn | VisibilityHelmetDrawn));
		}
	}
	return OSF::Test::Finish("actor-state");
}
