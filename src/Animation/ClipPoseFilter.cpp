#include "Animation/ClipPoseFilter.h"
#include "Util/StringUtil.h"
#include <mutex>
#include <vector>

namespace
{
struct Filter
{
    std::vector<std::string> joints;
    OSF::API::ClipPoseCallback callback;
};
std::mutex lock;
std::unordered_map<std::string, Filter> filters;
std::string pathKey(std::string_view file)
{
    auto key = OSF::Util::ToLower(std::string(file));
    std::replace(key.begin(), key.end(), '\\', '/');
    if (key.starts_with("data/"))
        key.erase(0, 5);
    return key;
}
} // namespace
extern "C" __declspec(dllexport) bool OSF_RegisterClipPoseV1(const char *file, const char *const *joints,
                                                             uint32_t count, OSF::API::ClipPoseCallback callback)
{
    try
    {
        if (!file || !*file || !joints || !callback || !count || count > 64)
            return false;
        Filter filter{{}, callback};
        for (unsigned i = 0; i < count; ++i)
        {
            if (!joints[i] || !*joints[i])
                return false;
            filter.joints.push_back(OSF::Util::ToLower(joints[i]));
        }
        std::lock_guard guard(lock);
        return filters.emplace(pathKey(file), std::move(filter)).second;
    }
    catch (...)
    {
        return false;
    }
}
void OSF::Animation::ClipPoseFilter::Bind(std::string_view file,
                                          const std::unordered_map<std::string, uint16_t> &joints)
{
    callback = nullptr;
    std::lock_guard guard(lock);
    auto entry = filters.find(pathKey(file));
    if (entry == filters.end())
        return;
    const auto &f = entry->second;
    count = static_cast<unsigned>(f.joints.size());
    for (unsigned i = 0; i < count; ++i)
    {
        auto j = joints.find(f.joints[i]);
        indices[i] = j == joints.end() ? -1 : j->second;
    }
    callback = f.callback;
}
void OSF::Animation::ClipPoseFilter::Apply(uint32_t actor, float seconds, float *matrices) const noexcept
{
    if (!callback)
        return;
    std::array<float *, 64> slots{};
    for (unsigned i = 0; i < count; ++i)
        if (indices[i] >= 0)
            slots[i] = matrices + 16 * indices[i];
    callback(actor, seconds, slots.data(), count);
}
