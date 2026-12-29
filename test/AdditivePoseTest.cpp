#include "Check.h"
#include "RotationSnapFixture.h"

#include "API/OSFPlaybackQuery.h"
#include "Animation/BlendSource.h"
#include "Animation/BoneMask.h"
#include "Animation/LiveBasePose.h"
#include "Animation/PoseMath.h"
#include "Player/InputLockState.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <string_view>
#include <vector>

using OSF::Test::Check;
using OSF::Test::Finish;

namespace
{
	using Matrix = std::array<float, 16>;
	using OSF::Animation::PoseMath::Quat;

	bool Near(float a_lhs, float a_rhs, float a_epsilon = 1e-4f)
	{
		return std::abs(a_lhs - a_rhs) <= a_epsilon;
	}

	Quat AxisAngle(float a_x, float a_y, float a_z, float a_radians)
	{
		const float half = a_radians * 0.5f;
		const float s = std::sin(half);
		return { std::cos(half), a_x * s, a_y * s, a_z * s };
	}

	Matrix Transform(const Quat& a_rotation = {}, float a_x = 0.0f, float a_y = 0.0f,
		float a_z = 0.0f, float a_scale = 1.0f)
	{
		Matrix out{};
		OSF::Animation::PoseMath::QuatToMatrix3x3(a_rotation, out.data());
		out[12] = a_x;
		out[13] = a_y;
		out[14] = a_z;
		out[15] = a_scale;
		return out;
	}

	void CheckZRotation(const Matrix& a_matrix, float a_radians, const char* a_message)
	{
		const float c = std::cos(a_radians);
		const float s = std::sin(a_radians);
		Check(Near(a_matrix[0], c) && Near(a_matrix[1], s) && Near(a_matrix[4], -s) && Near(a_matrix[5], c),
			a_message);
	}
}

int main()
{
	using namespace OSF::Animation::PoseMath;
	constexpr float kHalfPi = std::numbers::pi_v<float> * 0.5f;

	// Captured player input changes smoothly while the shortest-arc override jumps
	// 76 degrees for one sample. Replaying those exact matrices must stay continuous.
	{
		OverrideBlendState continuity;
		Matrix previous{}, previousLegacy{};
		bool first = true;
		float legacyJump = 0.0f;
		const auto separation = [](const Matrix& a, const Matrix& b) {
			const auto qa = MatrixToUnitQuat(a.data()), qb = MatrixToUnitQuat(b.data());
			return 2.0f * std::acos(std::clamp(std::abs(qa.w*qb.w + qa.x*qb.x + qa.y*qb.y + qa.z*qb.z), 0.0f, 1.0f));
		};
		for (const auto& frame : RotationSnapFixture::frames) {
			Matrix out{}, legacy{};
			WriteOverrideTransition(legacy.data(), frame.live.data(), frame.sampled.data(), nullptr, 1.0f, 0.25f);
			Check(WriteOverrideTransition(out.data(), frame.live.data(), frame.sampled.data(), nullptr, 1.0f, 0.25f, &continuity),
				"captured spine override is written");
			if (!first) {
				legacyJump = std::max(legacyJump, separation(previousLegacy, legacy));
				Check(separation(previous, out) < 0.06f, "captured spine moves less than 3.5 degrees through the branch crossing");
			}
			Check(out[12] == legacy[12] && out[13] == legacy[13] && out[14] == legacy[14],
				"continuity changes no translation");
			previous = out; previousLegacy = legacy; first = false;
		}
		Check(legacyJump > 1.3f, "captured fixture reproduces the original greater-than-74-degree jump");
	}
	{
		for (const float strength : { 0.25f, 0.5f, 0.75f }) {
			OverrideBlendState continuity;
			Matrix previous{};
			bool first = true;
			for (const float degrees : { 178.0f, 179.0f, 180.0f, 181.0f, 182.0f, 181.0f, 180.0f, 179.0f, 178.0f }) {
				const Matrix live = Transform();
				const Matrix sampled = Transform(AxisAngle(0, 0, 1, degrees * std::numbers::pi_v<float> / 180.0f));
				Matrix out{};
				WriteOverrideTransition(out.data(), live.data(), sampled.data(), nullptr, 1.0f, strength, &continuity);
				if (!first) {
					Check(std::abs(out[0]-previous[0]) < 0.04f && std::abs(out[1]-previous[1]) < 0.04f,
						"feathered override remains continuous across 180 degrees in both directions");
				}
				previous = out; first = false;
			}
		}
		RotationBlendState state;
		state.valid = true;
		state.from = {};
		state.target = { -1.0f, 0.0f, 0.0f, 0.0f };
		const Quat same = NlerpContinuous({}, {}, 0.5f, state);
		Check(Near(same.w, 1.0f) && Near(same.x, 0.0f), "degenerate alternate arc cannot replace an identical endpoint");
	}

	{
		OSF::Animation::BlendSource::Prepared<Matrix> prepared;
		const std::vector<Matrix> sourcePose{
			Transform({}, 1.0f), Transform({}, 2.0f), Transform({}, 3.0f), Transform({}, 4.0f)
		};
		std::vector<std::uint8_t> driven{ 0, 1, 0, 1 };
		Check(prepared.Capture(sourcePose, driven), "replacement captures its visible blend source");
		driven.clear();  // graph teardown cannot invalidate the copied display ownership

		std::vector<Matrix> capturedPose;
		std::vector<std::uint8_t> capturedDriven;
		Check(prepared.Consume(sourcePose.size(), capturedPose, capturedDriven),
			"replacement consumes the source after binding teardown");
		Check(capturedPose == sourcePose, "replacement preserves the displayed outgoing pose");
		Check(capturedDriven == std::vector<std::uint8_t>{ 0, 1, 0, 1 },
			"replacement preserves exactly the joints driven by the outgoing graph");
		Check(!prepared.Consume(sourcePose.size(), capturedPose, capturedDriven),
			"prepared replacement source is one-shot");

		Check(prepared.Capture(sourcePose, std::vector<std::uint8_t>{ 0, 1, 0, 0 }),
			"replacement source can be prepared again");
		Check(!prepared.Consume(sourcePose.size() - 1, capturedPose, capturedDriven),
			"replacement rejects a source from a different skeleton");
		Check(!prepared.Consume(sourcePose.size(), capturedPose, capturedDriven),
			"a rejected replacement source is discarded");
		Check(!prepared.Capture(sourcePose, std::vector<std::uint8_t>{ 0, 0, 0, 0 }),
			"an entirely engine-driven display cannot become an outgoing layer");
		Check(!prepared.Capture(sourcePose, std::vector<std::uint8_t>{ 1 }),
			"capture rejects a mismatched display ownership table");
	}

	{
		Matrix live = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 0.63f), 3.0f, -2.0f, 7.0f, 1.75f);
		live[3] = 11.0f;
		live[7] = 12.0f;
		live[11] = 13.0f;
		const Matrix reference = Transform(AxisAngle(0.0f, 1.0f, 0.0f, 0.42f), 9.0f, 8.0f, 7.0f, 0.5f);
		Matrix out{};
		WriteAdditive(out.data(), live.data(), reference.data(), reference.data(), 1.0f);
		Check(std::memcmp(out.data(), live.data(), sizeof(Matrix)) == 0,
			"reference sample leaves the live pose byte-for-byte unchanged");
	}

	{
		const Matrix live = Transform({}, 10.0f, 20.0f, 30.0f, 2.25f);
		const Matrix reference = Transform({}, 4.0f, 5.0f, 6.0f);
		const Matrix sampled = Transform({}, 8.0f, 3.0f, 10.0f);
		for (const auto [weight, multiplier] : std::array{
				std::pair{ 0.0f, 0.0f }, std::pair{ 0.5f, 0.5f }, std::pair{ 1.0f, 1.0f } }) {
			Matrix out{};
			WriteAdditive(out.data(), live.data(), reference.data(), sampled.data(), weight);
			Check(Near(out[12], 10.0f + 4.0f * multiplier) &&
				Near(out[13], 20.0f - 2.0f * multiplier) &&
				Near(out[14], 30.0f + 4.0f * multiplier),
				"translation delta respects weight 0/0.5/1");
			Check(out[15] == live[15], "additive translation keeps engine scale");
		}
	}

	{
		const Matrix live = Transform();
		const Matrix reference = Transform();
		const Matrix sampled = Transform(AxisAngle(0.0f, 0.0f, 1.0f, kHalfPi));
		for (const auto [weight, angle] : std::array{
				std::pair{ 0.0f, 0.0f }, std::pair{ 0.5f, kHalfPi * 0.5f }, std::pair{ 1.0f, kHalfPi } }) {
			Matrix out{};
			WriteAdditive(out.data(), live.data(), reference.data(), sampled.data(), weight);
			CheckZRotation(out, angle, "rotation delta respects weight 0/0.5/1");
		}
	}

	// final = live(X90) * delta(Z90): +X -> +Y under Z, then -> +Z under X.
	{
		const Matrix live = Transform(AxisAngle(1.0f, 0.0f, 0.0f, kHalfPi));
		const Matrix reference = Transform();
		const Matrix sampled = Transform(AxisAngle(0.0f, 0.0f, 1.0f, kHalfPi));
		Matrix out{};
		WriteAdditive(out.data(), live.data(), reference.data(), sampled.data(), 1.0f);
		Check(Near(out[0], 0.0f) && Near(out[1], 0.0f) && Near(out[2], 1.0f),
			"rotation composition order is live * reference-relative delta");
	}

	{
		const Matrix from = Transform({}, 2.0f, 4.0f, 6.0f);
		const Matrix target = Transform(AxisAngle(0.0f, 0.0f, 1.0f, kHalfPi), 10.0f, 12.0f, 14.0f);
		Matrix endpoint{};
		WriteOverrideBlended(endpoint.data(), from.data(), target.data(), 0.0f);
		CheckZRotation(endpoint, 0.0f, "override blend at zero keeps the outgoing rotation");
		Check(Near(endpoint[12], 2.0f) && Near(endpoint[13], 4.0f) && Near(endpoint[14], 6.0f),
			"override blend at zero keeps the outgoing translation");

		Matrix out{};
		WriteOverrideBlended(out.data(), from.data(), target.data(), 0.5f);
		CheckZRotation(out, kHalfPi * 0.5f, "override keeps its existing normalized-lerp rotation");
		Check(Near(out[12], 6.0f) && Near(out[13], 8.0f) && Near(out[14], 10.0f) && out[15] == 1.0f,
			"override keeps its existing linear translation and unit scale");
	}

	// A feathered outgoing display is not the raw clip. Hold it through compose-before-evaluation,
	// crossfade to the fully composed incoming layer, and release outgoing-only bones continuously.
	{
		const Matrix live = Transform({}, 2.0f);
		const Matrix sampled = Transform(AxisAngle(0.0f, 0.0f, 1.0f, kHalfPi), 10.0f);
		Matrix outgoing{};
		WriteOverrideTransition(outgoing.data(), live.data(), sampled.data(), nullptr, 1.0f, 0.25f);
		Check(Near(outgoing[12], 4.0f), "outgoing snapshot includes the feathered layer strength");
		for (float strength : { 0.0f, 0.25f, 1.0f }) {
			Matrix held = live;
			Check(WriteOverrideTransition(held.data(), nullptr, sampled.data(), outgoing.data(), 0.0f, strength),
				"first compose stamps the outgoing display even without a new engine base");
			Check(held == outgoing, "zero-clock handoff preserves the displayed pose byte for byte");
		}
		Matrix waiting{};
		WriteOverrideTransition(waiting.data(), nullptr, sampled.data(), outgoing.data(), 0.5f, 0.25f);
		Check(waiting == outgoing, "a partial layer waits for an evaluated base without flashing vanilla");

		const Matrix movingLive = Transform({}, 6.0f);
		Matrix halfway{}, endpoint{}, steady{};
		WriteOverrideTransition(halfway.data(), movingLive.data(), sampled.data(), outgoing.data(), 0.5f, 0.25f);
		WriteOverrideTransition(endpoint.data(), movingLive.data(), sampled.data(), outgoing.data(), 1.0f, 0.25f);
		WriteOverrideTransition(steady.data(), movingLive.data(), sampled.data(), nullptr, 1.0f, 0.25f);
		Check(Near(halfway[12], 5.5f) && Near(endpoint[12], 7.0f),
			"transition interpolates to the incoming layer rather than applying its mask twice");
		Check(endpoint == steady, "dropping the transition snapshot at completion cannot change the pose");

		Matrix releasedHalf{}, releasedEnd{};
		WriteOverrideTransition(releasedHalf.data(), movingLive.data(), sampled.data(), outgoing.data(), 0.5f, 0.0f);
		WriteOverrideTransition(releasedEnd.data(), movingLive.data(), sampled.data(), outgoing.data(), 1.0f, 0.0f);
		Check(Near(releasedHalf[12], 5.0f) && releasedEnd == movingLive,
			"upper-body bones omitted by a right-arm mask fade to the moving live pose");

		OSF::Animation::BlendSource::Prepared<Matrix> interrupted;
		Check(interrupted.Capture(std::vector<Matrix>{ halfway }, std::vector<std::uint8_t>{ 1 }),
			"an interrupted blend captures its weighted display");
		std::vector<Matrix> source;
		std::vector<std::uint8_t> driven;
		Check(interrupted.Consume(1, source, driven), "interrupted display survives replacement teardown");
		Matrix reversed{};
		WriteOverrideTransition(reversed.data(), nullptr, live.data(), source[0].data(), 0.0f, 1.0f);
		Check(reversed == halfway, "reversal begins at the displayed blend instead of the raw outgoing clip");

		Matrix untouched = movingLive;
		Check(!WriteOverrideTransition(untouched.data(), nullptr, sampled.data(), nullptr, 0.5f, 0.25f) && untouched == movingLive,
			"newly included bones wait for a proven engine base");
		Check(!WriteOverrideTransition(untouched.data(), movingLive.data(), sampled.data(), nullptr, 0.0f, 1.0f),
			"initial zero-weight playback leaves vanilla alone without a prior owned pose");
		Check(!WriteOverrideTransition(untouched.data(), movingLive.data(), sampled.data(), nullptr, 1.0f, 0.0f),
			"zero-strength layers do not acquire ownership");
	}

	{
		const Matrix live = Transform();
		const Matrix reference = Transform();
		const Matrix sampled = Transform({}, 8.0f);
		Matrix blendIn{};
		Matrix blendOut{};
		WriteAdditive(blendIn.data(), live.data(), reference.data(), sampled.data(), EffectiveWeight(0.25f, 0.5f));
		WriteAdditive(blendOut.data(), live.data(), reference.data(), sampled.data(), EffectiveWeight(0.75f, 0.5f));
		Check(Near(blendIn[12], 1.0f) && Near(blendOut[12], 3.0f),
			"blend-in/out weights scale the persistent additive layer");
	}

	// Different references with the same authored delta must yield the same layer.
	{
		const Matrix live = Transform({}, 20.0f);
		const Matrix referenceA = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 0.2f), 10.0f);
		const Matrix sampledA = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 0.5f), 12.0f);
		const Matrix referenceB = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 0.9f), 100.0f);
		const Matrix sampledB = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 1.2f), 102.0f);
		Matrix stageA{};
		Matrix stageB{};
		WriteAdditive(stageA.data(), live.data(), referenceA.data(), sampledA.data(), 1.0f);
		WriteAdditive(stageB.data(), live.data(), referenceB.data(), sampledB.data(), 1.0f);
		Check(Near(stageA[12], 22.0f) && Near(stageB[12], 22.0f),
			"stage change uses its new translation reference");
		for (const int index : { 0, 1, 4, 5 }) {
			Check(Near(stageA[index], stageB[index]), "stage change uses its new rotation reference");
		}
	}

	// A prop attach can rebuild the flat rig from the node locals between two animation updates.
	{
		using OSF::Animation::LiveBasePose::MatchesNodes;
		using OSF::Animation::LiveBasePose::WriteRigLocal;
		struct Local { std::array<float, 12> rotate; std::array<float, 3> translate; float scale; };
		struct Node { std::string_view name; Local local; };
		struct Entry { std::uint16_t rigIndex; Node* node; };
		struct Bone { std::uint16_t rigIndex; std::uint32_t nodeIndex; std::string_view name; };
		const auto rest = Transform({}, 0.1f, 0.2f, 0.3f, 1.25f);
		const auto lifted = Transform(AxisAngle(0, 0, 1, kHalfPi), 0.5f, 0.4f, 0.3f);
		auto local = std::bit_cast<Local>(rest);
		Node wrist{ "R_Wrist", local }, prop{ "OSF_SceneProp", local };
		std::array entries{ Entry{ 7, &prop }, Entry{ 3, &wrist } };
		const std::array binding{ Bone{ 3, 1, wrist.name } };
		Check(MatchesNodes(entries, binding), "node index and rig index can differ");
		WriteRigLocal(local, lifted.data(), &entries[binding[0].nodeIndex].node->local);
		Check(std::bit_cast<Matrix>(local) == lifted, "normal compose uses the displayed pose");
		const Local rebuilt = wrist.local;
		Check(rebuilt.rotate == local.rotate && rebuilt.translate == local.translate,
			"rebuilding the rig during a helmet lift keeps the displayed wrist pose");
		Check(rebuilt.scale == 1.25f && std::bit_cast<Matrix>(prop.local) == rest,
			"the wrist retains its node scale and the attached prop keeps its own transform");

		WriteRigLocal<Local>(local, rest.data(), nullptr);
		Check(std::bit_cast<Matrix>(local) == rest && wrist.local.rotate == rebuilt.rotate,
			"rig-only writes leave scene nodes alone");
		entries[1] = { 3, &prop };
		Check(!MatchesNodes(entries, binding), "a replacement prop can reuse the same rig slot");
		entries[1] = { 4, &wrist };
		Check(!MatchesNodes(entries, binding), "a remapped wrist must rebind before writing");
		entries[1] = { 3, nullptr };
		Check(!MatchesNodes(entries, binding), "a detached wrist is never dereferenced");
		Check(!MatchesNodes(std::array{ entries[0] }, binding), "a smaller table invalidates the old index");
	}

	// The engine can refresh one bound joint while a neighbour still contains OSF's stamp.
	{
		namespace LiveBase = OSF::Animation::LiveBasePose;
		struct Binding { std::uint16_t rigIndex, jointIndex; };
		const std::array binding{ Binding{ 0, 2 }, Binding{ 1, 5 } };
		LiveBase::Cache cache;
		cache.ResetJoints(6);
		std::array<float, 32> rig{};
		float* root = rig.data();
		float* arm = root + 16;
		cache.BindRig(rig.data(), 2);
		const Matrix rest = Transform();
		std::memcpy(root, rest.data(), sizeof(Matrix));
		std::memcpy(arm, rest.data(), sizeof(Matrix));
		cache.CaptureEvaluated(binding);

		const Matrix delta = Transform({}, 2.0f);
		WriteAdditive(root, cache.Base(2), rest.data(), delta.data(), 1.0f);
		cache.RecordWrite(0, root);
		WriteAdditive(arm, cache.Base(5), rest.data(), delta.data(), 1.0f);
		cache.RecordWrite(1, arm);
		arm[12] = 5.0f;  // an engine write on the second joint only
		cache.CaptureEvaluated(binding);
		Check(Near(cache.Base(2)[12], 0.0f) && Near(cache.Base(5)[12], 5.0f),
			"an unchanged first stamp keeps its own base while a moving neighbour refreshes");

		WriteAdditive(root, cache.Base(2), rest.data(), delta.data(), 1.0f);
		cache.RecordWrite(0, root);
		WriteAdditive(arm, cache.Base(5), rest.data(), delta.data(), 1.0f);
		cache.RecordWrite(1, arm);
		Check(Near(root[12], 2.0f) && Near(arm[12], 7.0f),
			"additive re-stamp preserves the engine movement without doubling its own delta");
		cache.CaptureEvaluated(binding);
		Check(Near(cache.Base(2)[12], 0.0f) && Near(cache.Base(5)[12], 5.0f),
			"an engine update leaving both OSF stamps in place cannot feed either stamp back");

		arm[12] = 8.0f;
		cache.CaptureEvaluated(binding);
		Check(WriteOverrideTransition(arm, cache.Base(5), rest.data(), nullptr, 1.0f, 0.25f) &&
			Near(arm[12], 6.0f), "a partially weighted override follows the fresh second joint");

		cache.RecordWrite(1, arm);
		const std::array rebound{ Binding{ 1, 2 }, Binding{ 0, 5 } };
		cache.BindRig(rig.data(), 2);
		cache.CaptureEvaluated(rebound);
		Check(Near(cache.Base(2)[12], 0.0f) && Near(cache.Base(5)[12], 8.0f),
			"a remap keeps bases by joint while both physical slots still hold previous writes");
		const std::array handoff{ Binding{ 1, 1 } };
		cache.CaptureEvaluated(handoff);
		Check(!cache.Base(1), "a handoff stamp alone cannot prove a newly bound joint's base");
		arm[12] = 4.0f;
		cache.CaptureEvaluated(handoff);
		Check(Near(cache.Base(1)[12], 4.0f), "a newly evaluated slot supplies the missing base");

		std::array<float, 32> newRig = rig;
		cache.BindRig(newRig.data(), 2);
		cache.CaptureEvaluated(rebound);
		Check(Near(cache.Base(2)[12], arm[12]) && Near(cache.Base(5)[12], root[12]),
			"a replacement rig accepts evaluated bytes even when they match the old rig's stamp");
	}

	// Node-tree (1P) live-base tracking keys writes by skeleton jointIndex so mask rebinds never cross-wire bones.
	{
		namespace LiveBase = OSF::Animation::LiveBasePose;
		struct NodeBinding { float* local; std::uint16_t jointIndex; };
		LiveBase::Cache cache;
		cache.ResetJoints(6);
		Check(cache.JointCount() == 6, "JointCount mirrors ResetJoints");
		const float sentinelRoot = 0.0f;
		cache.BindRig(&sentinelRoot, 6);

		Matrix boneA = Transform({}, 1.0f);
		Matrix boneB = Transform({}, 2.0f);
		Matrix boneC = Transform({}, 3.0f);
		const std::array mask1{ NodeBinding{ boneA.data(), 1 }, NodeBinding{ boneB.data(), 4 } };
		const auto readSlot = [](const NodeBinding& b) -> const float* { return b.local; };
		cache.CaptureEvaluatedIndexed(mask1, readSlot);
		Check(Near(cache.Base(1)[12], 1.0f) && Near(cache.Base(4)[12], 2.0f),
			"indexed capture records initial node bases by jointIndex");

		// OSF stamps boneA and boneB; engine does not overwrite boneB on the next frame.
		const Matrix stampA = Transform({}, 10.0f);
		const Matrix stampB = Transform({}, 20.0f);
		boneA = stampA;
		boneB = stampB;
		cache.RecordWrite(1, boneA.data());
		cache.RecordWrite(4, boneB.data());

		// Mask changes to {boneB, boneC} (same count = 2, boneB moves from index 1 to index 0).
		const std::array mask2{ NodeBinding{ boneB.data(), 4 }, NodeBinding{ boneC.data(), 5 } };
		cache.BindRig(&sentinelRoot, 6);
		cache.CaptureEvaluatedIndexed(mask2, readSlot);
		Check(Near(cache.Base(4)[12], 2.0f) && Near(cache.Base(5)[12], 3.0f),
			"mask rebind keeps boneB's previous OSF stamp recognized without poisoning its base");

		// Skeleton joint-layout change on the same BSFadeNode root clears joint-indexed write records.
		Matrix otherBone = stampB;
		cache.BindRig(nullptr, 0);
		cache.ResetJoints(6);
		cache.BindRig(&sentinelRoot, 6);
		const std::array newLayout{ NodeBinding{ otherBone.data(), 4 } };
		cache.CaptureEvaluatedIndexed(newLayout, readSlot);
		Check(cache.Base(4) && Near(cache.Base(4)[12], 20.0f),
			"skeleton layout reset clears prior joint-indexed write records on the same 1P root");
	}

	// A compose-time rebind must invalidate even before the engine revision counter advances.
	{
		OSF::Animation::LiveBasePose::Evaluation evaluated;
		evaluated.Mark(12, 4);
		Check(evaluated.IsCurrent(12, 4), "current binding accepts its post-engine evaluation");
		Check(!evaluated.IsCurrent(12, 5),
			"compose-time rebind cannot capture under the previous binding authorization");
		evaluated.Mark(13, 5);
		Check(evaluated.IsCurrent(13, 5),
			"new binding becomes capture-ready after its own post-engine evaluation");
	}

	{
		namespace BoneMask = OSF::Animation::BoneMask;
		const auto* upper = BoneMask::Find("upperBody");
		Check(upper != nullptr && upper == BoneMask::Find("UPPERBODY") && upper->id == "upperBody",
			"mask lookup is case-insensitive and returns the canonical id");
		Check(BoneMask::Find("torso") == nullptr, "an unknown mask name resolves to null");
		Check(upper && upper->feathered &&
			Near(upper->weights.at("c_spine"), 0.25f) &&
			Near(upper->weights.at("c_spine1"), 0.5f) &&
			Near(upper->weights.at("c_spine2"), 0.75f) &&
			Near(upper->weights.at("c_chest"), 1.0f),
			"upperBody feathers the spine seam up to a full-weight chest");
		Check(upper && upper->weights.contains("l_wrist") && upper->weights.contains("r_clavicle") &&
			upper->weights.contains("c_head") && upper->weights.contains("weapon") &&
			!upper->weights.contains("c_hips") && !upper->weights.contains("l_thigh") &&
			!upper->weights.contains("directat"),
			"upperBody covers both arm chains + head/weapon and excludes the lower body");
		const auto* arms = BoneMask::Find("arms");
		Check(arms && !arms->feathered && arms->weights.contains("l_clavicle") &&
			arms->weights.contains("r_index2") && !arms->weights.contains("c_spine"),
			"arms is a hard clavicle-down mask with no spine seam");
		const auto* leftArm = BoneMask::Find("leftArm");
		Check(leftArm && leftArm->weights.contains("l_biceps") && leftArm->weights.contains("weaponleft") &&
			!leftArm->weights.contains("r_biceps") && !leftArm->weights.contains("weapon"),
			"leftArm stays one-sided");
		const auto* lower = BoneMask::Find("lowerBody");
		Check(lower && !lower->feathered && lower->weights.contains("c_hips") &&
			lower->weights.contains("r_toe") && !lower->weights.contains("com") &&
			!lower->weights.contains("l_clavicle"),
			"lowerBody covers hips-down and leaves COM/root motion engine-driven");
		for (const auto& mask : BoneMask::All()) {
			bool weightsValid = true;
			for (const auto& [bone, weight] : mask.weights) {
				weightsValid = weightsValid && weight > 0.0f && weight <= 1.0f &&
					bone == BoneMask::detail::Lower(bone);
			}
			Check(weightsValid, "every mask entry is lowercased with a weight in (0, 1]");
		}
		Check(BoneMask::KnownList().find("upperBody") != std::string::npos,
			"the diagnostic known-mask list names the canonical ids");
	}

	// Procedural twist-bone derivation (Starfield skeleton.rig boneType=1).
	{
		constexpr float kDeg = std::numbers::pi_v<float> / 180.0f;
		const auto checkXRotation = [](const Matrix& a_matrix, float a_radians, const char* a_message) {
			const float c = std::cos(a_radians);
			const float s = std::sin(a_radians);
			Check(Near(a_matrix[0], 1.0f) && Near(a_matrix[1], 0.0f) && Near(a_matrix[2], 0.0f) &&
				Near(a_matrix[5], c) && Near(a_matrix[6], s) && Near(a_matrix[9], -s) && Near(a_matrix[10], c),
				a_message);
		};

		// Rest-pose driver leaves the twist bone at its reference rotation and preserves translation/padding/scale.
		{
			const Matrix driverRef = Transform(Normalize({ 0.855f, -0.126f, 0.499f, 0.055f }), 0.194f, 0.0f, 0.0f);
			const Matrix twistRef = Transform({}, 0.020f, 0.0f, 0.0f);
			Matrix twistSlot = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 0.7f), 0.020f, 0.003f, -0.004f, 1.35f);
			twistSlot[3] = 5.0f;
			twistSlot[7] = 6.0f;
			twistSlot[11] = 7.0f;
			ApplyTwistBone(twistSlot.data(), twistRef.data(), driverRef.data(), driverRef.data(), -0.80f);
			checkXRotation(twistSlot, 0.0f, "rest driver keeps twist bone at reference rotation");
			Check(Near(twistSlot[12], 0.020f) && Near(twistSlot[13], 0.003f) && Near(twistSlot[14], -0.004f) &&
				Near(twistSlot[15], 1.35f) && twistSlot[3] == 5.0f && twistSlot[7] == 6.0f && twistSlot[11] == 7.0f,
				"twist derivation preserves translation, padding, and scale");
		}

		// Child counter-twist (R_Biceps_Twist -0.80 / R_Biceps_Twist1 -0.50) under real Starfield bind pose,
		// large swing (> 90 deg) and large axial twist (+105 deg and -96 deg).
		{
			const Quat bind = Normalize({ 0.855f, -0.126f, 0.499f, 0.055f });
			const Matrix driverRef = Transform(bind, 0.194f, 0.0f, 0.0f);
			const Matrix twistRef = Transform({}, 0.020f, 0.0f, 0.0f);
			const Quat swing = AxisAngle(0.0f, 0.6f, 0.8f, 115.0f * kDeg);
			for (const float twistDeg : { 105.0f, -96.0f, 170.0f, -170.0f }) {
				const Quat track = Multiply(swing, AxisAngle(1.0f, 0.0f, 0.0f, twistDeg * kDeg));
				const Matrix driverPose = Transform(Multiply(bind, track), 0.194f, 0.0f, 0.0f);

				Matrix upperTwist = twistRef;
				ApplyTwistBone(upperTwist.data(), twistRef.data(), driverRef.data(), driverPose.data(), -0.80f);
				checkXRotation(upperTwist, -0.80f * twistDeg * kDeg,
					"biceps counter-twist (-0.80) matches exact -80% of axial roll under large swing");

				Matrix midTwist = twistRef;
				ApplyTwistBone(midTwist.data(), twistRef.data(), driverRef.data(), driverPose.data(), -0.50f);
				checkXRotation(midTwist, -0.50f * twistDeg * kDeg,
					"mid-biceps counter-twist (-0.50) matches exact -50% of axial roll under large swing");

				// Verify composed local rotation in clavicle space has only 20% residual twist vs pure swing.
				const Quat composed = Multiply(track, MatrixToUnitQuat(upperTwist.data()));
				Quat residual = Multiply(InverseUnit(swing), composed);
				if (residual.w < 0.0f) {
					residual = { -residual.w, -residual.x, -residual.y, -residual.z };
				}
				const float residualAngle = 2.0f * std::atan2(residual.x, residual.w);
				Check(Near(residualAngle, 0.20f * twistDeg * kDeg, 1e-3f),
					"R_Biceps * R_Biceps_Twist leaves exactly 20% residual roll relative to pure swing");
			}
		}

		// Sibling co-twist (R_Wrist_Twist* +0.30 / +0.50 / +0.90) follows driver twist positively.
		{
			const Quat bind = Normalize({ 0.997f, 0.061f, 0.012f, 0.042f });
			const Matrix driverRef = Transform(bind, 0.240f, 0.0f, 0.0f);
			const Matrix twistRef = Transform({}, 0.125f, -0.006f, 0.004f);
			const Quat swing = AxisAngle(0.0f, 0.0f, 1.0f, 40.0f * kDeg);
			const Quat track = Multiply(swing, AxisAngle(1.0f, 0.0f, 0.0f, 60.0f * kDeg));
			const Matrix driverPose = Transform(Multiply(bind, track), 0.240f, 0.0f, 0.0f);
			for (const float w : { 0.30f, 0.50f, 0.90f }) {
				Matrix out = twistRef;
				ApplyTwistBone(out.data(), twistRef.data(), driverRef.data(), driverPose.data(), w);
				checkXRotation(out, w * 60.0f * kDeg, "wrist sibling twist scales driver roll positively");
			}
		}

		// Non-identity twist reference composes twistRef * rotX(weight * theta).
		{
			const Quat twistRefQ = AxisAngle(0.0f, 0.0f, 1.0f, 30.0f * kDeg);
			const Matrix twistRef = Transform(twistRefQ);
			const Matrix driverRef = Transform();
			const Matrix driverPose = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 80.0f * kDeg));
			Matrix out = twistRef;
			ApplyTwistBone(out.data(), twistRef.data(), driverRef.data(), driverPose.data(), -0.50f);
			const Quat expected = Multiply(twistRefQ, AxisAngle(1.0f, 0.0f, 0.0f, -40.0f * kDeg));
			const Quat actual = MatrixToUnitQuat(out.data());
			const float dot = std::abs(expected.w * actual.w + expected.x * actual.x +
				expected.y * actual.y + expected.z * actual.z);
			Check(Near(dot, 1.0f, 1e-4f), "non-identity twist reference composes as twistRef * twistDelta");
		}

		// Pure 180-degree swing singularity (w=0, x=0) produces finite zero-twist output without NaN.
		{
			const Matrix ref = Transform();
			const Matrix flipped = Transform(AxisAngle(0.0f, 1.0f, 0.0f, std::numbers::pi_v<float>));
			Matrix out = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 0.4f));
			ApplyTwistBone(out.data(), ref.data(), ref.data(), flipped.data(), -0.80f);
			bool allFinite = true;
			for (float v : out) allFinite = allFinite && std::isfinite(v);
			Check(allFinite, "180-degree pure swing produces finite twist output");
			checkXRotation(out, 0.0f, "180-degree pure swing falls back to zero twist");
		}

		// Zero or non-finite weight leaves the twist slot untouched.
		{
			const Matrix ref = Transform();
			const Matrix posed = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 90.0f * kDeg));
			const Matrix sentinel = Transform(AxisAngle(0.0f, 1.0f, 0.0f, 0.35f), 1.0f, 2.0f, 3.0f);
			for (const float w : { 0.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
				Matrix out = sentinel;
				ApplyTwistBone(out.data(), ref.data(), ref.data(), posed.data(), w);
				Check(out == sentinel, "zero or non-finite twist weight leaves slot untouched");
			}
		}

		// Precomputed-quaternion overload matches the matrix overload across arbitrary bind/driver poses.
		{
			const Quat twistRefQ = Normalize({ 0.92f, -0.15f, 0.25f, 0.26f });
			const Quat driverBindQ = Normalize({ 0.855f, -0.126f, 0.499f, 0.055f });
			const Matrix twistRefM = Transform(twistRefQ, 0.02f, -0.01f, 0.005f);
			const Matrix driverRefM = Transform(driverBindQ, 0.194f, 0.0f, 0.0f);
			const Quat swing = AxisAngle(0.0f, 0.6f, 0.8f, 110.0f * kDeg);
			const Quat track = Multiply(swing, AxisAngle(1.0f, 0.0f, 0.0f, -85.0f * kDeg));
			const Matrix driverPose = Transform(Multiply(driverBindQ, track), 0.194f, 0.0f, 0.0f);

			Matrix fromMatrices = twistRefM;
			Matrix fromQuats = twistRefM;
			ApplyTwistBone(fromMatrices.data(), twistRefM.data(), driverRefM.data(), driverPose.data(), -0.80f);
			ApplyTwistBone(fromQuats.data(), twistRefQ, InverseUnit(driverBindQ), driverPose.data(), -0.80f);
			bool allMatch = true;
			for (std::size_t i = 0; i < 16; ++i) {
				if (!Near(fromMatrices[i], fromQuats[i], 1e-5f)) allMatch = false;
			}
			Check(allMatch, "precomputed-quat ApplyTwistBone matches matrix overload");
		}
	}

	// Teardown head-release policy and exit-blend shortest-arc reseeding.
	{
		Check(!ShouldReleaseHeadOnFadeOut(/*anchored*/ false, /*isPlayer*/ true),
			"followActor player keeps C_Head bound through fade-out");
		Check(!ShouldReleaseHeadOnFadeOut(/*anchored*/ true, /*isPlayer*/ true),
			"anchored player keeps C_Head bound through fade-out");
		Check(!ShouldReleaseHeadOnFadeOut(/*anchored*/ false, /*isPlayer*/ false),
			"followActor NPC keeps C_Head bound through fade-out");
		Check(ShouldReleaseHeadOnFadeOut(/*anchored*/ true, /*isPlayer*/ false),
			"anchored NPC releases C_Head immediately on teardown");

		// A full-weight override frame clears stale blend-in hemisphere continuity so a later
		// fade-out picks the shortest arc to a newly turned live look-at pose.
		constexpr float kDeg = std::numbers::pi_v<float> / 180.0f;
		OverrideBlendState continuity;
		Matrix out{};
		const Matrix liveStart = Transform();
		const Matrix animStart = Transform();
		Check(WriteOverrideTransition(out.data(), liveStart.data(), animStart.data(), nullptr, 0.5f, 1.0f, &continuity),
			"blend-in seeds continuity state");
		Check(continuity.incoming.valid, "blend-in marks continuity active");
		Check(WriteOverrideTransition(out.data(), liveStart.data(), animStart.data(), nullptr, 1.0f, 1.0f, &continuity),
			"steady full-weight frame writes sampled pose");
		Check(!continuity.incoming.valid, "full-weight frame clears stale blend-in continuity");

		const Matrix liveLookLeft = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 100.0f * kDeg));
		const Matrix animLookRight = Transform(AxisAngle(0.0f, 0.0f, 1.0f, -100.0f * kDeg));
		Check(WriteOverrideTransition(out.data(), liveLookLeft.data(), animLookRight.data(), nullptr, 0.5f, 1.0f, &continuity),
			"fade-out blends from exit pose toward turned live look-at");
		const Quat mid = MatrixToUnitQuat(out.data());
		// Shortest arc between +100 deg and -100 deg crosses 180 deg (cos(90 deg)=0), not 0 deg.
		Check(std::abs(mid.w) < 0.05f && std::abs(std::abs(mid.z) - 1.0f) < 0.05f,
			"fade-out after full-weight playback takes the shortest arc rather than a stale blend-in hemisphere");
	}

	// Lower-body mask classification and actor playback flags for sibling locomotion coexistence.
	{
		using namespace OSF::Animation::BoneMask;
		using namespace OSF::API::ActorPlaybackFlags;

		Check(DrivesLowerBody(nullptr), "unmasked (full-body) playback drives the lower body");
		Check(DrivesLowerBody(Find("lowerBody")), "lowerBody mask drives the lower body");
		Check(!DrivesLowerBody(Find("upperBody")), "upperBody mask leaves the lower body free");
		Check(!DrivesLowerBody(Find("arms")), "arms mask leaves the lower body free");
		Check(!DrivesLowerBody(Find("leftArm")), "leftArm mask leaves the lower body free");
		Check(!DrivesLowerBody(Find("rightArm")), "rightArm mask leaves the lower body free");
		Check(!DrivesLowerBody(Find("hands")), "hands mask leaves the lower body free");

		Check(IsLowerBodyBone("root") && IsLowerBodyBone("com") && IsLowerBodyBone("c_hips") &&
			IsLowerBodyBone("c_waist") && IsLowerBodyBone("l_thigh") && IsLowerBodyBone("r_foot"),
			"lower-body bone classifier catches root, pelvis, and leg joints");
		Check(!IsLowerBodyBone("c_spine") && !IsLowerBodyBone("c_chest") &&
			!IsLowerBodyBone("c_head") && !IsLowerBodyBone("r_biceps") && !IsLowerBodyBone("r_wrist"),
			"lower-body bone classifier excludes upper-body and arm joints");

		Check(!OSF::API::BlocksThirdPersonLocomotion(kNone), "idle playback does not block locomotion");
		Check(!OSF::API::BlocksThirdPersonLocomotion(kPlaying),
			"unanchored unlocked 3P upper-body overlay does not block locomotion");
		Check(!OSF::API::BlocksThirdPersonLocomotion(kPlaying | kFirstPerson),
			"unanchored unlocked 1P overlay does not set third-person locomotion block flags");
		Check(OSF::API::BlocksThirdPersonLocomotion(kPlaying | kDrivesLowerBody),
			"full-body or lowerBody playback blocks third-person locomotion");
		Check(OSF::API::BlocksThirdPersonLocomotion(kPlaying | kAnchored),
			"anchored playback blocks third-person locomotion even with an upper-body mask");
		Check(OSF::API::BlocksThirdPersonLocomotion(kPlaying | kLocksPlayerInput),
			"input-locked playback blocks third-person locomotion");
		Check(OSF::API::BlocksThirdPersonLocomotion(kLocksPlayerInput),
			"standalone player input lock blocks third-person locomotion");
		const auto firstPerson = OSF::API::detail::GraphPlaybackFlags(true, true, true);
		Check(firstPerson == (kPlaying | kFirstPerson), "1P unmasked playback in an anchored session owns only its viewmodel");
		Check(OSF::API::BlocksThirdPersonLocomotion(firstPerson | kLocksPlayerInput), "explicit input lock still applies to 1P");
		Check(OSF::API::detail::GraphPlaybackFlags(false, true, true) == (kPlaying | kAnchored | kDrivesLowerBody),
			"3P playback still reports world and lower-body ownership");
	}
	{
		OSF::Player::InputLockState state;
		bool layerReady = false;
		std::vector<bool> writes;
		const auto update = [&](bool owned, bool saving) {
			return state.Update(owned, saving, [&] { return layerReady; }, [&](bool disabled) {
				Check(state.applied.load() != disabled, "input query changes only after writing the movement layer");
				writes.push_back(disabled);
			});
		};
		Check(!update(true, false) && !state.applied.load() && !state.owned, "failed lock acquisition remains retryable");
		layerReady = true;
		Check(update(true, false) && state.applied.load(), "successful retry publishes the input lock");
		Check(update(true, true) && !state.applied.load() && state.owned, "save temporarily restores movement");
		Check(update(true, false) && state.applied.load(), "save end resumes a held lock");
		Check(update(false, false) && !state.applied.load(), "release restores movement");
		Check(update(false, true) && update(true, true) && !state.applied.load(), "lock acquired during a save waits for save end");
		Check(update(false, true) && update(false, false) && !state.applied.load(), "release during a save cancels reapplication");
		Check(writes == std::vector<bool>{true, false, true, false}, "input-layer transitions occur once");
	}
	{
		// Optional menu suppression (Tab/DataMenu + Inventory) follows scene ownership & save suspension.
		OSF::Player::InputLockState state;
		std::vector<bool> baseWrites;
		std::vector<bool> menuWrites;
		const auto update = [&](bool owned, bool saving, bool suppressMenu) {
			return state.Update(owned, saving, suppressMenu,
				[] { return true; },
				[&](bool d) { baseWrites.push_back(d); },
				[&](bool m) { menuWrites.push_back(m); });
		};
		Check(update(false, false, true) && !state.applied.load() && !state.menuApplied.load(),
			"menu suppression stays dormant while no scene owns the player lock");
		Check(update(true, false, true) && state.applied.load() && state.menuApplied.load(),
			"engaging scene lock activates requested menu suppression");
		Check(update(true, true, true) && !state.applied.load() && !state.menuApplied.load(),
			"save window suspends both base lock and menu suppression");
		Check(update(true, false, true) && state.applied.load() && state.menuApplied.load(),
			"save end restores both base lock and menu suppression");
		Check(update(true, false, false) && state.applied.load() && !state.menuApplied.load(),
			"clearing menu suppression mid-scene keeps base movement lock active");
		Check(update(false, false, false) && !state.applied.load() && !state.menuApplied.load(),
			"scene release clears base lock cleanly");
		Check(baseWrites == std::vector<bool>{ true, false, true, false }, "base writes track ownership/save transitions");
		Check(menuWrites == std::vector<bool>{ true, false, true, false }, "menu writes track active suppression transitions");
	}

	// Smoothstep easing and velocity-preserving dead-blending for responsive transitions.
	{
		Check(Near(SmoothStep(-0.5f), 0.0f) && Near(SmoothStep(0.0f), 0.0f) &&
			Near(SmoothStep(0.5f), 0.5f) && Near(SmoothStep(1.0f), 1.0f) &&
			Near(SmoothStep(1.5f), 1.0f) && Near(SmoothStep(std::numeric_limits<float>::quiet_NaN()), 0.0f),
			"SmoothStep clamps cleanly and hits 0/0.5/1");
		Check(SmoothStep(0.25f) < 0.25f && SmoothStep(0.75f) > 0.75f,
			"SmoothStep eases gently out of 0 and into 1");

		// Linear + angular velocity capture and exact C0/C1 continuity at t = 0.
		const Matrix prev = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 0.20f), 0.0f, 0.0f, 1.00f);
		const Matrix curr = Transform(AxisAngle(0.0f, 0.0f, 1.0f, 0.30f), 0.0f, 0.0f, 1.02f);
		const PoseVelocity vel = ComputePoseVelocity(prev.data(), curr.data(), 0.02f);
		Check(Near(vel.vz, 1.0f, 1e-3f) && Near(vel.vx, 0.0f) && Near(vel.vy, 0.0f),
			"linear velocity matches displacement/dt with zero drift on stationary axes");
		Check(Near(vel.wz, 5.0f, 1e-2f) && Near(vel.wx, 0.0f, 1e-3f) && Near(vel.wy, 0.0f, 1e-3f),
			"angular velocity matches rotation/dt around Z");

		Matrix atZero{};
		ExtrapolateDeadBlend(atZero.data(), curr.data(), vel, 0.0f, 0.28f);
		Check(atZero == curr, "dead-blend extrapolation at t=0 preserves pose byte-for-byte");

		Matrix early{};
		ExtrapolateDeadBlend(early.data(), curr.data(), vel, 0.001f, 0.28f);
		Check(Near((early[14] - curr[14]) / 0.001f, vel.vz, 0.05f),
			"dead-blend extrapolation preserves outgoing linear velocity at t=0+");

		// Reversal apex: outgoing moves upward (+1 m/s) while target immediately moves downward (-1 m/s).
		// Dead-blending smoothly decelerates to a slight apex above 1.02 before reversing downward.
		float peakZ = curr[14];
		float prevZ = curr[14];
		float maxStep = 0.0f;
		constexpr float blendDur = 0.28f;
		for (int step = 1; step <= 28; ++step) {
			const float t = step * 0.01f;
			Matrix ghost{}, incoming = Transform({}, 0.0f, 0.0f, curr[14] - 1.0f * t), blended{};
			ExtrapolateDeadBlend(ghost.data(), curr.data(), vel, t, blendDur);
			WriteOverrideTransition(blended.data(), incoming.data(), incoming.data(), ghost.data(),
				SmoothStep(t / blendDur), 1.0f);
			peakZ = std::max(peakZ, blended[14]);
			maxStep = std::max(maxStep, std::abs(blended[14] - prevZ));
			prevZ = blended[14];
		}
		Check(peakZ > curr[14] + 0.005f && peakZ < curr[14] + 0.06f,
			"dead-blending creates a bounded weighty turnaround apex on velocity reversal");
		Check(Near(prevZ, curr[14] - blendDur, 1e-3f) && maxStep < 0.025f,
			"dead-blending arrives smoothly onto the moving target pose with no jump");

		// Extreme spike / degenerate dt safely clamps and never produces non-finite values.
		const Matrix teleport = Transform(AxisAngle(1.0f, 0.0f, 0.0f, 1.5f), 50.0f, 0.0f, 0.0f);
		const PoseVelocity badDt = ComputePoseVelocity(prev.data(), teleport.data(), 0.0001f);
		Check(!badDt.NonZero(), "tiny dt produces zero velocity");
		const PoseVelocity spike = ComputePoseVelocity(prev.data(), teleport.data(), 0.016f);
		Matrix clamped{};
		ExtrapolateDeadBlend(clamped.data(), teleport.data(), spike, 1.0f, 0.28f);
		Check(clamped[12] - teleport[12] <= 0.0601f && std::isfinite(clamped[0]),
			"velocity spikes clamp to bounded coast distance");

		// Prepared blend source preserves per-joint velocities across teardown.
		OSF::Animation::BlendSource::Prepared<Matrix> preparedVel;
		const std::vector<Matrix> poses{ curr };
		const std::vector<std::uint8_t> driven{ 1 };
		const std::vector<PoseVelocity> vels{ vel };
		Check(preparedVel.Capture(poses, driven, &vels), "prepared source accepts velocities");
		std::vector<Matrix> outPoses;
		std::vector<std::uint8_t> outDriven;
		std::vector<PoseVelocity> outVels;
		Check(preparedVel.Consume(1, outPoses, outDriven, &outVels) && outVels.size() == 1 && Near(outVels[0].vz, vel.vz),
			"prepared source hands off velocities intact");
	}

	return Finish("Additive pose");
}
