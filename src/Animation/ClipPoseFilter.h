#pragma once
#include "API/OSFClipPose.h"
#include <array>
#include <string_view>
#include <unordered_map>

namespace OSF::Animation
{
class ClipPoseFilter
{
  public:
    void Bind(std::string_view file, const std::unordered_map<std::string, uint16_t> &joints);
    void Apply(uint32_t actor, float seconds, float *matrices) const noexcept;

  private:
    API::ClipPoseCallback callback{};
    std::array<int, 64> indices{};
    unsigned count{};
};
} // namespace OSF::Animation
