#pragma once

#include "ActorState/Store.h"
#include "API/OSFPreparation.h"

namespace OSF::Preparation
{
	// One provider in one attempt. Plan completes before result pointers are borrowed.
	struct EquipmentPlan {
		struct Entry {
			API::ActorEquipmentRequest request;
			std::size_t changeIndex{};
		};
		std::vector<Entry> requests;
		std::vector<API::PreparedEquipmentResult> results;

		bool Add(const API::ActorEquipmentRequest& request)
		{
			if (requests.size() >= 256) return false;
			requests.push_back({request});
			return true;
		}
		void Applied(const std::vector<ActorState::Status>& outcomes)
		{
			results.reserve(requests.size());
			for (const auto& entry : requests)
				results.push_back({&entry.request, static_cast<API::ActorStateStatus>(outcomes.at(entry.changeIndex))});
		}
	};
}
