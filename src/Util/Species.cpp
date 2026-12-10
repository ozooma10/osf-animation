#include "Util/Species.h"
#include "Util/StringUtil.h"

#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace OSF::Util
{
	namespace
	{
		// Return the segment just before the first marker following an "actors" segment.
		std::string_view SpeciesSegment(std::string_view path, std::string_view marker)
		{
			bool haveActors = false;
			std::string_view previous;
			for (auto begin = path.find_first_not_of("/\\"); begin != path.npos;) {
				const auto end = path.find_first_of("/\\", begin);
				const auto segment = path.substr(begin, end - begin);
				if (haveActors && IEquals(segment, marker)) return previous;
				if (IEquals(segment, "actors")) haveActors = true;
				previous = segment;
				begin = path.find_first_not_of("/\\", end);
			}
			return {};
		}
	}

	std::string SpeciesFromAnimPath(std::string_view a_animPath)
	{
		return ToLower(SpeciesSegment(a_animPath, "animations"));
	}

	std::string RigResourcePathFromAnimPath(std::string_view a_animPath)
	{
		const auto segment = SpeciesSegment(a_animPath, "animations");
		if (segment.empty()) return {};
		const auto prefix = a_animPath.substr(0, segment.data() - a_animPath.data() + segment.size());
		std::string rig;
		rig.reserve(prefix.size() + sizeof("\\characterassets\\skeleton.rig"));
		for (char c : prefix) {
			if (c == '/' || c == '\\') {
				if (!rig.empty() && rig.back() != '\\') rig += '\\';
			} else {
				rig += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
		}
		rig += "\\characterassets\\skeleton.rig";
		return rig;
	}

	bool IsKnownSpecies(std::string_view a_species)
	{
		// Keep in sync with generate_vanilla_packs.py pack roots.
		static constexpr std::array kKnown{
			std::string_view{ "human" }, std::string_view{ "terrormorph" },
			std::string_view{ "modela" }, std::string_view{ "models" }, std::string_view{ "modelt" },
			std::string_view{ "bipeda" }, std::string_view{ "hexapoda" }, std::string_view{ "hoppera" },
			std::string_view{ "quadrupeda" }, std::string_view{ "quadrupedb" }, std::string_view{ "quadrupedc" },
			std::string_view{ "octopedea" }, std::string_view{ "mantida" }, std::string_view{ "mantaa" },
			std::string_view{ "parasitea" }, std::string_view{ "minibota" }, std::string_view{ "critter" },
			std::string_view{ "swimmera" }, std::string_view{ "floatera" }, std::string_view{ "flyera" },
			std::string_view{ "larvaa" }, std::string_view{ "anemonea" }, std::string_view{ "ballisticturret" },
			std::string_view{ "laserturret" }, std::string_view{ "securitycamera" }, std::string_view{ "mannequin" },
		};
		for (const auto& s : kKnown) {
			if (s == a_species) {
				return true;
			}
		}
		return false;
	}

	std::string ActorSpecies(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return {};
		}
		RE::TESRace* race = a_actor->race;
		if (!race) {
			return "human";
		}

		// TESRace model field is build-sensitive: scan every slot and accept only a known species.
		const auto speciesOf = [](const char* a_model) -> std::string {
			if (!a_model || !a_model[0]) {
				return {};
			}
			const auto sp = ToLower(SpeciesSegment(a_model, "characterassets"));
			return IsKnownSpecies(sp) ? sp : std::string{};
		};

		std::string species;
		for (const auto& model : race->unk5E8) {  // TESModel[4]: skeleton/body models
			if (auto sp = speciesOf(model.model.c_str()); !sp.empty()) {
				species = std::move(sp);
				break;
			}
		}

		const char* raceEdid = race->GetFormEditorID();
		if (species.empty()) {
			species = "human";
		}
		REX::DEBUG("[UI] actor {:08X} race {:08X} '{}' -> species '{}'",
			a_actor->GetFormID(), race->GetFormID(), raceEdid ? raceEdid : "", species);
		return species;
	}
}
