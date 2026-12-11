#include "Props/PropService.h"
#include "Profiling/Profile.h"

#include "Util/Actor3D.h"
#include "Util/FormRef.h"
#include "Util/SceneGraph.h"

#include "RE/T/TESObjectARMA.h"
#include "RE/T/TESObjectARMO.h"

#include <cmath>
#include <utility>

namespace OSF::Props
{
	namespace
	{
		constexpr float kDegreesToRadians = 0.01745329251994329577f;

		void Fail(std::string* a_error, std::string a_message)
		{
			if (a_error) {
				*a_error = std::move(a_message);
			}
		}

		::RE::TESBoundObject* ResolveEquippedArmor(
			::RE::Actor* a_actor,
			const std::vector<std::string>& a_keywords,
			const std::vector<std::string>& a_excludeKeywords)
		{
			if (!a_actor || a_keywords.empty()) {
				return nullptr;
			}

			const auto lookupKeywords = [](const std::vector<std::string>& a_names, const char* a_role) {
				std::vector<::RE::BGSKeyword*> resolved;
				resolved.reserve(a_names.size());
				for (const auto& editorID : a_names) {
					auto* keyword = ::RE::TESForm::LookupByEditorID<::RE::BGSKeyword>(
						::RE::BSFixedString(editorID.c_str()));
					if (keyword) {
						resolved.push_back(keyword);
					} else {
						// Any-of list: a missing alternative is expected; the prop action warns if none resolves.
						REX::DEBUG("[Scene] equipped-armor prop source {} keyword '{}' was not found", a_role, editorID);
					}
				}
				return resolved;
			};

			const auto keywords = lookupKeywords(a_keywords, "alternative");
			if (keywords.empty()) {
				return nullptr;
			}
			const auto excludeKeywords = lookupKeywords(a_excludeKeywords, "excluded");

			const auto hasAny = [](const ::RE::TESObjectARMO& a_armor, const std::vector<::RE::BGSKeyword*>& a_list) {
				for (auto* keyword : a_list) {
					if (a_armor.HasKeyword(keyword)) {
						return true;
					}
				}
				return false;
			};

			const auto hasAnyModel = [](const auto& a_models) {
				for (const auto& entry : a_models) {
					const char* path = entry.model.c_str();
					if (path && *path) {
						return true;
					}
				}
				return false;
			};

			const auto hasWornModel = [&](const ::RE::TESObjectARMO& a_armor) {
				for (const auto& entry : a_armor.modelArray) {
					if (entry.armorAddon && hasAnyModel(entry.armorAddon->bipedModel)) {
						return true;
					}
				}
				return false;
			};

			constexpr int kBestRank = EquippedArmorCandidateRank({
				.matchesKeyword = true,
				.hasWorldModel = true,
				.hasWornModel = true
			});

			::RE::TESBoundObject* result = nullptr;
			int bestRank = -1;
			a_actor->ForEachEquippedItem([&](const ::RE::BGSInventoryItem& a_item) {
				auto* armor = a_item.object ?
					a_item.object->As<::RE::TESObjectARMO>() : nullptr;
				if (!armor || !hasAny(*armor, keywords) ||
					(!excludeKeywords.empty() && hasAny(*armor, excludeKeywords))) {
					return ::RE::BSContainer::ForEachResult::kContinue;
				}
				const bool hasWorld = hasAnyModel(armor->worldModels);
				const int rank = EquippedArmorCandidateRank({
					.matchesKeyword = true,
					.matchesExclude = false,
					.hasWorldModel = hasWorld,
					.hasWornModel = hasWorld && hasWornModel(*armor)
				});
				if (rank > bestRank) {
					bestRank = rank;
					result = armor;
					if (bestRank >= kBestRank) {
						return ::RE::BSContainer::ForEachResult::kStop;
					}
				}
				return ::RE::BSContainer::ForEachResult::kContinue;
			});
			return result;
		}

		::RE::TESBoundObject* ResolveSource(
			::RE::Actor* a_actor, const Source& a_source)
		{
			switch (a_source.kind) {
			case SourceKind::kForm:
				return Util::ResolveBoundObject(a_source.form);
			case SourceKind::kEquippedArmor:
				return ResolveEquippedArmor(a_actor, a_source.keywords, a_source.excludeKeywords);
			default:
				return nullptr;
			}
		}

		// Authored XYZ degrees. The engine reads local.rotate transposed (renders the inverse of Rz*Ry*Rx),
		// so the transpose happens here, once; don't flip signs in scene files.
		::RE::NiMatrix3 RotationFromDegrees(
			const std::array<float, 3>& a_rotation)
		{
			const float x = a_rotation[0] * kDegreesToRadians;
			const float y = a_rotation[1] * kDegreesToRadians;
			const float z = a_rotation[2] * kDegreesToRadians;
			const float sx = std::sin(x);
			const float cx = std::cos(x);
			const float sy = std::sin(y);
			const float cy = std::cos(y);
			const float sz = std::sin(z);
			const float cz = std::cos(z);

			const ::RE::NiMatrix3 rotateX{
				1.0f, 0.0f, 0.0f, 0.0f,
				0.0f, cx, -sx, 0.0f,
				0.0f, sx, cx, 0.0f
			};
			const ::RE::NiMatrix3 rotateY{
				cy, 0.0f, sy, 0.0f,
				0.0f, 1.0f, 0.0f, 0.0f,
				-sy, 0.0f, cy, 0.0f
			};
			const ::RE::NiMatrix3 rotateZ{
				cz, -sz, 0.0f, 0.0f,
				sz, cz, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f
			};
			return (rotateZ * rotateY * rotateX).Transpose();
		}

		void ApplyTransform(
			::RE::NiAVObject& a_object, const Attachment& a_attachment)
		{
			a_object.local.translate = {
				a_attachment.position[0],
				a_attachment.position[1],
				a_attachment.position[2]
			};
			a_object.local.rotate = RotationFromDegrees(a_attachment.rotation);
			a_object.local.scale = a_attachment.scale;
		}

		::RE::NiNode* ResolveAttachmentNode(
			::RE::NiAVObject* a_root, const std::string& a_name)
		{
			if (!a_root) {
				return nullptr;
			}
			if (a_name == "$ActorRoot") {
				return a_root->GetAsNiNode();
			}
			const ::RE::BSFixedString nodeName{ a_name.c_str() };
			auto* target = a_root->GetObjectByName(nodeName);
			return target ? target->GetAsNiNode() : nullptr;
		}

		bool ResolveTarget(
			::RE::Actor*                       a_actor,
			const Attachment&                  a_attachment,
			Animation::SkeletonTarget          a_skeleton,
			::RE::NiPointer<::RE::NiAVObject>& a_outRoot,
			::RE::NiNode*&                     a_outTarget,
			std::string*                       a_error)
		{
			a_outRoot = OSF::Util::ResolveActor3D(a_actor, a_skeleton);
			if (!a_outRoot) {
				Fail(a_error, a_skeleton == Animation::SkeletonTarget::kFirstPerson
					? "actor first-person 3D root is unavailable"
					: "actor 3D root is unavailable");
				return false;
			}
			a_outTarget = ResolveAttachmentNode(a_outRoot.get(), a_attachment.targetNode);
			if (!a_outTarget) {
				Fail(a_error, "attachment node '" + a_attachment.targetNode +
					"' was not found or is not an NiNode");
				a_outRoot.reset();
				return false;
			}
			return true;
		}

		bool AttachToResolvedTarget(
			Instance&                         a_instance,
			::RE::NiPointer<::RE::NiAVObject> a_actorRoot,
			::RE::NiNode*                     a_target,
			const Attachment&                 a_attachment,
			std::string*                      a_error,
			Animation::SkeletonTarget         a_skeleton)
		{
			const bool want1P = a_skeleton == Animation::SkeletonTarget::kFirstPerson;
			auto* current = a_instance.object->parent;
			if (current != a_target) {
				const bool attached = current ?
					OSF::RE::Reparent(a_instance.object.get(), a_target, a_error) :
					OSF::RE::AttachChild(a_target, a_instance.object.get(), a_error);
				if (!attached) {
					return false;
				}
			}

			ApplyTransform(*a_instance.object, a_attachment);
			if (want1P != a_instance.firstPersonFlags) {
				OSF::Util::ApplyFirstPersonRenderFlags(a_instance.object.get(), want1P);
				a_instance.firstPersonFlags = want1P;
			}
			if (want1P) {
				OSF::Util::UpdateSubtree(a_instance.object.get());
				if (current != a_target) {
					::RE::BSFadeNode* fadeRoot = nullptr;
					for (::RE::NiAVObject* n = a_target; n; n = n->parent) {
						if (auto* fade = OSF::Util::GetAsFadeNode(n)) {
							fadeRoot = fade;
							break;
						}
					}
					if (fadeRoot) {
						OSF::Util::RegisterFadeNodeModel(fadeRoot);
					}
				}
			}
			a_instance.actorRoot = std::move(a_actorRoot);
			return true;
		}
	}

	PropService& PropService::GetSingleton()
	{
		static PropService instance;
		return instance;
	}

	Instance PropService::CreateAttached(
		::RE::Actor* a_actor, const Source& a_source,
		const Attachment& a_attachment, std::string* a_error,
		Animation::SkeletonTarget a_skeleton)
	{
		Instance result;
		OSF_PROFILE_SCOPE("Prop.CreateAttached");
		if (!a_actor) {
			Fail(a_error, "role resolved no actor");
			return result;
		}
		::RE::NiPointer<::RE::NiAVObject> actorRoot;
		::RE::NiNode*                     target = nullptr;
		if (!ResolveTarget(a_actor, a_attachment, a_skeleton, actorRoot, target, a_error)) {
			return result;
		}
		auto* source = ResolveSource(a_actor, a_source);
		if (!source) {
			Fail(a_error, "prop source resolved no equipped or loaded form");
			return result;
		}
		if (!OSF::RE::CreateWorldModelVisual(source, result.object, a_error)) {
			return {};
		}
		result.sourceForm = source->formID;
		result.object->name = "OSF_SceneProp";

		if (!AttachToResolvedTarget(result, std::move(actorRoot), target, a_attachment, a_error, a_skeleton)) {
			result.object.reset();
			result.actorRoot.reset();
			result.sourceForm = 0;
			return {};
		}
		OSF_PROFILE_COUNTER("Prop.Attached", 1);
		return result;
	}

	bool PropService::Attach(
		Instance& a_instance, ::RE::Actor* a_actor,
		const Attachment& a_attachment,
		std::string* a_error,
		Animation::SkeletonTarget a_skeleton)
	{
		if (!a_instance.object) {
			Fail(a_error, "scene prop instance is empty");
			return false;
		}
		::RE::NiPointer<::RE::NiAVObject> actorRoot;
		::RE::NiNode*                     target = nullptr;
		if (!ResolveTarget(a_actor, a_attachment, a_skeleton, actorRoot, target, a_error)) {
			return false;
		}
		return AttachToResolvedTarget(a_instance, std::move(actorRoot), target, a_attachment, a_error, a_skeleton);
	}

	bool PropService::Destroy(Instance& a_instance, std::string* a_error)
	{
		if (!a_instance.object) {
			a_instance.actorRoot.reset();
			a_instance.sourceForm = 0;
			a_instance.firstPersonFlags = false;
			return true;
		}

		if (auto* parent = a_instance.object->parent) {
			if (!OSF::RE::DetachChild(
					parent, a_instance.object.get(), a_error)) {
				return false;
			}
		}
		a_instance.object.reset();
		a_instance.actorRoot.reset();
		a_instance.sourceForm = 0;
		a_instance.firstPersonFlags = false;
		return true;
	}
}
