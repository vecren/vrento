module;
#include <rstd/macro.hpp>

module vrento;

import :vulkan.api;
import :types.texture;
import rstd;

using namespace rstd::prelude;

namespace vrento::vulkan
{
VkFormat ToVkType(TextureFormat format) {
    switch (format) {
    case TextureFormat::BC1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case TextureFormat::BC1_SRGB: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case TextureFormat::BC2: return VK_FORMAT_BC2_UNORM_BLOCK;
    case TextureFormat::BC3: return VK_FORMAT_BC3_UNORM_BLOCK;
    case TextureFormat::BC3_SRGB: return VK_FORMAT_BC3_SRGB_BLOCK;
    case TextureFormat::R8: return VK_FORMAT_R8_UNORM;
    case TextureFormat::RG8: return VK_FORMAT_R8G8_UNORM;
    case TextureFormat::RGB8: return VK_FORMAT_R8G8B8_UNORM;
    case TextureFormat::RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
    case TextureFormat::D32F: return VK_FORMAT_D32_SFLOAT;
    case TextureFormat::D32FS8: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case TextureFormat::D24S8: return VK_FORMAT_D24_UNORM_S8_UINT;
    case TextureFormat::S8_UINT: return VK_FORMAT_S8_UINT;
    case TextureFormat::RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case TextureFormat::RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case TextureFormat::BGRA8: return VK_FORMAT_B8G8R8A8_UNORM;
    case TextureFormat::BGRA8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case TextureFormat::RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TextureFormat::R11G11B10F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case TextureFormat::R16F: return VK_FORMAT_R16_SFLOAT;
    case TextureFormat::R32F: return VK_FORMAT_R32_SFLOAT;
    }
    rstd_assert(false);
    return VK_FORMAT_UNDEFINED;
}

auto texture_format(VkFormat format) -> Result<TextureFormat, texture::Error> {
    constexpr TextureFormat values[] {
        TextureFormat::BC1,     TextureFormat::BC2,        TextureFormat::BC3,
        TextureFormat::RGB8,    TextureFormat::RGBA8,      TextureFormat::RG8,
        TextureFormat::R8,      TextureFormat::D32F,       TextureFormat::RGBA8_SRGB,
        TextureFormat::RGBA32F, TextureFormat::BGRA8,      TextureFormat::BGRA8_SRGB,
        TextureFormat::RGBA16F, TextureFormat::R11G11B10F, TextureFormat::R16F,
        TextureFormat::R32F,    TextureFormat::D32FS8,     TextureFormat::BC3_SRGB,
        TextureFormat::S8_UINT, TextureFormat::D24S8,      TextureFormat::BC1_SRGB
    };
    for (auto value : values)
        if (ToVkType(value) == format) return Ok(TextureFormat(value));
    return Err(texture::Error { texture::ErrorKind::Unsupported });
}

VkSamplerAddressMode ToVkType(TextureWrap wrap) {
    switch (wrap) {
    case TextureWrap::CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case TextureWrap::CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case TextureWrap::MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case TextureWrap::REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
    rstd_assert(false);
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkFilter ToVkType(TextureFilter filter) {
    switch (filter) {
    case TextureFilter::LINEAR: return VK_FILTER_LINEAR;
    case TextureFilter::NEAREST: return VK_FILTER_NEAREST;
    }
    rstd_assert(false);
    return VK_FILTER_NEAREST;
}
} // namespace vrento::vulkan
