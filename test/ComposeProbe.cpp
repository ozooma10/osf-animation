// Test-only consumer of the installed DLLs. Armed by test-compose.ps1 only
// after the harness has verified the process, private save and loaded modules.
#include "API/OSFComposeAPI.h"
#include "API/OSFEngineAPI.h"
#include "OSF/LocomotionAPI.h"

#include <bit>
#include <fstream>
#include <type_traits>
#include <process.h>

namespace
{
	using namespace OSF::API;
	enum Phase : unsigned { Waiting, Idle, Clip, Fading, Released, Done };
	std::atomic<unsigned> phase{ Waiting }, pairs[Done]{}, errors{}, writes{}, stages{}, preCount{}, postCount{};
	std::atomic<unsigned> bone{}, bones{}, maxErrorMicrons{};
	std::atomic_bool hasLocomotion{};
	IOSFSceneAPI* scenes{};
	const OSFEngineAPI* engine{};
	std::string token;
	bool armed{};
	constexpr auto clip = "meshes/actors/human/animations/common/cower_idle.af";

	// No allocations, logging, engine calls or locks in the callbacks.
	struct Sample
	{
		const void* stageModel{};
		const void* player{};
		const void* model{};
		std::uint64_t id{};
		unsigned phase{}, index{}, parent{};
		float written{};
		bool valid{};
	};
	thread_local Sample sample;

	void Stage200(const OSFPoseLayerContextV1* pose, void*)
	{
		sample.stageModel = pose->bgsModelNode;
	}

	void Pre(const PreComposeV1* pose, void* context)
	{
		const auto current = phase.load();
		if (!current || current >= Done) {
			// Pair even excluded updates so a duplicate post cannot go unnoticed.
			sample = { nullptr, nullptr, nullptr, pose->composeId };
			return;
		}
		++preCount;
		if (sample.id || context != &pairs || !pose->composeId || !pose->player || !pose->modelNode ||
			!pose->locals || !pose->parents || pose->size != sizeof(*pose)) {
			++errors;
			return;
		}
		if (hasLocomotion) {
			if (sample.stageModel != pose->modelNode) ++errors;
			else ++stages;
		}
		sample = { nullptr, pose->player, pose->modelNode, pose->composeId, current };
		bones = pose->boneCount;
		auto* model = static_cast<const RE::BGSModelNode*>(pose->modelNode);
		for (const auto& entry : model->nodes) {
			const auto i = entry.rigIndex;
			if (i >= pose->boneCount || !entry.node) continue;
			const auto name = entry.node->name.c_str();
			if (!name || _stricmp(name, "L_Index2")) continue;
			const auto parent = pose->parents[i];
			if (parent >= pose->boneCount || parent == i) break;
			float& x = pose->locals[16 * i + 12];
			if (!std::isfinite(x) || std::abs(x) > 1) break;
			// Alternate within the same 4 mm interval. Even repeated updates of
			// an unevaluated joint cannot accumulate displacement.
			const float base = std::floor(x * 250.0f) * 0.004f;
			const float mark = base + (x < base + 0.002f ? 0.003f : 0.001f);
			sample.index = i;
			sample.parent = parent;
			sample.written = x = mark;
			sample.valid = true;
			bone = i;
			return;
		}
		++errors;
	}

	void Post(const PostComposeV1* pose, void* context)
	{
		const auto s = sample;
		sample = {};
		if (!s.id || s.id != pose->composeId) { ++errors; return; }
		if (!s.phase) return;
		++postCount;
		if (!s.valid || context != &pairs || pose->size != sizeof(*pose) ||
			s.player != pose->player || s.model != pose->modelNode || !pose->locals || !pose->world ||
			s.parent >= pose->boneCount || s.index >= pose->boneCount) {
			++errors;
			return;
		}
		const auto* local = pose->locals + 16 * s.index;
		const auto* parent = pose->world + 16 * s.parent;
		const auto* world = pose->world + 16 * s.index;
		if (local[12] != s.written || !(parent[15] > 0.1f)) { ++errors; return; }
		// Independent FK using the runtime's row-vector NiTransform convention.
		for (unsigned j = 0; j < 3; ++j) {
			const auto expected = parent[12 + j] + parent[15] *
				(local[12] * parent[j] + local[13] * parent[4 + j] + local[14] * parent[8 + j]);
			const auto delta = std::abs(expected - world[12 + j]);
			if (!(delta < 0.0001f)) { ++errors; return; }
			maxErrorMicrons = std::max(maxErrorMicrons.load(), static_cast<unsigned>(std::ceil(delta * 1e6f)));
		}
		++writes;
		++pairs[s.phase];
	}

	// Animation's verified frame queue owns all actor queries and playback.
	void Advance(void*, bool execute)
	{
		auto* actor = execute ? RE::PlayerCharacter::GetSingleton() : nullptr;
		if (!actor) { ++errors; phase = Done; return; }
		switch (phase.load()) {
		case Waiting:
			if (scenes->IsPlaying(actor) || scenes->GetSceneForActor(actor)) { ++errors; phase = Done; return; }
			phase = Idle;
			break;
		case Idle:
			if (pairs[Idle] >= 40) {
				if (scenes->IsPlaying(actor) || !scenes->Play(actor, clip, "") || !scenes->IsPlaying(actor)) {
					++errors; phase = Done; return;
				}
				phase = Clip;
			}
			break;
		case Clip:
			if (!scenes->IsPlaying(actor)) { ++errors; phase = Done; return; }
			if (pairs[Clip] >= 40) {
				if (!scenes->Stop(actor)) { ++errors; phase = Done; return; }
				phase = Fading;
			}
			break;
		case Fading:
			if (!scenes->IsPlaying(actor)) phase = Released;
			break;
		case Released:
			if (scenes->IsPlaying(actor)) { ++errors; phase = Done; return; }
			if (pairs[Released] >= 40) { phase = Done; return; }
			break;
		default: return;
		}
		if (!engine->Post(Advance, nullptr)) { ++errors; phase = Done; }
	}

	bool Start()
	{
		using namespace REX::W32;
		auto animation = GetModuleHandleW(L"OSF Animation.dll");
		auto locomotion = GetModuleHandleW(L"OSF Locomotion.dll");
		hasLocomotion = locomotion != nullptr;
		// Inspect the same primary vtable and slot verified by both plugins.
		auto* target = reinterpret_cast<void**>(REL::ID(400534).address())[2];
		MEMORY_BASIC_INFORMATION info{};
		if (!VirtualQuery(target, &info, sizeof(info)) || info.allocationBase != (animation ? animation : locomotion)) return false;
		if (locomotion) {
			auto request = reinterpret_cast<OSF_RequestLocomotionAPI_t>(GetProcAddress(locomotion, "OSF_RequestLocomotionAPI"));
			auto* bus = request ? request(OSF_LOCOMOTION_API_VERSION_1) : nullptr;
			if (!OSF_IsLocomotionAPIv1(bus) || !bus->RegisterPoseLayer || !bus->RegisterComposeCallbacks ||
				!bus->RegisterPoseLayer("OSFComposeProbe", kOSFPoseStage_PreComposeFinal, 0, Stage200, nullptr)) return false;

			// Run the same joint checks through the public bus, including when Animation owns the hook.
			static_assert(std::is_layout_compatible_v<OSFPreComposeV1, PreComposeV1>);
			static_assert(std::is_layout_compatible_v<OSFPostComposeV1, PostComposeV1>);
			const OSFPreComposeCallbackV1 pre = [](const OSFPreComposeV1* pose, void* ctx) {
				const auto view = std::bit_cast<PreComposeV1>(*pose);
				Pre(&view, ctx);
			};
			const OSFPostComposeCallbackV1 post = [](const OSFPostComposeV1* pose, void* ctx) {
				const auto view = std::bit_cast<PostComposeV1>(*pose);
				Post(&view, ctx);
			};
			auto add = bus->RegisterComposeCallbacks;
			if (add(nullptr, nullptr, nullptr) || !add(pre, post, &pairs) || !add(pre, post, &pairs)) return false;
		} else if (animation) {
			auto add = reinterpret_cast<RegisterComposeV1>(GetProcAddress(animation, kRegisterComposeV1));
			if (!add || add(nullptr, nullptr, nullptr) || !add(Pre, Post, &pairs) || !add(Pre, Post, &pairs)) return false;
		} else {
			return false;
		}
		REX::INFO("[Probe] owner={} animation={} locomotion={} registration=ok", animation ? "Animation" : "Locomotion", !!animation, !!locomotion);
		if (animation) {
			scenes = RequestSceneAPI();
			engine = RequestEngineAPI();
			return scenes && engine && engine->Post(Advance, nullptr);
		}
		phase = Idle;
		return locomotion != nullptr;
	}

	void Poll()
	{
		static std::atomic_flag busy{};
		if (busy.test_and_set()) return;
		static bool finished{};
		static auto next = std::chrono::steady_clock::now();
		const auto now = std::chrono::steady_clock::now();
		if (!finished && now >= next) {
			next = now + std::chrono::milliseconds(250);
			if (!armed) {
				std::ifstream in(std::filesystem::temp_directory_path() / ("OSFComposeProbe-" + std::to_string(_getpid()) + ".start"));
				if (in >> token && token.size() == 32) {
					armed = true;
					if (!Start()) { ++errors; phase = Done; }
				}
			}
			if (armed) {
				if (!scenes && pairs[Idle] >= 120) phase = Done;
				if (errors) phase = Done;
				finished = phase == Done && preCount.load() == postCount.load();
				REX::INFO("[Probe] token={} done={} pre={} post={} idle={} clip={} fading={} released={} writes={} stages={} bone={} bones={} errorUm={} failures={}",
					token, int(finished), preCount.load(), postCount.load(), pairs[Idle].load(), pairs[Clip].load(),
					pairs[Fading].load(), pairs[Released].load(), writes.load(), stages.load(), bone.load(), bones.load(),
					maxErrorMicrons.load(), errors.load());
			}
		}
		busy.clear();
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* sfse)
{
	SFSE::Init(sfse);
	SFSE::GetMessagingInterface()->RegisterListener([](SFSE::MessagingInterface::Message* msg) {
		if (msg->type == SFSE::MessagingInterface::kPostPostDataLoad) {
			SFSE::GetTaskInterface()->AddPermanentTask(Poll);
			REX::INFO("[Probe] Waiting for private harness PID {}", _getpid());
		}
	});
	return true;
}
