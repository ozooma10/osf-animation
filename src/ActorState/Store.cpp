#include "ActorState/Store.h"
#include "Profiling/Profile.h"

#include <algorithm>
#include <limits>

namespace OSF::ActorState
{
	namespace {
		bool Positive(Operation op) { return op == Operation::Equip || op == Operation::Preserve; }
		bool Overlap(const Item& a, const Item& b) { return a.object != b.object && !a.skin && !b.skin && (a.slots & b.slots) != 0; }
		Item Find(const std::vector<Item>& items, Object object, Item fallback = {}) {
			const auto it = std::find_if(items.begin(), items.end(), [&](const auto& item) { return item.object == object; });
			if (it != items.end()) return *it;
			fallback.object = object; fallback.count = 0; fallback.worn = false;
			return fallback;
		}
		void Merge(Status& result, Status next) { if (next != Status::Ok) result = next; }
	}

	Revision Store::ReadRevision(Actor actor) const
	{
		const auto it = _revisions.find(actor);
		return it == _revisions.end() ? Revision{_world} : it->second;
	}
	void Store::Changed(Actor actor, RevisionCause cause)
	{
		if (_preview) return;
		if (actor) {
			auto& revision = _revisions[actor]; revision.world = _world;
			if (cause == RevisionCause::Ownership) ++revision.ownership;
			else ++revision.equipment;
		}
		_notifications.push_back({++_sequence, actor, cause, ReadRevision(actor)});
		if (_notifications.size() > kNotificationLimit) _notifications.pop_front();
	}
	Notifications Store::Since(std::uint64_t cursor) const
	{
		Notifications out{_sequence, _world, cursor > _sequence ||
			(!_notifications.empty() && cursor < _notifications.front().sequence - 1)};
		if (!out.resnapshot) for (const auto& event : _notifications)
			if (event.sequence > cursor) out.events.push_back(event);
		return out;
	}
	std::optional<std::vector<Item>> Store::ReadInventory(Actor actor)
	{
		OSF_PROFILE_SCOPE("ActorState.ReadInventory");
		auto inventory = _backend.Read(actor);
		if (!_preview) {
			auto canonical = inventory;
			if (canonical) {
				std::erase_if(*canonical, [](const Item& i) { return !i.count; });
				std::sort(canonical->begin(), canonical->end());
			}
			const auto it = _observations.find(actor);
			if (it == _observations.end()) _observations.emplace(actor, std::move(canonical));
			else if (it->second != canonical) {
				it->second = std::move(canonical);
				Changed(actor, RevisionCause::Equipment);
			}
		}
		return inventory;
	}
	std::optional<EquipmentObservation> Store::InspectEquipment(Actor actor, Object object)
	{
		if (!actor || !object) return {};
		const auto description = _backend.Describe(object);
		if (!description) return {};
		const auto inventory = ReadInventory(actor);
		if (!inventory) return {};
		EquipmentObservation out{Find(*inventory, object, *description)};
		for (const auto& item : *inventory)
			if (item.worn && Overlap(out.item, item)) out.conflictingWornSlots |= out.item.slots & item.slots;
		return out;
	}

	Handle Store::Next()
	{
		if (!_next || _next == std::numeric_limits<Handle>::max()) return 0;
		return _next++;
	}
	Handle Store::CreateScope(std::uint64_t session)
	{
		if (!session) return 0;
		const auto id = Next();
		if (id) _scopes.emplace(id, Scope{session, {}});
		return id;
	}
	bool Store::Active(const Claim& claim) const
	{
		return !_saving && HasScope(claim.scope);
	}
	bool Store::Owns(Handle scope, Actor actor, Object object, std::uint32_t group) const
	{
		return std::any_of(_claims.begin(), _claims.end(), [&](const auto& entry) {
			const auto& c = entry.second;
			return c.scope == scope && c.request.actor == actor && c.request.object == object && c.request.group == group;
		});
	}
	std::vector<Object> Store::Kept(Actor actor) const
	{
		std::vector<Object> out;
		for (const auto& [id, c] : _claims)
			if (Active(c) && c.request.actor == actor && Positive(c.request.operation)) out.push_back(c.request.object);
		return out;
	}
	std::vector<Object> Store::Hidden(Actor actor) const
	{
		std::vector<Object> out;
		for (const auto& [id, c] : _claims)
			if (Active(c) && c.request.actor == actor && !Positive(c.request.operation)) out.push_back(c.request.object);
		return out;
	}

	Result Store::Acquire(Handle scope, const Request& request, bool replaceGroup,
		std::optional<std::uint32_t> fallbackGroup)
	{
		OSF_PROFILE_SCOPE("ActorState.Acquire");
		if (!HasScope(scope) || !request.actor || !request.object || request.operation > Operation::HideOptional ||
			(request.allowAdd && request.operation != Operation::Equip)) return {};
		if (_saving) return {Status::Unavailable};
		const auto described = _backend.Describe(request.object);
		const auto inventory = ReadInventory(request.actor);
		if (!described || !inventory) return {Status::Unavailable};
		const auto item = Find(*inventory, request.object, *described);
		if (item.skin && !Positive(request.operation)) return {Status::Conflict};
		// A batched or previewed plan settles ownership before any engine write, so the inventory
		// still shows the plan's start. Admit against what the plan will leave: an item a held claim
		// may add counts as present, and a transient copy this store added is gone once no claim
		// still adds it.
		const bool added = std::any_of(_claims.begin(), _claims.end(), [&](const auto& entry) {
			const auto& c = entry.second.request;
			return c.actor == request.actor && c.object == request.object && c.allowAdd;
		});
		auto count = item.count;
		if ((_batch || _preview) && count && !added) {
			if (const auto records = _records.find(request.actor); records != _records.end())
				if (const auto record = records->second.find(item.object); record != records->second.end() && record->second.added)
					--count;
		}
		if (!count && !added && !(request.operation == Operation::Equip && request.allowAdd)) return {Status::Missing};

		std::vector<std::pair<Handle, Claim>> replaced;
		for (const auto& [id, c] : _claims) {
			if (c.request.actor != request.actor) continue;
			if (c.scope == scope && c.request.object == request.object && c.request.group == request.group &&
				c.request.operation == request.operation && c.request.allowAdd == request.allowAdd) {
				if (_batch) { _batch->actors[request.actor].changes.push_back(_batch->change); return {Status::Ok, id}; }
				return {_preview ? Status::Ok : Apply(request.actor), id};
			}
			const auto other = _backend.Describe(c.request.object);
			if (!other) return {Status::Unavailable};
			const bool positive = Positive(request.operation), otherPositive = Positive(c.request.operation);
			const bool conflict = (positive && otherPositive && Overlap(item, *other)) ||
				(request.object == c.request.object && ((positive && c.request.operation == Operation::Hide) ||
					(otherPositive && request.operation == Operation::Hide)));
			if (!conflict) continue;
			// Replacement may retire only this owner's equip lanes.
			const bool replaceLane = replaceGroup && (c.request.group == request.group || c.request.group == fallbackGroup);
			if (replaceLane && c.scope == scope &&
				request.operation == Operation::Equip && c.request.operation == Operation::Equip) replaced.emplace_back(id, c);
			else return {Status::Conflict};
		}
		const auto id = Next();
		if (!id) return {Status::Unavailable};
		if (!_preview) {
			_scopes.at(scope).actors.insert(request.actor);
			_records[request.actor].try_emplace(item.object, Record{item, item.worn});
		}
		for (const auto& [old, c] : replaced) _claims.erase(old);
		_claims.emplace(id, Claim{scope, request}); // ownership precedes all engine mutation
		Changed(request.actor, RevisionCause::Ownership);
		if (_batch) {
			auto& edits = _batch->actors[request.actor];
			edits.displace = Displacement::Any;
			edits.changes.push_back(_batch->change);
			for (const auto& [old, c] : replaced) edits.journal.push_back({old, c});
			edits.journal.push_back({id, std::nullopt});
			return {Status::Ok, id};
		}
		const auto status = _preview ? Status::Ok : Apply(request.actor, Displacement::Any);
		if (status != Status::Ok) {
			_claims.erase(id);
			for (const auto& [old, c] : replaced) _claims.emplace(old, c);
			Changed(request.actor, RevisionCause::Ownership);
			Apply(request.actor); // retained records allow a later Reconcile to retry failed cleanup
			return {status};
		}
		return {Status::Ok, id};
	}

	void Store::Observe(std::map<Object, Record>& records, const std::vector<Item>& inventory)
	{
		for (auto& [object, r] : records) {
			const auto now = Find(inventory, object, r.expected);
			auto intended = r.expected;
			switch (r.pending) {
			case Pending::Worn: intended.worn = true; break;
			case Pending::Unworn: intended.worn = false; break;
			case Pending::Add: ++intended.count; break;
			case Pending::Remove: if (intended.count) --intended.count; intended.worn = false; break;
			case Pending::None: break;
			}
			const bool completed = now.count == intended.count && now.worn == intended.worn;
			const bool unchanged = now.count == r.expected.count && now.worn == r.expected.worn;
			if (completed && r.pending == Pending::Add) r.added = true;
			if (completed && r.pending == Pending::Remove) r.added = false;
			if (!completed && !unchanged) {
				++_externalChanges;
				// A pending backend operation survives a temporarily unavailable readback. Only a
				// different observation rebases ownership; an unchanged read is a failed operation.
				if (now.count != r.expected.count) r.added = false;
				r.baselineWorn = now.worn; r.changed = false;
			}
			r.pending = Pending::None;
			r.expected = now;
		}
	}

	Status Store::Apply(Actor actor, Displacement displace)
	{
		OSF_PROFILE_SCOPE("ActorState.Apply");
		auto read = ReadInventory(actor);
		if (!read) return Status::Unavailable;
		auto& records = _records[actor];
		Observe(records, *read);
		struct Demand { bool worn{}, strictHide{}, allowAdd{}; };
		std::map<Object, Demand> demands;
		for (const auto& [id, c] : _claims) {
			if (c.request.actor != actor || !Active(c)) continue;
			auto& d = demands[c.request.object];
			d.worn |= Positive(c.request.operation);
			d.strictHide |= c.request.operation == Operation::Hide;
			d.allowAdd |= c.request.allowAdd;
		}
		for (const auto& [object, d] : demands)
			if (d.worn && d.strictHide) return Status::Conflict;

		// Refresh expected observations after our own writes, never treating them as external edits.
		auto refresh = [&]() {
			auto next = ReadInventory(actor);
			if (!next) return false;
			read = std::move(next);
			Observe(records, *read);
			return true;
		};
		auto wear = [&](Object object, bool worn) {
			const auto item = Find(*read, object, records.at(object).expected);
			if (!item.count) return !worn;
			if (item.worn == worn) return true;
			records.at(object).changed = true;
			records.at(object).pending = worn ? Pending::Worn : Pending::Unworn;
			Changed(actor, RevisionCause::Equipment); // attempts invalidate even when readback is lost
			const bool submitted = _backend.SetWorn(actor, object, worn);
			const bool observed = refresh();
			return submitted && observed && Find(*read, object).worn == worn;
		};
		auto blocked = [&](Object object) {
			const auto item = records.at(object).expected;
			return std::any_of(read->begin(), read->end(), [&](const Item& other) { return other.worn && Overlap(item, other); });
		};

		// Drop no-longer-required owned equip/hidden state before applying surviving positive claims.
		for (auto& [object, r] : records) {
			const auto d = demands.find(object);
			const bool positive = d != demands.end() && d->second.worn;
			if (positive) continue;
			const bool hide = d != demands.end();
			if ((hide || (r.changed && !r.baselineWorn) || r.added) && !wear(object, false)) return Status::Failed;
			if (r.added) {
				// We add one only when absent. A different observed count relinquishes this right above.
				if (r.expected.count == 1) {
					r.pending = Pending::Remove;
					Changed(actor, RevisionCause::Equipment);
					const bool removed = _backend.Remove(actor, object);
					const bool observed = refresh();
					if (!removed || !observed || records.at(object).expected.count) return Status::Failed;
				}
				r.added = false;
			}
		}
		for (const auto& [object, d] : demands) {
			if (!d.worn) continue;
			auto& r = records.at(object);
			if (!r.expected.count) {
				if (!d.allowAdd) return Status::Missing;
				r.pending = Pending::Add;
				Changed(actor, RevisionCause::Equipment);
				const bool added = _backend.Add(actor, object);
				const bool observed = refresh();
				if (!added || !observed || r.expected.count != 1) return Status::Failed;
			}
			const auto snapshot = *read;
			for (const auto& other : snapshot) {
				if (!other.worn || !Overlap(r.expected, other)) continue;
				const auto captured = records.find(other.object);
				const bool restoredBaseline = captured != records.end() && captured->second.changed && captured->second.baselineWorn;
				if (displace == Displacement::None ||
					(displace == Displacement::CapturedBaseline && !restoredBaseline) ||
					(demands.contains(other.object) && demands.at(other.object).worn)) return Status::Conflict;
				records.try_emplace(other.object, Record{other, other.worn});
				if (!wear(other.object, false)) return Status::Failed;
			}
			if (!wear(object, true)) return Status::Failed;
		}
		// Restore only still-owned deltas. Never equip a removed item or displace new live equipment.
		for (auto& [object, r] : records) {
			if (demands.contains(object) || !r.changed || !r.baselineWorn || !r.expected.count) continue;
			if (blocked(object)) {
				// Keep a displaced baseline while our own positive demand occupies its slot.
				// An unrelated newly worn item instead relinquishes this restoration obligation.
				const bool ownedBlocker = std::any_of(read->begin(), read->end(), [&](const Item& other) {
					return other.worn && Overlap(r.expected, other) && demands.contains(other.object) && demands.at(other.object).worn;
				});
				if (!ownedBlocker) { r.baselineWorn = r.expected.worn; r.changed = false; }
				continue;
			}
			if (!wear(object, true)) return Status::Failed;
		}
		const bool claimed = std::any_of(_claims.begin(), _claims.end(), [&](const auto& entry) { return entry.second.request.actor == actor; });
		if (!claimed)
			_records.erase(actor);
		return Status::Ok;
	}
	Status Store::Reconcile(Actor actor) { return _records.contains(actor) ? Apply(actor) : Status::Ok; }
	Status Store::ReconcileAll(const std::vector<Actor>& actors)
	{
		Status result = Status::Ok;
		for (auto actor : actors) Merge(result, Reconcile(actor));
		return result;
	}
	Status Store::Release(Handle scope, Handle claim)
	{
		const auto it = _claims.find(claim);
		if (!HasScope(scope) || it == _claims.end() || it->second.scope != scope) return Status::Invalid;
		const auto actor = it->second.request.actor;
		_claims.erase(it);
		Changed(actor, RevisionCause::Ownership);
		return _preview ? Status::Ok : Apply(actor);
	}
	Status Store::ReleaseGroup(Handle scope, std::uint32_t group)
	{
		if (!HasScope(scope)) return Status::Invalid;
		std::vector<Actor> actors;
		std::erase_if(_claims, [&](const auto& entry) {
			if (entry.second.scope != scope || entry.second.request.group != group) return false;
			actors.push_back(entry.second.request.actor);
			if (_batch) {
				auto& edits = _batch->actors[entry.second.request.actor];
				edits.changes.push_back(_batch->change);
				edits.journal.push_back({entry.first, entry.second});
			}
			return true;
		});
		std::sort(actors.begin(), actors.end());
		actors.erase(std::unique(actors.begin(), actors.end()), actors.end());
		for (auto actor : actors) Changed(actor, RevisionCause::Ownership);
		return _preview || _batch ? Status::Ok : ReconcileAll(actors);
	}
	Status Store::CloseScope(Handle scope)
	{
		if (!HasScope(scope)) return Status::Invalid;
		std::vector<Actor> actors;
		std::erase_if(_claims, [&](const auto& entry) {
			if (entry.second.scope != scope) return false;
			actors.push_back(entry.second.request.actor); return true;
		});
		std::sort(actors.begin(), actors.end());
		actors.erase(std::unique(actors.begin(), actors.end()), actors.end());
		for (auto actor : actors) Changed(actor, RevisionCause::Ownership);
		// A failed write can leave restoration records after its last claim was removed.
		auto touched = std::move(_scopes.at(scope).actors);
		_scopes.erase(scope);
		Status result = Status::Ok;
		for (auto actor : touched) Merge(result, Reconcile(actor));
		return result;
	}
	Status Store::CloseSession(std::uint64_t session)
	{
		if (!session) return Status::Invalid;
		std::vector<Handle> scopes;
		for (const auto& [id, s] : _scopes)
			if (s.session == session) scopes.push_back(id);
		Status result = Status::Ok;
		for (const auto id : scopes) Merge(result, CloseScope(id));
		return result;
	}
	Status Store::SetSaveWindow(bool saving)
	{
		OSF_PROFILE_SCOPE("ActorState.SetSaveWindow");
		if (_saving == saving) return Status::Ok;
		_saving = saving;
		std::vector<Actor> suspended;
		for (const auto& [id, claim] : _claims)
			suspended.push_back(claim.request.actor);
		std::sort(suspended.begin(), suspended.end());
		suspended.erase(std::unique(suspended.begin(), suspended.end()), suspended.end());
		for (auto actor : suspended) Changed(actor, RevisionCause::Ownership);
		std::vector<Actor> actors;
		for (const auto& [actor, records] : _records) actors.push_back(actor);
		Status result = Status::Ok;
		for (auto actor : actors) Merge(result, Apply(actor, saving ? Displacement::None : Displacement::CapturedBaseline));
		return result;
	}
    Status Store::PreviewPlan(const std::vector<Change>& changes)
    {
        OSF_PROFILE_SCOPE("ActorState.PreviewPlan");
        // Admission needs ownership and token/save state, not reconciliation or observation history.
        Store preview(_backend);
        preview._preview = true;
        preview._next = _next;
        preview._saving = _saving;
        preview._scopes = _scopes;
        preview._claims = _claims;
        return preview.ApplyPlan(changes);
    }
    Status Store::ApplyPlan(const std::vector<Change>& changes, std::vector<Status>* outcomes)
    {
        OSF_PROFILE_SCOPE("ActorState.ApplyPlan");
        std::vector<Status> statuses;
        statuses.reserve(changes.size());
        Status result = Status::Ok;
        // Ownership for the whole plan settles first, exactly as PreviewPlan admitted it. Each
        // touched actor then gets one engine pass, so a group released and requested again in
        // the same plan nets out instead of being re-equipped and stripped again.
        Batch batch;
        {
            struct Collecting {
                Batch*& slot;
                ~Collecting() { slot = nullptr; }
            } collecting{_batch};
            if (!_preview) _batch = &batch;
            for (const auto& c : changes) {
                batch.change = statuses.size();
                const auto status = c.releaseGroup ? ReleaseGroup(c.scope, c.request.group) :
                    Acquire(c.scope, c.request, c.replaceGroup).status;
                statuses.push_back(status);
                // Optional policy may skip absent/conflicting items, never an engine write or
                // availability failure that could leave unresolved restoration behind.
                if (status != Status::Ok && !(c.optional && (status == Status::Missing || status == Status::Conflict))) {
                    result = status;
                    break;
                }
            }
        }
        for (auto& [actor, edits] : batch.actors) {
            const auto status = _records.contains(actor) ? Apply(actor, edits.displace) : Status::Ok;
            if (status == Status::Ok) continue;
            // Same recovery as a failed Acquire, for everything this plan changed on the actor.
            for (auto edit = edits.journal.rbegin(); edit != edits.journal.rend(); ++edit) {
                if (edit->removed) _claims.emplace(edit->id, *edit->removed);
                else _claims.erase(edit->id);
            }
            Changed(actor, RevisionCause::Ownership);
            Apply(actor); // retained records allow a later Reconcile to retry failed cleanup
            for (const auto index : edits.changes) statuses[index] = status;
            if (result == Status::Ok) result = status;
        }
        if (outcomes) *outcomes = std::move(statuses);
        return result;
    }
	void Store::Reset()
	{
		_claims.clear(); _scopes.clear(); _records.clear(); _saving = false;
		_revisions.clear(); _observations.clear(); ++_world; Changed(0, RevisionCause::Reset);
		// Never reset _next: old-world tokens remain invalid even if form/session IDs recur.
	}
}
