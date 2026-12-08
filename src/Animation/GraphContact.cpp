#include "Animation/Graph.h"
#include "Animation/FootPlant.h"
#include "Animation/HandDigit.h"
#include "Animation/ClipContact.h"
#include "Animation/SegmentAim.h"
#include "Util/StringUtil.h"
#include "Scene/ContactAlignment.h"
#include "Scene/ContactSegment.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include <spdlog/spdlog.h>

namespace OSF::Animation
{
	namespace
	{
		constexpr std::uint16_t missing = UINT16_MAX;
		using Clock = ContactTracking::Clock;

		float Smooth(float x)
		{
			x = std::clamp(x, 0.0f, 1.0f);
			return x * x * (3.0f - 2.0f * x);
		}

		float WindowWeight(const ContactAlignmentSpec& spec, float phase)
		{
			if (phase < spec.start || phase > spec.end) return 0.0f;
			if (spec.start == 0.0f && spec.end == 1.0f) return 1.0f;
			const float ramp = (spec.end - spec.start) * 0.18f;
			return Smooth(std::min(phase - spec.start, spec.end - phase) / ramp);
		}

		std::array<std::uint16_t, 3> FindBones(const RE::BGSModelNode& model, const std::array<const std::string*, 3>& names)
		{
			std::array<std::uint16_t, 3> slots{missing, missing, missing};
			std::array<bool, 3> ambiguous{};
			for (const auto& entry : model.nodes) {
				if (!entry.node || entry.rigIndex >= model.rigBoneCount) continue;
				const char* name = entry.node->name.c_str();
				if (!name) continue;
				for (std::size_t i = 0; i < names.size(); ++i) {
					if (names[i]->empty() || _stricmp(name, names[i]->c_str()) != 0) continue;
					if (slots[i] != missing && slots[i] != entry.rigIndex) ambiguous[i] = true;
					slots[i] = entry.rigIndex;
				}
			}
			for (std::size_t i = 0; i < slots.size(); ++i) if (ambiguous[i]) slots[i] = missing;
			return slots;
		}

		int SourceJoint(const OzzSkeleton& rig, const std::string& name)
		{
			int match = -1;
			const auto names = rig.data->joint_names();
			const auto parents = rig.data->joint_parents();
			// A flat HumanExportRoot GLB has no authored parent chain to sample.
			if (std::none_of(parents.begin(), parents.end(), [](auto parent) { return parent >= 0; }) &&
				std::any_of(names.begin(), names.end(), [](const char* joint) { return _stricmp(joint, "HumanExportRoot") == 0; })) return -1;
			for (int i = 0; i < rig.data->num_joints(); ++i) {
				if (_stricmp(names[i], name.c_str()) != 0) continue;
				if (match >= 0) return -1;
				match = i;
			}
			return match;
		}

		std::optional<RE::NiPoint3> MarkerPosition(const RE::BGSModelNode& model,
			const ContactBones& bones, const RE::NiPoint3& offset, bool& midpoint)
		{
			if (!model.rig || !model.rig->world || !model.rig->world->data) return {};
			const auto* world = model.rig->world->data;
			const auto [base, top, bottom] = bones.indices;
			midpoint = top < model.rigBoneCount && bottom < model.rigBoneCount && top != bottom;
			if (midpoint) return (world[top].translate + world[bottom].translate) * 0.5f;
			if (base >= model.rigBoneCount) return {};
			const auto& t = world[base];
			// The engine composes these Ni transforms as row vectors, including uniform actor scale.
			const auto& r = t.rotate.entry;
			return RE::NiPoint3{
				t.translate.x + t.scale * (offset.x * r[0].x + offset.y * r[1].x + offset.z * r[2].x),
				t.translate.y + t.scale * (offset.x * r[0].y + offset.y * r[1].y + offset.z * r[2].y),
				t.translate.z + t.scale * (offset.x * r[0].z + offset.y * r[1].z + offset.z * r[2].z)
			};
		}
	}

	// Compose the actual live rig ancestors. An exported GLB can omit intermediate
	// joints or use a flat hierarchy, so its parent indices are unsuitable here.
	static std::optional<FootPlant::Transform> ParentWorld(const RE::BGSModelNode& model,
		std::uint16_t thigh, const FootPlant::Transform& root)
	{
		const auto& rig = *model.rig;
		const unsigned roots = unsigned(model.rootGroupA) + model.rootGroupB;
		if (!roots || roots > model.rigBoneCount || !rig.parents) return {};
		const auto isRoot = [&](std::uint16_t slot) {
			if (!rig.order) return slot < roots;
			return std::find(rig.order, rig.order + roots, slot) != rig.order + roots;
		};
		FootPlant::Transform ancestors;
		auto child = thigh;
		for (unsigned depth = 0; depth < model.rigBoneCount; ++depth) {
			if (isRoot(child)) return FootPlant::Compose(root, ancestors);
			const auto parent = rig.parents[child];
			if (parent >= model.rigBoneCount || parent == child) return {};
			const auto local = FootPlant::Read(rig.local->data[parent]);
			if (!local) return {};
			ancestors = FootPlant::Compose(*local, ancestors);
			child = parent;
		}
		return {};
	}

	void Graph::PrepareComposeContact(
		const RE::BGSModelNode& a_model,
		bool                    a_stamped,
		bool                    a_hasParent,
		ParticipantPlacement&   a_ioPlacement,
		ComposeContactState&    a_out)
	{
		if (!a_stamped || !a_hasParent || !participant.playbackSession ||
			!participant.playbackSession->stages[participant.appliedStage].contactAlignment) {
			return;
		}
		a_out.frame = PrepareContact(a_model);
		if (a_out.frame.playback) {
			a_out.active = true;
			a_ioPlacement.x += a_out.frame.applied.x;
			a_ioPlacement.y += a_out.frame.applied.y;
			a_ioPlacement.z += a_out.frame.applied.z;
		}
	}

	void Graph::ApplyComposeContact(
		const RE::BGSModelNode& a_model,
		const RE::NiTransform&  a_root,
		const RE::NiPoint3&     a_logicalWorld,
		bool                    a_stamped,
		ComposeContactState&    a_io)
	{
		if (a_io.frame.playback && a_io.frame.aimAt) {
			AimContactSegment(a_model, a_root, a_io.frame);
		}
		if (a_io.frame.playback &&
			(a_io.frame.applied.x != 0.0f || a_io.frame.applied.y != 0.0f || a_io.frame.applied.z != 0.0f)) {
			PlantContactFeet(a_model, a_root, a_logicalWorld, a_io.frame);
		}
		if (a_stamped && participant.playbackSession &&
			participant.playbackSession->stages[participant.appliedStage].handContact) {
			ApplyHandContact(a_model, a_root, a_io.handEdits);
			if (a_io.handEdits.front().locals) {
				a_io.active = true;
			}
		}
	}

	void Graph::FinishComposeContact(
		const RE::BGSModelNode&    a_model,
		bool                       a_stillOwned,
		const ComposeContactState& a_state)
	{
		RestoreContactAim(a_model, a_state.frame);
		if (a_model.rig && a_model.rig->local) {
			for (const auto& edit : a_state.handEdits) {
				edit.Restore(a_model.rig->local->data, a_model.rigBoneCount);
			}
		}
		if (a_state.frame.playback && a_stillOwned) {
			ObserveContact(a_model, a_state.frame);
		}
	}

	void Graph::ApplyHandContact(const RE::BGSModelNode& model, const RE::NiTransform& rootSlot, HandEdits& edits)
	{
		const auto& stage = participant.playbackSession->stages[participant.appliedStage];
		const auto& spec = *stage.handContact;
		const bool  surface = static_cast<size_t>(participant.participantIndex) == spec.surfaceRole;
		if ((!surface && static_cast<size_t>(participant.participantIndex) != spec.handRole) || !model.active ||
			!rig.Matches(model, /*a_requireParents*/ true) || !layer.hasPose ||
			stage.duration <= 0 || layer.blendPhase == BlendPhase::kOut)
			return;
		const auto root = FootPlant::Read(rootSlot);
		if (!root)
			return;
		auto& handBinding = participant.handBinding;
		const bool fresh = handBinding.playback != participant.playbackSession->playbackId ||
			handBinding.stage != participant.appliedStage || handBinding.revision != rig.bindingRevision;
		if (fresh) {
			const std::string empty;
			const auto resolveJoints = [&](const std::array<std::string, 3>& names) {
				std::array<std::uint16_t, 3> out{ UINT16_MAX, UINT16_MAX, UINT16_MAX };
				const auto& jointMap = layer.skeleton->jointMap;
				for (size_t i = 0; i < names.size(); ++i) {
					if (const auto it = jointMap.find(Util::ToLower(names[i])); it != jointMap.end())
						out[i] = it->second;
				}
				return out;
			};
			handBinding.revision = rig.bindingRevision;
			handBinding.stage = participant.appliedStage;
			handBinding.playback = participant.playbackSession->playbackId;
			handBinding.bones = surface
				? FindBones(model, { &spec.surfaceBone, &empty, &empty })
				: FindBones(model, { &spec.chain[0], &spec.chain[1], &spec.chain[2] });
			handBinding.joints = surface
				? std::array<std::uint16_t, 3>{ UINT16_MAX, UINT16_MAX, UINT16_MAX }
				: resolveJoints(spec.chain);
			handBinding.patchRevision = 0;
			handBinding.digitCount = 0;
			if (!surface) {
				const size_t n = std::min(spec.digits.size(), handBinding.digits.size());
				handBinding.digitCount = static_cast<std::uint8_t>(n);
				for (size_t d = 0; d < n; ++d) {
					const auto& digit = spec.digits[d];
					handBinding.digits[d] = {
						FindBones(model, { &digit.chain[0], &digit.chain[1], &digit.chain[2] }),
						resolveJoints(digit.chain),
						0.0f
					};
				}
			}
		}
		const auto [upper, lower, wrist] = handBinding.bones;
		auto&            tracking = participant.playbackSession->contactTracking;
		std::scoped_lock lock(tracking.lock);
		auto&            hand = tracking.hand;
		if (hand.stage != participant.appliedStage)
			return;
		if (surface && fresh)
			hand.sample.reset();
		if (upper >= model.rigBoneCount)
			return;
		const auto parent = ParentWorld(model, upper, *root);
		auto*      locals = model.rig->local->data;
		const auto first = FootPlant::Read(locals[upper]);
		if (!parent || !first)
			return;
		const float phase = std::clamp(layer.lastSessionTick.time / stage.duration, 0.f, 1.f);
		const auto  now = Clock::now();
		using namespace FootPlant;
		auto vec = [](const RE::NiPoint3& p) { return Float3{ p.x, p.y, p.z }; };
		auto point = [](Float3 p) { return RE::NiPoint3{ p.x, p.y, p.z }; };
		if (surface) {
			const auto bone = Compose(*parent, *first);
			const auto contactPoint = bone.Point(vec(spec.center) + vec(spec.normal) * (hand.depth + spec.clearance));
			const auto normal = TransformVector(bone.rotation, vec(spec.normal));
			const auto tangent = Normalize(Cross(vec(spec.normal), std::abs(spec.normal.x) < .8f ? Float3::x_axis() : Float3::y_axis()));
			const auto bitangent = Cross(vec(spec.normal), tangent);
			hand.tangent = point(TransformVector(bone.rotation, tangent));
			hand.bitangent = point(TransformVector(bone.rotation, bitangent));
			hand.scale = bone.scale;
			if (const auto& patch = hand.patch; patch && !spec.handProbes.empty()) {
				if (fresh || handBinding.patchRevision != hand.patchRevision) {
					handBinding.patchRevision = hand.patchRevision;
					handBinding.skinBones.clear();
					for (const auto& name : patch->bones) {
						const std::string empty;
						handBinding.skinBones.push_back(FindBones(model, { &name, &empty, &empty })[0]);
					}
					handBinding.skinPose.resize(patch->bones.size());
				}
				for (size_t i = 0; i < patch->bones.size(); ++i) {
					const auto idx = handBinding.skinBones[i];
					auto&      pose = handBinding.skinPose[i];
					pose.reset();
					if (idx >= model.rigBoneCount)
						continue;
					const auto base = ParentWorld(model, idx, *root), local = Read(locals[idx]);
					if (base && local)
						pose = Compose(*base, *local);
				}
				hand.posed.resize(patch->vertices.size());
				for (size_t i = 0; i < patch->vertices.size(); ++i) {
					const auto& v = patch->vertices[i];
					Float3      position = Float3::zero();
					float       sum = 0;
					for (const auto& w : v.weights) {
						const auto& pose = handBinding.skinPose[w.joint];
						if (pose) {
							position = position + pose->Point(vec(w.local)) * w.weight;
							sum += w.weight;
						}
					}
					position = position + bone.Point(vec(v.bind)) * std::max(0.f, 1.f - sum);
					const auto relative = bone.InverseDirection(position - contactPoint);
					hand.posed[i] = { Dot(relative, tangent), Dot(relative, bitangent), Dot(relative, vec(spec.normal)) };
				}
			} else
				hand.posed.clear();
			hand.sample = ContactTracking::SurfaceSample{ point(contactPoint), point(normal), phase, now };
			return;
		}
		if (!hand.sample || now - hand.sample->measured > std::chrono::milliseconds(150) || std::abs(hand.sample->phase - phase) * stage.duration > .12f || phase < spec.start || phase > spec.end || lower >= model.rigBoneCount || wrist >= model.rigBoneCount ||
			model.rig->parents[lower] != upper || model.rig->parents[wrist] != lower)
			return;
		// A partial or additive clip can leave a joint under vanilla control.
		const auto driven = [&](const std::array<std::uint16_t, 3>& joints, const std::array<std::uint16_t, 3>& bones) {
			for (size_t i = 0; i < joints.size(); ++i) {
				const auto joint = joints[i];
				if (joint >= layer.displayedDriven.size() || !layer.displayedDriven[joint] || rig.rigIndexByJoint[joint] != bones[i])
					return false;
			}
			return true;
		};
		if (!driven(handBinding.joints, handBinding.bones))
			return;
		const auto second = Read(locals[lower]), tip = Read(locals[wrist]);
		if (!second || !tip)
			return;
		if (!std::isfinite(parent->scale) || parent->scale <= 1e-5f ||
			!std::isfinite(hand.scale) || hand.scale <= 1e-5f)
			return;
		const auto elbow = Compose(*first, *second), end = Compose(elbow, *tip);
		const auto contactPoint = parent->InverseDirection(vec(hand.sample->point) - parent->position);
		const auto normal = Normalize(parent->InverseDirection(vec(hand.sample->normal)));
		if (!Finite(contactPoint) || !Finite(normal))
			return;
		float      weight = 1.f;
		if (layer.blendPhase == BlendPhase::kIn && layer.blendDuration > 0)
			weight = Smooth(layer.blendClock.time / layer.blendDuration);
		if (spec.start > 0)
			weight *= Smooth((phase - spec.start) * stage.duration / .12f);
		if (spec.end < 1)
			weight *= Smooth((spec.end - phase) * stage.duration / .12f);
		const auto swing = Quaternion::FromVectors(TransformVector(end.rotation, vec(spec.palmNormal)), -normal);
		const auto rotation = Normalize(NLerp(Quaternion::identity(), swing, weight) * end.rotation);
		const auto palm = end.position + TransformVector(rotation, vec(spec.palm) * end.scale);
		auto       delta = contactPoint - palm;
		float      seating = 0;
		// A wrist-local skin point as tangent, bitangent and height over the surface origin.
		const auto overSurface = [&](Float3 skin) {
			const auto relative = TransformVector(parent->rotation * rotation, (skin - vec(spec.palm)) * (end.scale * parent->scale / hand.scale));
			return Float3{ Dot(relative, vec(hand.tangent)), Dot(relative, vec(hand.bitangent)), Dot(relative, vec(hand.sample->normal)) };
		};
		// How far a point still floats above the shell once the hand is seated.
		const auto floats = [&](Float3 skin) -> std::optional<float> {
			const auto p = overSurface(skin);
			if (const auto depth = hand.patch->OuterDepth(hand.posed, p.x, p.y))
				return p.z + seating / hand.scale - *depth - spec.clearance;
			return {};
		};
		// The same as true distance, for a digit that closes around the side of the surface.
		const auto apart = [&](Float3 skin) -> std::optional<float> {
			auto p = overSurface(skin);
			p.z += seating / hand.scale;
			if (const auto distance = hand.patch->Distance(hand.posed, point(p), .05f))
				return *distance - spec.clearance;
			return {};
		};
		// Seat the nearest skin pad against the deformed outer shell. All probes
		// move together along the normal; the authored surface patch cannot slide.
		bool seated = false;
		if (hand.patch && hand.posed.size() == hand.patch->vertices.size() && !hand.posed.empty()) {
			float required = -std::numeric_limits<float>::infinity();
			for (const auto& probe : spec.handProbes)
				if (const auto gap = floats(vec(probe)))
					required = std::max(required, -*gap);
			if (std::isfinite(required)) {
				seating = std::clamp(required, -spec.maxDistance, spec.maxDistance) * hand.scale;
				delta = delta + normal * (seating / parent->scale);
				seated = true;
			}
		}
		const float distance = Length(delta);
		const float limit = spec.maxDistance / parent->scale;
		const auto  shift = delta * (weight * std::min(1.f, limit / std::max(distance, 1e-6f)));
		if (!Finite(shift))
			return;
		const auto  solution = Solve(*first, *second, *tip, shift, parent->InverseDirection(Float3::z_axis()));
		if (!solution && !(LengthSqr(shift) < 1e-12f))
			return;
		const auto q = solution ? solution->rotations : std::array{ first->rotation, second->rotation, tip->rotation };
		const auto wristLocal = Normalize(Conjugate(q[0] * q[1]) * rotation);
		edits[0].Apply(locals, upper, q[0]);
		edits[1].Apply(locals, lower, q[1]);
		edits[2].Apply(locals, wrist, wristLocal);
		// The rigid hand rests on its most prominent pad. Close each declared digit
		// the rest of the way, which depends on how far this garment curves away.
		for (size_t d = 0; seated && d < handBinding.digitCount; ++d) {
			auto&       digit = handBinding.digits[d];
			const auto& joints = digit.bones;
			const auto* parents = model.rig->parents;
			if (std::ranges::max(joints) >= model.rigBoneCount || parents[joints[1]] != joints[0] || parents[joints[2]] != joints[1] || !driven(digit.joints, joints))
				continue;
			// The knuckle can hang from the wrist through an unnamed palm joint.
			Transform base;
			auto      ancestor = parents[joints[0]];
			for (unsigned depth = 0; depth < 4 && ancestor != wrist && ancestor < model.rigBoneCount; ++depth) {
				const auto link = Read(locals[ancestor]);
				if (!link)
					break;
				base = Compose(*link, base);
				ancestor = parents[ancestor];
			}
			const auto knuckle = Read(locals[joints[0]]), middle = Read(locals[joints[1]]), last = Read(locals[joints[2]]);
			if (ancestor != wrist || !knuckle || !middle || !last)
				continue;
			const std::array local{ *knuckle, *middle, *last };
			const auto       flexed = [&](float closure) { return HandDigit::Curl(base, local, vec(spec.palmNormal), spec.digits[d].curl, closure); };
			// Each skin point rides on the last joint it lies beyond.
			struct Pad
			{
				size_t joint{};
				Float3 local{};
			};
			std::array<Pad, kMaxDigitProbes> storage;
			const std::span                  pads{ storage.data(), std::min(storage.size(), spec.digits[d].probes.size()) };
			const auto                       open = flexed(0);
			for (size_t i = 0; i < pads.size(); ++i) {
				const auto probe = vec(spec.digits[d].probes[i]);
				size_t     joint = 2;
				while (joint && Dot(probe - open[joint].position, open[joint].position - open[joint - 1].position) < 0)
					--joint;
				pads[i] = { joint, open[joint].InverseDirection(probe - open[joint].position) };
			}
			digit.closure = HandDigit::Advance(digit.closure, [&](float closure) {
				const auto           bent = flexed(closure);
				std::optional<float> nearest;
				for (const auto& pad : pads)
					if (const auto gap = apart(bent[pad.joint].Point(pad.local)); gap && (!nearest || *gap < *nearest))
						nearest = gap;
				return nearest;
			});
			const auto bent = flexed(digit.closure * weight);
			for (size_t i = 0; i < 3; ++i)
				edits[3 + 3 * d + i].Apply(locals, joints[i], Normalize(Conjugate((i ? bent[i - 1] : base).rotation) * bent[i].rotation));
		}
		const int bin = static_cast<int>(phase * 8);
		if (hand.logBin != bin && spdlog::should_log(spdlog::level::debug)) {
			hand.logBin = bin;
			auto a = *first, b = *second, c = *tip;
			a.rotation = q[0];
			b.rotation = q[1];
			c.rotation = wristLocal;
			const auto solved = parent->Point(Compose(Compose(a, b), c).Point(vec(spec.palm)));
			REX::DEBUG("[Anim] hand contact role={} phase={:.3f} depth={:.4f} correction={:.4f} seating={:.4f} triangles={} palmError={:.4f} closure={:.2f}", participant.participantIndex, phase, hand.depth, distance * parent->scale, seating, hand.patch ? hand.patch->triangles.size() : 0,
				Length(solved - parent->Point(palm + delta)), handBinding.digitCount == 0 ? 0.f : handBinding.digits[0].closure);
		}
	}

	static bool DescendsFrom(const RE::BGSModelNode& model, std::uint16_t joint, std::uint16_t ancestor)
	{
		for (unsigned depth = 0; depth < model.rigBoneCount && joint < model.rigBoneCount; ++depth) {
			if (joint == ancestor) return true;
			const auto parent = model.rig->parents[joint];
			if (parent == joint) return false;
			joint = parent;
		}
		return false;
	}

	void Graph::AimContactSegment(const RE::BGSModelNode& model, const RE::NiTransform& slot, ContactFrame& f)
	{
		const auto& spec = *participant.playbackSession->stages[f.stage].contactAlignment;
		const auto& contactBones = participant.contactBones;
		const auto base = contactBones.axisLiveIndex, tip = contactBones.indices[0];
		const auto root = FootPlant::Read(slot);
		f.aimStatus = "invalid-binding";
		// Topology was checked when this binding resolved its bones (PrepareContact).
		if (!root || !rig.Matches(model, /*a_requireParents*/ true) || !contactBones.segmentTopology ||
			base >= model.rigBoneCount || tip >= model.rigBoneCount || f.baseOffset.Length() > 0.00001f) return;
		if (!contactBones.supportTopology) { f.aimStatus = "invalid-support"; return; }
		auto* locals = model.rig->local->data;
		struct Joint { FootPlant::Transform parent, local; };
		const auto joint = [&](std::uint16_t index) -> std::optional<Joint> {
			if (index >= model.rigBoneCount) return {};
			const auto parent = ParentWorld(model, index, *root);
			const auto local = FootPlant::Read(locals[index]);
			if (!parent || !local) return {};
			return Joint{ *parent, *local };
		};
		const auto point = [](const Joint& j, const RE::NiPoint3& offset) {
			const auto p = FootPlant::Compose(j.parent, j.local).Point({offset.x, offset.y, offset.z});
			return RE::NiPoint3{p.x, p.y, p.z};
		};
		for (std::size_t j = 0; j < spec.movingSupportBones.size(); ++j) {
			const auto index = contactBones.supportIndices[j];
			const auto support = joint(index);
			if (!support) { f.aimStatus = "invalid-support"; return; }
			f.supports[j] = {index, point(*support, {})};
		}
		const auto baseJoint = joint(base), tipJoint = joint(tip);
		if (!baseJoint || !tipJoint || !f.aimAt) return;
		const auto b = point(*baseJoint, {}), t = point(*tipJoint, f.liveOffset);
		f.unaidedTip = t;
		f.measuredSegment = true;
		const auto measured = Scene::ContactSegmentTarget(f.referenceSource, f.authoredBase, f.authored, *f.aimAt, b, t,
			participant.playbackSession->anchorHeading);
		if (!measured) return;
		const auto limb = t - b, toward = *f.aimAt - b;
		// Rotate in the parent's orientation, retaining physical world lengths for the displacement cap.
		const auto inverse = Conjugate(baseJoint->parent.rotation);
		const auto aim = AimSegment(TransformVector(inverse, FootPlant::Float3{limb.x,limb.y,limb.z}),
			TransformVector(inverse, FootPlant::Float3{toward.x,toward.y,toward.z}), measured->weight*f.aimWeight, spec.maxDistance);
		f.aimStatus = aim.status;
		f.aimDegrees = aim.degrees;
		f.reachableDepth = aim.reachableDepth;
		if (aim.degrees <= 0) return;
		f.pivotEdit.Apply(locals, base, Normalize(aim.swing * baseJoint->local.rotation));
	}

	void Graph::RestoreContactAim(const RE::BGSModelNode& model, const ContactFrame& f)
	{
		if (model.rig && model.rig->local) f.pivotEdit.Restore(model.rig->local->data, model.rigBoneCount);
	}

	void Graph::PlantContactFeet(const RE::BGSModelNode& model, const RE::NiTransform& rootSlot,
		const RE::NiPoint3& logicalWorld, ContactFrame& frame)
	{
		const auto& spec = *participant.playbackSession->stages[frame.stage].contactAlignment;
		if (spec.plantedFeet.empty() || !rig.Matches(model, /*a_requireParents*/ true)) return;
		const auto root = FootPlant::Read(rootSlot);
		if (!root) return;
		const auto shift = root->position - FootPlant::Float3{logicalWorld.x, logicalWorld.y, logicalWorld.z};
		const auto forward = TransformVector(root->rotation, FootPlant::Float3::y_axis());
		auto* locals = model.rig->local->data;
		for (std::size_t i = 0; i < std::min(participant.contactLegs.size(), spec.plantedFeet.size()); ++i) {
			const auto& leg = participant.contactLegs[i];
			if (std::any_of(leg.joints.begin(), leg.joints.end(), [&](auto joint) {
				return joint >= layer.displayedDriven.size() || !layer.displayedDriven[joint];
			}) || std::any_of(leg.rig.begin(), leg.rig.end(), [&](auto bone) { return bone >= model.rigBoneCount; })) continue;
			const auto [hip, knee, ankle] = leg.rig;
			if (model.rig->parents[ankle] != knee || model.rig->parents[knee] != hip) continue;
			const auto parent = ParentWorld(model, hip, *root);
			const auto thigh = FootPlant::Read(locals[hip]), calf = FootPlant::Read(locals[knee]), foot = FootPlant::Read(locals[ankle]);
			if (!parent || !thigh || !calf || !foot) continue;
			const auto solution = FootPlant::Solve(*thigh, *calf, *foot, parent->InverseDirection(-shift), parent->InverseDirection(forward));
			if (!solution) continue;
			for (std::size_t k = 0; k < leg.rig.size(); ++k) {
				auto& local = locals[leg.rig[k]];
				FootPlant::WriteRotation(local, solution->rotations[k]);
				rig.liveBaseCache.RecordWrite(leg.rig[k], reinterpret_cast<const float*>(&local));
				std::memcpy(&layer.displayedPose[leg.joints[k]], &local, sizeof(local));
			}
			const auto authoredWorld = parent->Point(solution->authoredAnkle) - shift;
			frame.feet[i] = {ankle, {authoredWorld.x, authoredWorld.y, authoredWorld.z}};
		}
	}

	Graph::ContactFrame Graph::PrepareContact(const RE::BGSModelNode& model)
	{
		const auto& stage = participant.playbackSession->stages[participant.appliedStage];
		const auto& spec = *stage.contactAlignment;
		const auto role = static_cast<std::size_t>(participant.participantIndex);
		if (role != spec.reference.role && role != spec.moving.role) return {};
		const bool moving = role == spec.moving.role;
		const auto& source = moving ? spec.moving : spec.reference;
		auto& track = participant.playbackSession->contactTracking;
		std::scoped_lock guard(track.lock);
		const bool paired = spec.UsesClipTargets();
		if (paired && (track.resolvedStage != participant.appliedStage || !track.liveMarkers)) return {};
		const auto& marker = paired ? (*track.liveMarkers)[moving] : source;
		if (track.stage != participant.appliedStage) {
			track.stage = participant.appliedStage;
			track.samples = {};
			track.bindings = {};
			track.manual = {};
			track.solution.reset();
			track.reported = false;
			track.reportedPhaseBin = -1;
		}
		auto& contactBones = participant.contactBones;
		auto& contactLegs = participant.contactLegs;
		if (contactBones.binding != rig.bindingRevision || contactBones.stage != participant.appliedStage || contactBones.landmarkRevision != track.landmarkRevision) {
			contactBones = {rig.bindingRevision, participant.appliedStage, FindBones(model, {&marker.bone, &marker.midpointBones[0], &marker.midpointBones[1]})};
			contactBones.landmarkRevision = track.landmarkRevision;
			if (paired) contactBones.sourceJoint = SourceJoint(*layer.skeleton, source.bone);
			if (moving && spec.movingAxisBase) {
				const auto& base = (*track.liveMarkers)[2];
				contactBones.axisSourceJoint = SourceJoint(*layer.skeleton, spec.movingAxisBase->bone);
				contactBones.axisLiveIndex = FindBones(model, {&base.bone, &base.midpointBones[0], &base.midpointBones[1]})[0];
				for (std::size_t j = 0; j < spec.movingSupportBones.size(); ++j)
					contactBones.supportIndices[j] = FindBones(model, {&spec.movingSupportBones[j], &base.midpointBones[0], &base.midpointBones[1]})[0];
				// Rig parents are fixed for this binding, so the per-frame aim need not re-walk them.
				const auto axis = contactBones.axisLiveIndex, tip = contactBones.indices[0];
				contactBones.segmentTopology = model.rig && model.rig->parents && axis < model.rigBoneCount &&
					tip < model.rigBoneCount && axis != tip && DescendsFrom(model, tip, axis);
				contactBones.supportTopology = contactBones.segmentTopology && std::none_of(contactBones.supportIndices.begin(),
					contactBones.supportIndices.begin() + spec.movingSupportBones.size(), [&](std::uint16_t support) {
						return support >= model.rigBoneCount || DescendsFrom(model, support, axis);
					});
			}
			contactLegs = {};
			if (moving && spec.maxDistance > 0) {
				for (std::size_t i = 0; i < std::min(spec.plantedFeet.size(), contactLegs.size()); ++i) {
					const auto& chain = spec.plantedFeet[i];
					const std::array names{&chain.thigh, &chain.calf, &chain.foot};
					auto& leg = contactLegs[i];
					leg.rig = FindBones(model, names);
					const auto& jointMap = layer.skeleton->jointMap;
					for (std::size_t k = 0; k < names.size(); ++k) {
						const auto joint = jointMap.find(Util::ToLower(*names[k]));
						if (joint != jointMap.end() && rig.rigIndexByJoint[joint->second] == leg.rig[k]) leg.joints[k] = joint->second;
					}
				}
			}
		}
		const auto i = static_cast<std::size_t>(moving);
		const auto& alignDelta = participant.alignDelta;
		const bool manual = alignDelta.x != 0 || alignDelta.y != 0 || alignDelta.z != 0 || alignDelta.heading != 0;
		if (track.bindings[i] != rig.bindingRevision || track.manual[i] != manual) {
			track.bindings[i] = rig.bindingRevision;
			track.manual[i] = manual;
			track.samples = {};
			track.solution.reset();
			track.reported = false;
		}
		if (track.manual[0] || track.manual[1] || !model.active || !layer.hasPose || stage.duration <= 0.0f ||
			(layer.blendPhase == BlendPhase::kIn && layer.blendClock.time < layer.blendDuration)) return {};
		const float phase = std::clamp(layer.lastSessionTick.time / stage.duration, 0.0f, 1.0f);
		ContactFrame frame{participant.playbackSession->playbackId, participant.appliedStage, rig.bindingRevision, model.frameStamp, phase, {}};
		frame.liveOffset = marker.offset;
		frame.landmarkRevision = track.landmarkRevision;
		if (paired) {
			const auto parents = layer.skeleton->data->joint_parents();
			const auto authored = ClipContactPoint(layer.outputPose, {parents.data(), parents.size()},
				contactBones.sourceJoint, source.offset, stage.placements[role]);
			if (!authored || contactBones.indices[0] >= model.rigBoneCount) {
				track.samples[i].reset();
				track.solution.reset();
				return {};
			}
			frame.authored = *authored;
			if (moving && spec.movingAxisBase) {
				const auto axis = ClipContactPoint(layer.outputPose, {parents.data(), parents.size()}, contactBones.axisSourceJoint,
					spec.movingAxisBase->offset, stage.placements[role]);
				if (!axis || contactBones.axisLiveIndex >= model.rigBoneCount) {
					track.samples[i].reset();
					track.solution.reset();
					return {};
				}
				frame.authoredBase = *axis;
				frame.baseOffset = (*track.liveMarkers)[2].offset;
			}
		}
		if (moving && track.solution) {
			const auto now = Clock::now();
			if (track.samples[0] && now - track.samples[0]->measured < std::chrono::milliseconds(350)) {
				const float age = std::chrono::duration<float>(now - track.acquired).count();
				const float influence = WindowWeight(spec, phase) * Smooth(age / 0.12f);
				if (!spec.movingAxisBase) {
					frame.applied = *track.solution * influence;
				} else if (std::abs(phase - track.samples[0]->phase) * stage.duration <= 0.035f &&
					now - track.samples[0]->measured <= std::chrono::milliseconds(100)) {
					frame.aimAt = track.samples[0]->world;
					frame.referenceSource = track.samples[0]->authored;
					frame.aimWeight = influence;
				}
			}
		}
		return frame;
	}

	void Graph::ObserveContact(const RE::BGSModelNode& model, const ContactFrame& frame)
	{
		if (!participant.playbackSession || participant.playbackSession->playbackId != frame.playback || participant.appliedStage != frame.stage ||
			StampTarget() != &model || rig.bindingRevision != frame.binding || model.rig != rig.cachedRig ||
			model.rigBoneCount != rig.cachedRigBoneCount || model.frameStamp == frame.beforeCompose || !model.active) return;
		auto* playbackSession = participant.playbackSession;
		const auto& contactBones = participant.contactBones;
		const auto& stage = playbackSession->stages[frame.stage];
		const auto& spec = *stage.contactAlignment;
		const bool moving = static_cast<std::size_t>(participant.participantIndex) == spec.moving.role;
		const bool paired = spec.UsesClipTargets();
		bool midpoint = false;
		const auto pos = MarkerPosition(model, contactBones, frame.liveOffset, midpoint);
		auto& track = playbackSession->contactTracking;
		std::scoped_lock guard(track.lock);
		if (track.stage != frame.stage || track.landmarkRevision != frame.landmarkRevision || track.manual[0] || track.manual[1]) return;
		if (!pos || !std::isfinite(pos->x) || !std::isfinite(pos->y) || !std::isfinite(pos->z)) {
			track.samples[moving].reset();
			track.solution.reset();
			return;
		}
		const auto now = Clock::now();
		track.samples[moving] = ContactTracking::Observation{*pos, frame.applied, frame.phase, target->GetFormID(), midpoint, now};
		auto& observation = *track.samples[moving];
		observation.authored = frame.authored;
		if (moving && spec.movingAxisBase) {
			const ContactBones base{.indices = {contactBones.axisLiveIndex, missing, missing}};
			bool unused = false;
			const auto live = MarkerPosition(model, base, frame.baseOffset, unused);
			if (!live) {
				track.samples[moving].reset();
				track.solution.reset();
				return;
			}
			observation.authoredBase = frame.authoredBase;
			observation.liveBase = *live;
			observation.unaidedTip = frame.measuredSegment ? frame.unaidedTip : *pos;
			observation.aimDegrees = frame.aimDegrees;
			observation.reachableDepth = frame.reachableDepth;
			observation.aimStatus = frame.aimStatus;
			if (spdlog::should_log(spdlog::level::debug)) {
				for (const auto& support : frame.supports) {
					if (support.rig >= model.rigBoneCount) continue;
					const float residual = (model.rig->world->data[support.rig].translate - support.world).Length();
					if (!std::isfinite(residual)) continue;
					++observation.supports;
					observation.supportMaxError = std::max(observation.supportMaxError, residual);
				}
			}
		}
		if (spdlog::should_log(spdlog::level::debug)) {
			for (const auto& foot : frame.feet) {
				if (foot.rig >= model.rigBoneCount) continue;
				const float residual = (model.rig->world->data[foot.rig].translate - foot.world).Length();
				if (!std::isfinite(residual)) continue;
				++observation.feet;
				observation.footMaxError = std::max(observation.footMaxError, residual);
			}
		}
		const float mid = (spec.start + spec.end) * 0.5f;
		const float band = std::min(0.04f, (spec.end - spec.start) * 0.18f);
		const bool nearCenter = std::abs(frame.phase - mid) <= band;
		if (std::abs(frame.phase - mid) > 2 * band) track.reported = false;
		const bool canAcquire = !track.solution && !spec.targetSamples.empty() && WindowWeight(spec, frame.phase) > 0.9f;
		if (paired) {
			if (WindowWeight(spec, frame.phase) <= 0.0f) return;
		} else if (!nearCenter && !canAcquire) return;
		if (!track.samples[0] || !track.samples[1]) return;
		const auto& a = *track.samples[0];
		const auto& b = *track.samples[1];
		if (std::abs(a.phase - b.phase) * stage.duration > 0.035f ||
			now - std::min(a.measured, b.measured) > std::chrono::milliseconds(100)) return;

		const auto source = b.authored - a.authored;
		auto desired = paired ? source : spec.TargetAt((a.phase + b.phase) * 0.5f);
		std::optional<Scene::ContactSegmentResult> segment, unaided;
		std::optional<RE::NiPoint3> unaidedError;
		if (spec.movingAxisBase) {
			segment = Scene::ContactSegmentTarget(a.authored, b.authoredBase, b.authored, a.world, b.liveBase, b.world, playbackSession->anchorHeading);
			if (!segment) {
				track.solution.reset();
				return;
			}
			if (spdlog::should_log(spdlog::level::debug))
				unaided = Scene::ContactSegmentTarget(a.authored,b.authoredBase,b.authored,a.world,b.liveBase,b.unaidedTip,playbackSession->anchorHeading);
			// For a fixed base and length there is one reachable target on the reference ray.
			// Keep the source depth as a separate observation rather than forcing a bodily shift.
			const auto toward = a.world - b.liveBase;
			const float distance = toward.Length();
			if (!std::isfinite(distance) || distance < 0.00001f) { track.solution.reset(); return; }
			const float length = (b.unaidedTip - b.liveBase).Length();
			const auto unaidedDelta = b.unaidedTip - a.world;
			const auto centered = toward * ((length - distance) / distance);
			const auto targetWorld = unaidedDelta + (centered - unaidedDelta) * segment->weight;
			const float c = std::cos(playbackSession->anchorHeading), s = std::sin(playbackSession->anchorHeading);
			desired = {targetWorld.x*c - targetWorld.y*s, targetWorld.x*s + targetWorld.y*c, targetWorld.z};
			if (spdlog::should_log(spdlog::level::debug))
				unaidedError = Scene::SolveContactAlignment(a.world,b.unaidedTip,desired,playbackSession->anchorHeading,std::numeric_limits<float>::max());
		}
		const auto error = Scene::SolveContactAlignment(a.world, b.world, desired,
			playbackSession->anchorHeading, std::numeric_limits<float>::max());
		if (!error) return;
		if (!track.solution) {
			track.solution = segment ? std::optional{RE::NiPoint3{}} : Scene::SolveContactAlignment(a.world, b.world, desired,
				playbackSession->anchorHeading, spec.maxDistance, b.applied);
			if (!track.solution) return;
			track.acquired = now;
			const auto& d = *track.solution;
			REX::DEBUG("[Anim] contact alignment node={} playback={} stage={} ref={:08X} moving={:08X} phase={:.5f} errorBefore={:.6f} correction=({:.6f},{:.6f},{:.6f}) referenceMarker={} movingMarker={}",
				playbackSession->animId, frame.playback, frame.stage, a.actor, b.actor, frame.phase, error->Length(),
				d.x, d.y, d.z, a.midpoint ? "midpoint" : "bone-offset", b.midpoint ? "midpoint" : "bone-offset");
		} else if (paired) {
			// Replace the preceding correction using the actual amount applied to the moving pose.
			// Both sides use their own simultaneous source sample even when actors compose out of order.
			track.solution = segment ? std::optional{RE::NiPoint3{}} : Scene::SolveContactAlignment(a.world, b.world, desired,
				playbackSession->anchorHeading, spec.maxDistance, b.applied);
			const int bin = std::min(7, static_cast<int>(frame.phase * 8));
			if (!moving || !track.solution || bin == track.reportedPhaseBin || now - track.acquired < std::chrono::milliseconds(140)) return;
			track.reportedPhaseBin = bin;
			const auto& shift = b.applied;
			if (segment) {
				REX::DEBUG("[Anim] contact observed node={} playback={} phase={:.5f} error={:.6f} unaidedError={:.6f} feet={} footMaxError={:.6f} target=({:.6f},{:.6f},{:.6f}) applied=({:.6f},{:.6f},{:.6f}) source=({:.6f},{:.6f},{:.6f}) sourceDepth={:.6f} liveDepth={:.6f} lateral={:.6f} segmentMiss={:.6f} axisWeight={:.5f} aimDegrees={:.4f} reachableDepth={:.6f} unaidedLateral={:.6f} aimStatus={} supports={} supportMaxError={:.6f}",
					playbackSession->animId, frame.playback, b.phase, error->Length(), unaidedError ? unaidedError->Length() : 0, b.feet, b.footMaxError,
					desired.x, desired.y, desired.z, shift.x, shift.y, shift.z, source.x, source.y, source.z,
					segment->sourceDepth, segment->liveDepth, segment->lateral, segment->segmentMiss, segment->weight,
					b.aimDegrees, b.reachableDepth, unaided ? unaided->lateral : 0.0f, b.aimStatus, b.supports, b.supportMaxError);
				return;
			}
			REX::DEBUG("[Anim] contact observed node={} playback={} phase={:.5f} error={:.6f} unaidedError={:.6f} feet={} footMaxError={:.6f} target=({:.6f},{:.6f},{:.6f}) applied=({:.6f},{:.6f},{:.6f})",
				playbackSession->animId, frame.playback, b.phase, error->Length(), (*error + shift).Length(), b.feet, b.footMaxError,
				desired.x, desired.y, desired.z, shift.x, shift.y, shift.z);
		} else if (nearCenter && !track.reported && now - track.acquired > std::chrono::milliseconds(140)) {
			track.reported = true;
			REX::DEBUG("[Anim] contact observed node={} playback={} phase={:.5f} error={:.6f} unaidedError={:.6f} feet={} footMaxError={:.6f}",
				playbackSession->animId, frame.playback, frame.phase, error->Length(), (*error + b.applied).Length(), b.feet, b.footMaxError);
		}
	}
}
