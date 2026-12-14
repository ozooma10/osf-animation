#include "Check.h"
#include "API/ComposeCallbacks.h"

#include <string>

using namespace OSF;

namespace
{
	struct Buffer { float* data; };
	struct Rig { Buffer* local; Buffer* world; std::uint16_t* parents; };
	struct Model { Rig* rig; std::uint16_t rigBoneCount; };

	struct Player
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

		static void Before(const API::PreComposeV1* pose, void* user)
		{
			auto& p = *static_cast<Player*>(user);
			p.order += 'P';
			CHECK(pose->player == user && pose->modelNode == &p.model);
			CHECK(pose->boneCount == 2 && pose->parents == p.parents && pose->root == p.root);
			CHECK(pose->composeId > p.lastId);
			p.lastId = pose->composeId;
			pose->locals[28] = pose->locals[12] + 1;
		}

		static void After(const API::PostComposeV1* pose, void* user)
		{
			auto& p = *static_cast<Player*>(user);
			p.order += 'A';
			CHECK(pose->player == user && pose->modelNode == &p.model);
			CHECK(pose->composeId == p.lastId && pose->result == 0xabcd12345678ULL);
			if (p.model.rig) {
				CHECK(pose->world == p.world && pose->world[28] == 9);
				CHECK(pose->locals == p.locals && pose->locals[12] == 4);
			} else {
				CHECK(!pose->world && !pose->locals && pose->boneCount == 0);
			}
		}
	};

	void TestFinalLayer()
	{
		Compose::Callbacks callbacks;
		Player p;
		CHECK(callbacks.Register(&Player::Before, &Player::After, &p));
		const Compose::FinalLayer layer{ &p, [](void* context) {
			auto& player = *static_cast<Player*>(context);
			player.order += 'D';
			player.locals[12] = 4;
		}, &p, [](void* inspector) {
			*static_cast<std::string*>(inspector) += 'I';
		}, &p.order };

		// Locomotion supplies the player and applies its pose before Pre.
		const auto result = callbacks.Compose(&p.model, nullptr, p.root, &layer, [&] {
			p.order += 'N';
			p.world[28] = p.locals[28] + p.locals[12];
			return 0xabcd12345678ULL;
		});
		CHECK(result == 0xabcd12345678ULL && p.order == "DPINA");

		// A missing rig still runs both layer callbacks and the original update.
		p.order.clear();
		p.model.rig = nullptr;
		CHECK(callbacks.Compose(&p.model, nullptr, p.root, &layer, [&] {
			p.order += 'N';
			return 42ULL;
		}) == 42);
		CHECK(p.order == "DIN");
	}
}

int main()
{
	TestFinalLayer();
	Compose::Callbacks callbacks;
	Player p;
	CHECK(!callbacks.Register(nullptr, nullptr, &p));
	CHECK(!callbacks.Listening());
	CHECK(callbacks.Register(&Player::Before, &Player::After, &p));
	CHECK(callbacks.Register(&Player::Before, &Player::After, &p));
	CHECK(callbacks.Register([](const API::PreComposeV1*, void* user) {
		static_cast<Player*>(user)->order += 'B';
		throw 1;
	}, nullptr, &p));

	// No scene or locomotion layer. A new listener between the two phases
	// must wait until the next update, even for a post-only registration.
	for (int i = 0; i < 3; ++i) {
		p.order.clear();
		p.locals[12] = 4;
		const auto result = callbacks.Compose(&p.model, &p, p.root, nullptr, [&] {
			p.order += 'N';
			p.world[28] = p.locals[28] + p.locals[12];
			CHECK(callbacks.Register(nullptr, [](const API::PostComposeV1*, void* user) {
				static_cast<Player*>(user)->order += 'L';
				throw 2;
			}, &p));
			if (i == 2) p.model.rig = nullptr;
			return 0xabcd12345678ULL;
		});
		CHECK(result == 0xabcd12345678ULL);
		p.locals[12] = 0;  // contact cleanup follows publication
		CHECK(p.order == (i == 0 ? "PBNA" : "PBNAL"));
	}

	std::uint64_t native = 0;
	auto pass = [&] { return ++native; };
	CHECK(callbacks.Compose(&p.model, &p, nullptr, nullptr, pass) == 1);
	p.model.rig = &p.rig;
	CHECK(callbacks.Compose(&p.model, nullptr, nullptr, nullptr, pass) == 2);
	CHECK(p.order == "PBNAL");

	Compose::Callbacks full;
	int contexts[33]{};
	for (int i = 0; i < 32; ++i) CHECK(full.Register(&Player::Before, nullptr, &contexts[i]));
	CHECK(!full.Register(&Player::Before, nullptr, &contexts[32]));
	CHECK(full.Register(&Player::Before, nullptr, &contexts[0]));
	return Test::Finish("compose callbacks");
}
