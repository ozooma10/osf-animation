#include "API/PreparationAPI.h"
#include "Scene/SceneRuntime.h"
#include "Util/NativeMainThreadQueue.h"

namespace OSF::API::PreparationAPI
{
	namespace
	{
		static_assert(static_cast<std::uint32_t>(Preparation::Kind::Start) == static_cast<std::uint32_t>(PreparationKind::Start));
		static_assert(static_cast<std::uint32_t>(Preparation::Kind::Transition) == static_cast<std::uint32_t>(PreparationKind::Transition));
		static_assert(static_cast<std::uint32_t>(Preparation::Kind::Stage) == static_cast<std::uint32_t>(PreparationKind::Stage));
		static_assert(static_cast<std::uint32_t>(Preparation::Kind::Refresh) == static_cast<std::uint32_t>(PreparationKind::Refresh));

		PreparationContext View(const Preparation::Context& c, bool withResults = false)
		{
			PreparationContext view;
			view.attempt = c.attempt;
			view.provider = c.provider;
			view.scene = c.scene;
			view.kind = static_cast<PreparationKind>(c.kind);
			view.origin = static_cast<PreparationOrigin>(c.origin);
			view.covered = c.covered;
			view.fromNode = c.fromNode.c_str();
			view.toNode = c.toNode.c_str();
			view.fromStage = c.fromStage;
			view.toStage = c.toStage;
			view.actors = c.actors.data();
			view.actorCount = static_cast<std::uint32_t>(c.actors.size());
			if (withResults) {
				const auto results = Scene::SceneRuntime::GetSingleton().EquipmentResults(c.attempt, c.provider);
				view.equipment = results.data();
				view.equipmentCount = static_cast<std::uint32_t>(results.size());
			}
			return view;
		}
	}
	std::uint64_t Register(const ScenePreparer* options)
	{
		if (!options || options->size < sizeof(ScenePreparer) || options->version != kPreparationVersion || !options->plan || !options->ready || bool(options->commit) != bool(options->release) || !options->finish || !options->timeoutMs || options->timeoutMs > 5000)
			return 0;
		try {
			const auto            copied = *options;
			Preparation::Provider provider;
			provider.order = copied.order;
			provider.timeoutMs = copied.timeoutMs;
			provider.invoke = [copied](const Preparation::Context& c, Preparation::Phase phase) {
				const bool planning = phase == Preparation::Phase::Plan;
				const auto view = View(c, !planning);
				return static_cast<Preparation::Decision>((planning ? copied.plan : copied.ready)(&view, copied.context));
			};
			if (copied.commit) {
				provider.commit = [copied](const Preparation::Context& c) {
					const auto view = View(c, true);
					return copied.commit(&view, copied.context);
				};
				provider.release = [copied](const Preparation::Context& c) {
					const auto view = View(c, true);
					copied.release(&view, copied.context);
				};
			}
			provider.finish = [copied](const Preparation::Context& c, Preparation::Outcome outcome) {
				const auto view = View(c);
				copied.finish(&view, static_cast<PreparationOutcome>(outcome), copied.context);
			};
			return Scene::SceneRuntime::GetSingleton().RegisterPreparer(std::move(provider));
		} catch (...) {
			return 0;
		}
	}
	bool Unregister(std::uint64_t provider)
	{
		try {
			return Scene::SceneRuntime::GetSingleton().UnregisterPreparer(provider);
		} catch (...) {
			return false;
		}
	}
	bool Equipment(std::uint64_t attempt, std::uint64_t provider, const ActorEquipmentRequest* request)
	{
		if (!request || request->size < sizeof(ActorEquipmentRequest) || !request->actor || !request->object || request->operation > ActorEquipmentOperation::HideOptional || (request->flags & ~(ActorEquipmentAllowAdd | ActorEquipmentOptional)) ||
			(request->flags && request->operation != ActorEquipmentOperation::Equip) ||
            ((request->flags & ActorEquipmentOptional) && (request->flags & ActorEquipmentAllowAdd)))
			return false;
		try {
			return Scene::SceneRuntime::GetSingleton().PlanEquipment(attempt, provider, *request);
		} catch (...) {
			return false;
		}
	}
	bool Failure(std::uint64_t attempt, std::uint64_t provider, const char* reason)
	{
		try {
			return reason && Scene::SceneRuntime::GetSingleton().PreparationFailure(attempt, provider, reason);
		} catch (...) {
			return false;
		}
	}
	bool Read(std::int32_t scene, TextCallback callback, void* context)
	{
		if (!callback || !Util::NativeMainThreadQueue::IsDraining())
			return false;
		try {
			const auto text = Scene::SceneRuntime::GetSingleton().ReadPreparation(scene);
			if (text.empty())
				return false;
			callback(text.c_str(), context);
			return true;
		} catch (...) {
			return false;
		}
	}
}
