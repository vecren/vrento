#pragma once

namespace vrento::vulkan::detail
{
static constexpr bool CanUseIncrementalPresent(bool enabled,
                                               VkSurfaceTransformFlagBitsKHR current_transform,
                                               VkSurfaceTransformFlagBitsKHR pre_transform) {
    return enabled && current_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
           pre_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
}
} // namespace vrento::vulkan::detail
