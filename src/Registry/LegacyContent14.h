#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace OSF::Registry::Legacy14
{
	using Json = nlohmann::json;

	struct Identity
	{
		std::string                                     scene, local;
		std::shared_ptr<const std::vector<std::string>> stages;
		std::string                                     use;
		bool                                            single = false, synthetic = false, stripActors = false;
	};

	struct Conversion
	{
		Json                            document;
		std::map<std::string, Identity> identities;
	};

	std::string Address(const std::string& a_scene, const std::string& a_node);
	Conversion  Convert(Json a_input);
}
