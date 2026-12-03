#pragma once
#include <cstdint>

// Optional native service. Registration and strings are copied once; the callback
// must remain loaded for the process. Borrowed matrices are column-major absolute
// local transforms in requested joint order. Missing joints have a null slot.
// Called during animation composition; do not call game services or do file IO.
namespace OSF::API {
    using ClipPoseCallback = void (*)(std::uint32_t actor, float seconds, float* const* locals, std::uint32_t count) noexcept;
    using RegisterClipPose = bool (*)(const char* resource, const char* const* joints, std::uint32_t count, ClipPoseCallback callback);
}
