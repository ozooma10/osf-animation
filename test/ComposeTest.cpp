#include "Check.h"
#include "API/ComposeRegistry.h"

#include <atomic>
#include <latch>
#include <string>
#include <thread>

using namespace OSF;

namespace
{
	struct Buffer { float* data; };
	struct Rig { Buffer* local; Buffer* world; std::uint16_t* parents; };
	struct Model { Rig* rig; std::uint16_t rigBoneCount; };

	struct Fixture
	{
		float locals[32]{};
		float world[32]{};
		float root[16]{};
		std::uint16_t parents[2]{ 0, 0 };
		Buffer local{ locals }, composed{ world };
		Rig rig{ &local, &composed, parents };
		Model model{ &rig, 2 };
		std::string order;
		std::uint64_t lastId{};
		std::uint64_t token{};
		bool invalidate{};

		static void Before(const API::PreComposeV1* view, void* ctx)
		{
			auto& f = *static_cast<Fixture*>(ctx);
			f.order += 'P';
			CHECK(view->player == ctx && view->modelNode == &f.model);
			CHECK(view->root == f.root && view->parents == f.parents);
			CHECK(view->boneCount == 2 && view->locals[12] == 4);
			CHECK(view->composeId > f.lastId);
			f.lastId = view->composeId;
			view->locals[28] = view->locals[12] + 1;
			CHECK(!Compose::LocalRegistry().Unregister(f.token));
		}

		static void After(const API::PostComposeV1* view, void* ctx)
		{
			auto& f = *static_cast<Fixture*>(ctx);
			f.order += 'A';
			CHECK(view->composeId == f.lastId && view->result == 0xabcd12345678ULL);
			if (f.invalidate) {
				CHECK(view->world == nullptr && view->locals == nullptr && view->boneCount == 0);
			} else {
				CHECK(view->locals == f.locals && view->world == f.world);
				CHECK(view->world[28] == 9 && view->locals[12] == 4);
			}
		}

		static void Drive(const Compose::Update* update)
		{
			auto& f = *static_cast<Fixture*>(update->data);
			CHECK(update->model == &f.model && update->parent == f.root && update->output == f.world);
			f.order += 'L';
			const Compose::FinalLayer layer{ &f, [](void* ctx) {
				auto& scene = *static_cast<Fixture*>(ctx);
				CHECK(scene.locals[12] == 3);
				scene.locals[12] = 4;
				scene.order += 'F';
			}, &f };
			CHECK(update->compose(update->context, &layer) == 0xabcd12345678ULL);
			CHECK(update->compose(update->context, nullptr) == 0xabcd12345678ULL);
			f.order += 'T';
		}

		void Run(Compose::Driver driver)
		{
			order.clear();
			const auto result = Compose::Run(driver, &model, root, this, world, [&](const Compose::FinalLayer* layer) {
				// With no driver or scene, the engine pose is the only input.
				if (layer) order += 'S';
				locals[12] = layer ? 3.0f : 4.0f;
				const auto ret = Compose::LocalRegistry().Compose(&model, layer ? nullptr : this, root, layer, [&] {
					order += 'N';
					world[28] = locals[28] + locals[12];
					if (invalidate) model.rig = nullptr;
					return 0xabcd12345678ULL;
				});
				locals[12] = 0;
				order += 'C';
				return ret;
			});
			CHECK(result == 0xabcd12345678ULL);
			model.rig = &rig;
		}
	};

	void TestLifetime()
	{
		struct Pause
		{
			std::latch entered{ 1 };
			std::latch resume{ 1 };
			std::atomic_bool retired{};
			std::atomic_bool observed{};
		} pause;
		Compose::Registry registry;
		Fixture f;
		const auto token = registry.Register(nullptr, [](const API::PostComposeV1*, void* ctx) {
			auto& state = *static_cast<Pause*>(ctx);
			CHECK(!state.retired.load());
			state.observed.store(true);
		}, &pause, 0);
		CHECK(token != 0);
		std::jthread job([&] {
			registry.Compose(&f.model, &f, nullptr, nullptr, [&] {
				pause.entered.count_down();
				pause.resume.wait();
				return 1u;
			});
		});
		pause.entered.wait();
		std::jthread remove([&] {
			CHECK(registry.Unregister(token));
			CHECK(pause.observed.load());
			pause.retired.store(true);
		});
		while (registry.Listening()) std::this_thread::yield();
		CHECK(!pause.retired.load());
		pause.resume.count_down();
		job.join();
		remove.join();
		CHECK(pause.retired && !registry.Unregister(token));
	}
}

int main()
{
	CHECK(Compose::LocalAPI(0) == nullptr);
	auto* api = Compose::LocalAPI(API::kComposeVersion);
	CHECK(api && api->size == sizeof(*api) && api->version == API::kComposeVersion);
	CHECK(!api->Register(nullptr, nullptr, nullptr, 0));
	CHECK(!api->Unregister(0));

	Compose::DriverSlot slot;
	CHECK(!slot.Get() && !slot.AttachOnce(nullptr));
	CHECK(slot.AttachOnce(&Fixture::Drive) && slot.AttachOnce(&Fixture::Drive));
	CHECK(!slot.AttachOnce([](const Compose::Update*) {}));

	Fixture f;
	f.token = api->Register(&Fixture::Before, &Fixture::After, &f, 10);
	const auto tie = api->Register([](const API::PreComposeV1*, void* ctx) {
		static_cast<Fixture*>(ctx)->order += 'B';
	}, nullptr, &f, 10);
	const auto early = api->Register([](const API::PreComposeV1*, void* ctx) {
		static_cast<Fixture*>(ctx)->order += 'E';
		throw 1;
	}, [](const API::PostComposeV1*, void* ctx) {
		static_cast<Fixture*>(ctx)->order += 'R';
		throw 2;
	}, &f, -5);
	CHECK(f.token && tie && early);
	f.Run(slot.Get());
	CHECK(f.order == "LSFEPBNRACT");
	f.Run(nullptr);
	CHECK(f.order == "EPBNRAC");
	f.invalidate = true;
	f.Run([](const Compose::Update*) {}); // lost continuation still composes exactly once
	CHECK(f.order == "EPBNRAC");

	std::uint64_t native = 0;
	auto pass = [&] { return ++native; };
	CHECK(Compose::LocalRegistry().Compose(&f.model, nullptr, nullptr, nullptr, pass) == 1);
	f.model.rig = nullptr;
	CHECK(Compose::LocalRegistry().Compose(&f.model, &f, nullptr, nullptr, pass) == 2);
	CHECK(api->Unregister(f.token) && api->Unregister(tie) && api->Unregister(early));
	CHECK(!Compose::LocalRegistry().Listening());
	TestLifetime();
	return Test::Finish("compose callbacks");
}
