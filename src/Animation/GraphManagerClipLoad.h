#pragma once

#include "Animation/Scene.h"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace OSF::Util
{
	struct ClipSpec;
}

namespace OSF::Animation
{
	struct OzzAnimation;
	struct OzzSkeleton;

	namespace GraphManagerClipLoad
	{
		struct Result
		{
			std::shared_ptr<const OzzSkeleton>  skeleton;
			std::shared_ptr<const OzzAnimation> anim;
			bool                                ok = false;
			std::string                         detail;
			std::string                         source;
		};

		Result Load(const Util::ClipSpec& a_spec, std::string_view a_animId,
			SkeletonTarget a_skeleton = SkeletonTarget::kThirdPerson);

		// Game thread. Reads the resource bytes of every clip the import caches do not hold yet
		// and decodes them on the clip worker, so a later Load is a cache hit. Returns null when
		// nothing needs decoding, otherwise a flag that turns true once the worker is done.
		// Load stays authoritative: it reports failures and decodes inline anything left cold.
		std::shared_ptr<const std::atomic<bool>> Warm(const std::vector<AnimationClipSpec>& a_clips);
	}
}
