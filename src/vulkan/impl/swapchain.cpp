module;

#include <rstd/macro.hpp>
#include "vvk/macros.hpp"

module vrento;

import :vulkan.api;

import rstd;
import rstd.log;

using namespace rstd::prelude;
using namespace vrento::vulkan;

#include "IncrementalPresent.hpp"

struct SwapChainSupportDetails {
    VkSurfaceCapabilitiesKHR capabilities;
    Vec<VkSurfaceFormatKHR>  formats;
    Vec<VkPresentModeKHR>    presentModes;
};

namespace
{

VkResult querySwapChainSupport(const vvk::PhysicalDevice& gpu, VkSurfaceKHR surface,
                               SwapChainSupportDetails& details) {
    auto result = gpu.GetSurfaceCapabilitiesKHR(surface, details.capabilities);
    if (result != VK_SUCCESS) return result;
    result = gpu.GetSurfaceFormatsKHR(surface, details.formats);
    if (result != VK_SUCCESS) return result;
    return gpu.GetSurfacePresentModesKHR(surface, details.presentModes);
}

Option<VkSurfaceFormatKHR> chooseSwapSurfaceFormat(slice<VkSurfaceFormatKHR> formats,
                                                   bool                      require_srgb) {
    if (formats.is_empty()) return None();
    if (formats.len() == usize(1) && formats[usize()].format == VK_FORMAT_UNDEFINED) {
        if (require_srgb && formats[usize()].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return None();
        return Some(
            VkSurfaceFormatKHR { require_srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM,
                                 formats[usize()].colorSpace });
    }
    for (const auto& available : formats) {
        bool preferred = require_srgb ? available.format == VK_FORMAT_B8G8R8A8_SRGB ||
                                            available.format == VK_FORMAT_R8G8B8A8_SRGB
                                      : available.format == VK_FORMAT_B8G8R8A8_UNORM ||
                                            available.format == VK_FORMAT_R8G8B8A8_UNORM;
        if (preferred && available.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return Some(VkSurfaceFormatKHR(available));
    }
    return require_srgb ? None<VkSurfaceFormatKHR>() : Some(VkSurfaceFormatKHR(formats[usize()]));
}

VkExtent2D GetSwapChainExtent(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D extent) {
    if (caps.currentExtent.width != ~rstd::uint32_t {}) return caps.currentExtent;
    if (extent.width < caps.minImageExtent.width) extent.width = caps.minImageExtent.width;
    if (extent.height < caps.minImageExtent.height) extent.height = caps.minImageExtent.height;
    if (extent.width > caps.maxImageExtent.width) extent.width = caps.maxImageExtent.width;
    if (extent.height > caps.maxImageExtent.height) extent.height = caps.maxImageExtent.height;
    return extent;
}

auto queryPresentTiming(const Device& device, VkSurfaceKHR surface) -> SwapchainPresentTiming {
    const auto& capabilities = device.capabilities();
    if (! capabilities.present_timing) return {};
    const auto& dispatch = device.instance_dispatch();
    const auto  query    = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
        dispatch.resolver(dispatch.instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    if (! query) return {};

    VkPresentTimingSurfaceCapabilitiesEXT timing {
        VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT
    };
    VkSurfaceCapabilitiesPresentId2KHR id { VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR,
                                            &timing };
    VkSurfaceCapabilities2KHR          caps { VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &id };
    VkPhysicalDeviceSurfaceInfo2KHR    info { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,
                                              nullptr,
                                              surface };
    if (query(*device.gpu(), &info, &caps) != VK_SUCCESS || ! id.presentId2Supported ||
        ! timing.presentTimingSupported)
        return {};

    const auto stages = timing.presentStageQueries;
    const auto output = stages & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
    return { output ? output : stages & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
             capabilities.present_at_absolute_time && timing.presentAtAbsoluteTimeSupported };
}

Result<vvk::ImageView, VkResult> CreateSwapImageView(const vvk::Device& device, VkFormat format,
                                                     VkImage image) {
    VkImageViewCreateInfo ci {
        .sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext    = nullptr,
        .image    = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format   = format,
        .subresourceRange =
            VkImageSubresourceRange {
                .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel   = 0,
                .levelCount     = 1,
                .baseArrayLayer = 0,
                .layerCount     = 1,
            },
    };
    vvk::ImageView view;
    auto           result = device.CreateImageView(ci, view);
    if (result != VK_SUCCESS) return Err(result);
    return Ok(rstd::move(view));
}
} // namespace

void Swapchain::reset() {
    m_imageviews.clear();
    m_images.clear();
    m_handle.reset();
    m_extent              = {};
    m_format              = {};
    m_present_mode        = {};
    m_composite_alpha     = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    m_present_timing      = {};
    m_incremental_present = false;
}
const vvk::SwapchainKHR& Swapchain::handle() const { return m_handle; }
VkFormat                 Swapchain::format() const { return m_format.format; }
VkExtent2D               Swapchain::extent() const { return m_extent; }

auto Swapchain::image_pixel_bytes() const -> VkDeviceSize {
    if (m_images.is_empty()) return 0;
    auto pixel_format = texture_format(format());
    if (pixel_format.is_err()) return 0;
    const auto layout = vrento::texture::format_layout(pixel_format.unwrap());
    const auto columns =
        (VkDeviceSize(m_extent.width) + layout.block_width - 1) / layout.block_width;
    const auto rows =
        (VkDeviceSize(m_extent.height) + layout.block_height - 1) / layout.block_height;
    const auto bytes =
        u128(columns) * u128(rows) * u128(layout.block_bytes) * u128(m_images.len().to_primitive());
    return bytes <= u128(~VkDeviceSize {}) ? VkDeviceSize(bytes.to_primitive()) : 0;
}

slice<ImageParameters> Swapchain::images() const { return m_images.as_slice(); }

VkPresentModeKHR            Swapchain::presentMode() const { return m_present_mode; }
VkCompositeAlphaFlagBitsKHR Swapchain::composite_alpha() const { return m_composite_alpha; }

auto Swapchain::SurfaceExtent(const vvk::PhysicalDevice& gpu, VkSurfaceKHR surface,
                              VkExtent2D requested) -> Result<VkExtent2D, VkResult> {
    VkSurfaceCapabilitiesKHR caps {};
    auto                     result = gpu.GetSurfaceCapabilitiesKHR(surface, caps);
    if (result != VK_SUCCESS) return Err(result);
    return Ok(GetSwapChainExtent(caps, requested));
}

bool Swapchain::Create(Device& device, VkSurfaceKHR surface, VkExtent2D extent, Swapchain& output,
                       SwapchainOptions options) {
    return CreateResult(device, surface, extent, output, options) == VK_SUCCESS;
}
auto Swapchain::CreateResult(const Device& device, VkSurfaceKHR surface, VkExtent2D extent,
                             Swapchain& output, SwapchainOptions options) -> VkResult {
    Swapchain               swap;
    SwapChainSupportDetails swap_details;
    auto                    support = querySwapChainSupport(device.gpu(), surface, swap_details);
    if (support != VK_SUCCESS) return support;
    if (unsigned(options.presentation) > unsigned(PresentationMode::FifoRelaxed))
        return VK_ERROR_INITIALIZATION_FAILED;

    auto format = chooseSwapSurfaceFormat(swap_details.formats.as_slice(), options.require_srgb);
    if (format.is_none()) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    swap.m_format = *format;

    auto&      surfaceCapabilities = swap_details.capabilities;
    const auto pre_transform =
        options.pre_transform.unwrap_or(surfaceCapabilities.currentTransform);
    const auto transform_bit = static_cast<unsigned>(pre_transform);
    if (! transform_bit || (transform_bit & (transform_bit - 1)) ||
        ! (surfaceCapabilities.supportedTransforms & transform_bit))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    swap.m_incremental_present =
        detail::CanUseIncrementalPresent(device.capabilities().incremental_present,
                                         surfaceCapabilities.currentTransform,
                                         pre_transform);

    rstd::uint32_t image_count = surfaceCapabilities.minImageCount + 1;
    if (surfaceCapabilities.maxImageCount > 0 && image_count > surfaceCapabilities.maxImageCount)
        image_count = surfaceCapabilities.maxImageCount;
    swap.m_extent = GetSwapChainExtent(surfaceCapabilities, extent);
    if (! swap.m_extent.width || ! swap.m_extent.height ||
        (surfaceCapabilities.supportedUsageFlags & options.usage) != options.usage)
        return VK_ERROR_INITIALIZATION_FAILED;

    swap.m_present_mode = VK_PRESENT_MODE_FIFO_KHR;
    const VkPresentModeKHR modes[] { VK_PRESENT_MODE_FIFO_KHR,
                                     VK_PRESENT_MODE_IMMEDIATE_KHR,
                                     VK_PRESENT_MODE_MAILBOX_KHR,
                                     VK_PRESENT_MODE_FIFO_RELAXED_KHR };
    auto                   preferred = modes[unsigned(options.presentation)];
    for (auto available : swap_details.presentModes)
        if (available == preferred) swap.m_present_mode = preferred;
    auto requested_alpha = static_cast<unsigned>(options.preferred_composite_alpha);
    if (! requested_alpha || (requested_alpha & (requested_alpha - 1)) ||
        requested_alpha > VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkCompositeAlphaFlagBitsKHR compositeAlpha =
        (surfaceCapabilities.supportedCompositeAlpha & requested_alpha)
            ? options.preferred_composite_alpha
            : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    while (! (surfaceCapabilities.supportedCompositeAlpha & compositeAlpha)) {
        compositeAlpha =
            static_cast<VkCompositeAlphaFlagBitsKHR>(static_cast<unsigned>(compositeAlpha) << 1);
        if (! compositeAlpha ||
            static_cast<unsigned>(compositeAlpha) > VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    swap.m_composite_alpha = compositeAlpha;
    if (options.enable_present_timing) swap.m_present_timing = queryPresentTiming(device, surface);
    rstd::uint32_t families[] { device.graphics_queue().family_index,
                                device.present_queue().family_index };
    bool           separate = families[0] != families[1];

    VkSwapchainCreateInfoKHR sci {
        .sType   = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .pNext   = nullptr,
        .flags   = swap.m_present_timing.stages
                       ? VkSwapchainCreateFlagsKHR(VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT |
                                                   VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR)
                       : 0u,
        .surface = surface,
        .minImageCount         = image_count,
        .imageFormat           = swap.m_format.format,
        .imageColorSpace       = swap.m_format.colorSpace,
        .imageExtent           = swap.m_extent,
        .imageArrayLayers      = 1,
        .imageUsage            = options.usage,
        .imageSharingMode      = separate ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = separate ? 2u : 0u,
        .pQueueFamilyIndices   = separate ? families : nullptr,
        .preTransform          = pre_transform,
        .compositeAlpha        = compositeAlpha,
        .presentMode           = swap.m_present_mode,
        .clipped               = true,
        .oldSwapchain          = *output.m_handle,
    };

    auto created = device.device().CreateSwapchainKHR(sci, swap.m_handle);
    // Passing oldSwapchain retires it even when creation fails.
    output.reset();
    if (created != VK_SUCCESS) return created;
    {
        Vec<VkImage> images;
        auto         result = swap.m_handle.GetImages(images);
        if (result != VK_SUCCESS) return result;
        swap.m_images.reserve(images.len());
        swap.m_imageviews.reserve(images.len());
        for (auto image : images) {
            ImageParameters image_paras {};
            image_paras.handle = image;
            image_paras.extent = { swap.m_extent.width, swap.m_extent.height, 1 };
            auto created_view  = CreateSwapImageView(device.device(), swap.m_format.format, image);
            if (created_view.is_err()) return created_view.unwrap_err();
            auto view        = created_view.unwrap();
            image_paras.view = *view;
            swap.m_imageviews.push(rstd::move(view));
            swap.m_images.push(rstd::move(image_paras));
        }
    }
    output = rstd::move(swap);
    return VK_SUCCESS;
}
